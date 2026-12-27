#include "ssa.h"
#include "src/error.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/debug/debug.h"

// the versions of a var on the dominator path, one per definition, a long asm body has hundreds
typedef struct {
    char *ident; // the name of the version
    uint32_t id; // its number in the closure
} var_version_t;

typedef struct {
    var_version_t *versions;
    int count;
    int cap;
    int next; // the number the name of the next version gets
} var_versions_t;

/**
 * The state of one ssa construction. The vars are numbered from 1 in the order the ops name them (lir_var_id), sets of
 * them are rows of bits and lists of them arrays of numbers. A list keeps the order its vars were found in: the
 * resolver of the register allocator makes the moves of an edge in the order of the live lists.
 */
typedef struct {
    closure_t *c;
    int var_count;
    int words; // of a row of var bits
    lir_var_t **vars; // var number -> an operand that names it
    slice_t *op_vars; // lir_var_t*, the vars of the op at hand

    int **use; // block id -> the vars the block reads before it writes them
    int *use_count;
    uint64_t *def; // rows, block id -> the vars the block writes

    int **live_in;
    int *live_in_count;
    int **live_out;
    int *live_out_count;

    int *globals; // the vars that live in more than one block, only they need a phi
    int globals_count;
    linked_t **def_blocks; // var number -> the blocks that write it

    var_versions_t *versions; // var number -> its versions
} ssa_t;

static inline bool bit_has(uint64_t *rows, int words, int row, int bit) {
    return (rows[(size_t) row * words + bit / 64] >> (bit % 64)) & 1;
}

static inline void bit_set(uint64_t *rows, int words, int row, int bit) {
    rows[(size_t) row * words + bit / 64] |= (uint64_t) 1 << (bit % 64);
}

/**
 * The variables assigned on every path into block, NULL while no path into it is known yet
 */
static bool *ssa_assign_in(basic_block_t *block, bool **outs, int count) {
    if (block->preds->count == 0) {
        return mallocz(count * sizeof(bool));
    }

    bool *in = NULL;
    for (int i = 0; i < block->preds->count; ++i) {
        basic_block_t *pred = block->preds->take[i];
        if (!outs[pred->id]) {
            continue;
        }

        if (!in) {
            in = mallocz(count * sizeof(bool));
            memcpy(in, outs[pred->id], count * sizeof(bool));
            continue;
        }

        for (int j = 0; j < count; ++j) {
            in[j] = in[j] && outs[pred->id][j];
        }
    }
    return in;
}

/**
 * An asm body can read a variable on a path that never assigned it, which the renaming below cannot
 * handle. Every use is checked against the variables assigned on all paths that reach it.
 */
static void ssa_asm_assign_check(closure_t *c) {
    table_t *index_table = table_new();
    int count = 0;
    for (int i = 0; i < c->blocks->count; ++i) {
        basic_block_t *block = c->blocks->take[i];
        LINKED_FOR(block->operations) {
            slice_t *vars = extract_var_operands(LINKED_VALUE(), FLAG(LIR_FLAG_USE) | FLAG(LIR_FLAG_DEF));
            for (int j = 0; j < vars->count; ++j) {
                lir_var_t *var = vars->take[j];
                if (!table_exist(index_table, var->ident)) {
                    table_set(index_table, var->ident, (void *) (int64_t) (count++ + 1));
                }
            }
        }
    }

    if (count == 0) {
        return;
    }

    bool **outs = mallocz(c->blocks->count * sizeof(bool *));
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < c->blocks->count; ++i) {
            basic_block_t *block = c->blocks->take[i];
            bool *set = ssa_assign_in(block, outs, count);
            if (!set) {
                continue;
            }

            LINKED_FOR(block->operations) {
                slice_t *defs = extract_var_operands(LINKED_VALUE(), FLAG(LIR_FLAG_DEF));
                for (int j = 0; j < defs->count; ++j) {
                    lir_var_t *var = defs->take[j];
                    set[(int64_t) table_get(index_table, var->ident) - 1] = true;
                }
            }

            if (!outs[block->id] || memcmp(outs[block->id], set, count * sizeof(bool)) != 0) {
                outs[block->id] = set;
                changed = true;
            }
        }
    }

    for (int i = 0; i < c->blocks->count; ++i) {
        basic_block_t *block = c->blocks->take[i];
        bool *set = ssa_assign_in(block, outs, count);
        if (!set) {
            continue;
        }

        LINKED_FOR(block->operations) {
            lir_op_t *op = LINKED_VALUE();
            slice_t *uses = extract_var_operands(op, FLAG(LIR_FLAG_USE));
            for (int j = 0; j < uses->count; ++j) {
                lir_var_t *var = uses->take[j];
                if (!set[(int64_t) table_get(index_table, var->ident) - 1]) {
                    c->module->rel_path = c->fndef->rel_path;
                    dump_errorf(c->module, CT_STAGE_SSA, op->line, op->column, "variable '%s' used before assignment",
                                var_display_ident(var->ident));
                }
            }

            slice_t *defs = extract_var_operands(op, FLAG(LIR_FLAG_DEF));
            for (int j = 0; j < defs->count; ++j) {
                lir_var_t *var = defs->take[j];
                set[(int64_t) table_get(index_table, var->ident) - 1] = true;
            }
        }
    }
}

/**
 * The blocks in reverse postorder of a depth first walk from the entry, block->rpo their place in it from 1. A block
 * the walk does not reach keeps 0
 */
static basic_block_t **ssa_reverse_postorder(closure_t *c, int *count) {
    int n = c->blocks->count;
    basic_block_t **order = mallocz(sizeof(basic_block_t *) * n);
    basic_block_t **stack = mallocz(sizeof(basic_block_t *) * n);
    int *next = mallocz(sizeof(int) * n); // the succ to visit next, by stack place
    for (int i = 0; i < n; ++i) {
        ((basic_block_t *) c->blocks->take[i])->rpo = 0;
    }

    int depth = 0;
    int at = n;
    basic_block_t *entry = c->blocks->take[0];
    entry->rpo = -1; // on the stack
    stack[depth++] = entry;
    while (depth > 0) {
        basic_block_t *block = stack[depth - 1];
        if (next[depth - 1] < block->succs->count) {
            basic_block_t *succ = block->succs->take[next[depth - 1]++];
            if (succ->rpo == 0) {
                succ->rpo = -1;
                next[depth] = 0;
                stack[depth++] = succ;
            }
            continue;
        }
        order[--at] = block;
        depth--;
    }

    *count = n - at;
    for (int i = 0; i < *count; ++i) {
        order[i] = order[at + i];
        order[i]->rpo = i + 1;
    }
    return order;
}

/**
 * The nearest dominator of every block, imm_domer, and the tree they make, imm_domees: Cooper, Harvey and Kennedy, "A
 * Simple, Fast Dominance Algorithm", which Go and LLVM's early passes use too. dom_in and dom_out number the tree for
 * lir_block_dominates. A block no path reaches has no imm_domer
 */
void ssa_domers(closure_t *c) {
    for (int i = 0; i < c->blocks->count; ++i) {
        basic_block_t *block = c->blocks->take[i];
        block->imm_domer = NULL;
        block->imm_domees = slice_new();
        block->dom_in = 0;
        block->dom_out = 0;
    }

    int count;
    basic_block_t **order = ssa_reverse_postorder(c, &count);
    basic_block_t *entry = order[0];
    entry->imm_domer = entry;

    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 1; i < count; ++i) {
            basic_block_t *block = order[i];
            basic_block_t *domer = NULL;
            for (int j = 0; j < block->preds->count; ++j) {
                basic_block_t *pred = block->preds->take[j];
                if (!pred->imm_domer) {
                    continue; // not reached yet, or never
                }
                if (!domer) {
                    domer = pred;
                    continue;
                }
                // the nearest block above both
                while (pred != domer) {
                    while (pred->rpo > domer->rpo) {
                        pred = pred->imm_domer;
                    }
                    while (domer->rpo > pred->rpo) {
                        domer = domer->imm_domer;
                    }
                }
            }
            assert(domer);
            if (block->imm_domer != domer) {
                block->imm_domer = domer;
                changed = true;
            }
        }
    }
    entry->imm_domer = NULL;

    for (int i = 0; i < c->blocks->count; ++i) {
        basic_block_t *block = c->blocks->take[i];
        if (block->imm_domer) {
            slice_push(block->imm_domer->imm_domees, block);
        }
    }

    // number the tree in the order a walk enters and leaves its blocks
    basic_block_t **stack = mallocz(sizeof(basic_block_t *) * count);
    int *next = mallocz(sizeof(int) * count);
    int depth = 0;
    int clock = 0;
    entry->dom_in = ++clock;
    stack[depth++] = entry;
    while (depth > 0) {
        basic_block_t *block = stack[depth - 1];
        if (next[depth - 1] < block->imm_domees->count) {
            basic_block_t *domee = block->imm_domees->take[next[depth - 1]++];
            domee->dom_in = ++clock;
            next[depth] = 0;
            stack[depth++] = domee;
            continue;
        }
        block->dom_out = ++clock;
        depth--;
    }
}

/**
 * 计算支配边界
 * 定义：n 支配 m 的前驱 p，且 n 不严格支配 m (即允许 n = m), 则 m 是 n 的支配边界
 * (极端情况是会出现 n 的支配者自身的前驱)  http://asset.eienao.com/image-20210802183805691.png
 * 对定义进行反向推理可以得到
 *
 * 如果 m 为汇聚点，对于 m 的任意前驱 p, p 一定会支配自身，且不支配 m. 所以一定有 DF(p) = m
 * n in Dom(p) (支配着 p 的节点 n), 则有 n 支配 p, 如果 n 不支配 m, 则一定有 DF(p) = m
 */
static void ssa_df(closure_t *c) {
    for (int index = 0; index < c->blocks->count; ++index) {
        basic_block_t *current = c->blocks->take[index];
        // 只有多条 edge 的汇聚点才能是支配边界
        if (current->preds->count < 2) {
            continue;
        }

        for (int i = 0; i < current->preds->count; ++i) {
            basic_block_t *runner = current->preds->take[i];

            // 在上面限制的汇聚限制情况下,只要 pred 不是 当前块的直接支配者, pred 的支配边界就一定包含着 current
            // 是否存在 current.imm_domer != pred, 但是 current.domer 包含 pred?
            // 不可能， 因为从 current <-> pred <-> pred.imm_domer
            // pred 和 pred.imm_domer 之间如果存在节点直接支配 current,那么其一定会支配 pred，则其就是 pred.imm_domer
            // 只要 prev_runner 没有支配 current， 则 prev_runner 的支配边界就是 current
            while (runner != current->imm_domer) {
                // two preds below one block reach it one after the other
                if (runner->df->count == 0 || runner->df->take[runner->df->count - 1] != current) {
                    slice_push(runner->df, current);
                }

                // 向上查找
                runner = runner->imm_domer;
                assert(runner);
            }
        }
    }
}

// the vars of every op get their number
static void ssa_number(ssa_t *s) {
    closure_t *c = s->c;
    slice_t *vars = s->op_vars;
    int cap = 64;
    s->vars = mallocz(sizeof(lir_var_t *) * cap);
    for (int i = 0; i < c->blocks->count; ++i) {
        basic_block_t *block = c->blocks->take[i];
        LINKED_FOR(block->operations) {
            lir_op_vars(LINKED_VALUE(), LIR_VAR_ANY, vars);
            for (int j = 0; j < vars->count; ++j) {
                lir_var_t *var = vars->take[j];
                int id = (int) lir_var_id(c, var);
                if (id >= cap) {
                    int grown = cap * 2 > id ? cap * 2 : id + 1;
                    s->vars = realloc(s->vars, sizeof(lir_var_t *) * grown);
                    cap = grown;
                }
                if (!s->vars[id]) {
                    s->vars[id] = var;
                }
            }
        }
    }
    s->var_count = (int) c->var_count + 1;
    s->words = s->var_count / 64 + 1;
}

/**
 * block.use 在 block 中重新定值之前就开始使用的变量
 * block.def 在 block 中定义的所有变量的集合
 */
static void ssa_use_def(ssa_t *s) {
    closure_t *c = s->c;
    int blocks = c->blocks->count;
    slice_t *vars = s->op_vars;
    s->use = mallocz(sizeof(int *) * blocks);
    s->use_count = mallocz(sizeof(int) * blocks);
    s->def = mallocz(sizeof(uint64_t) * blocks * s->words);
    s->globals = mallocz(sizeof(int) * s->var_count);
    s->def_blocks = mallocz(sizeof(linked_t *) * s->var_count);

    bool *is_global = mallocz(sizeof(bool) * s->var_count);
    int *used_in = mallocz(sizeof(int) * s->var_count); // the last block + 1 that has the var in its use
    int *use = mallocz(sizeof(int) * s->var_count);

    for (int b = 0; b < blocks; ++b) {
        basic_block_t *block = c->blocks->take[b];
        assert(block->id == (uint64_t) b);
        int count = 0;

        LINKED_FOR(block->operations) {
            lir_op_t *op = LINKED_VALUE();

            // first param (use)
            lir_op_vars(op, FLAG(LIR_FLAG_USE), vars);
            for (int i = 0; i < vars->count; ++i) {
                int id = (int) ((lir_var_t *) vars->take[i])->id;
                // 不在当前块中定义，但是在当前块中使用的变量
                if (used_in[id] == b + 1 || bit_has(s->def, s->words, b, id)) {
                    continue;
                }
                used_in[id] = b + 1;
                use[count++] = id;

                // 当前 var 一定已经在 prev 中定义过了，所以其肯定跨越了多个块
                if (!is_global[id]) {
                    is_global[id] = true;
                    s->globals[s->globals_count++] = id;
                }
            }

            // def
            lir_op_vars(op, FLAG(LIR_FLAG_DEF), vars);
            for (int i = 0; i < vars->count; ++i) {
                int id = (int) ((lir_var_t *) vars->take[i])->id;
                if (bit_has(s->def, s->words, b, id)) {
                    continue;
                }
                bit_set(s->def, s->words, b, id);
                if (!s->def_blocks[id]) {
                    s->def_blocks[id] = linked_new();
                }
                linked_push(s->def_blocks[id], block);
            }
        }

        s->use[b] = mallocz(sizeof(int) * (count + 1));
        memcpy(s->use[b], use, sizeof(int) * count);
        s->use_count[b] = count;
    }
}

/**
 * 活动分析
 * live_in 在当前块 use，且未 def,或者存在与当前块 live out 中的的变量
 * live_out 离开当前块后依旧活跃的变量
 *
 * The sets only grow from one round to the next, so one changed when its count did, and the live out of a block can
 * only change when the live in of a succ did.
 */
static void ssa_live(ssa_t *s) {
    closure_t *c = s->c;
    int blocks = c->blocks->count;
    s->live_in = mallocz(sizeof(int *) * blocks);
    s->live_in_count = mallocz(sizeof(int) * blocks);
    s->live_out = mallocz(sizeof(int *) * blocks);
    s->live_out_count = mallocz(sizeof(int) * blocks);

    bool *stale = mallocz(sizeof(bool) * blocks); // the live out of the block is to be made again
    memset(stale, true, sizeof(bool) * blocks);
    bool *seen = mallocz(sizeof(bool) * blocks);
    uint32_t *mark = mallocz(sizeof(uint32_t) * s->var_count);
    uint32_t epoch = 0;
    int *list = mallocz(sizeof(int) * s->var_count);

    bool changed = true;
    while (changed) {
        changed = false;
        for (int b = blocks - 1; b >= 0; --b) {
            if (!stale[b]) {
                continue;
            }
            stale[b] = false;
            basic_block_t *block = c->blocks->take[b];

            // live out 为 n 的所有后继的 live_in 的并集
            epoch++;
            int count = 0;
            for (int i = 0; i < block->succs->count; ++i) {
                int succ = (int) ((basic_block_t *) block->succs->take[i])->id;
                for (int k = 0; k < s->live_in_count[succ]; ++k) {
                    int id = s->live_in[succ][k];
                    if (mark[id] != epoch) {
                        mark[id] = epoch;
                        list[count++] = id;
                    }
                }
            }
            bool out_changed = count != s->live_out_count[b];
            if (out_changed) {
                s->live_out[b] = mallocz(sizeof(int) * count);
                memcpy(s->live_out[b], list, sizeof(int) * count);
                s->live_out_count[b] = count;
            } else if (seen[b]) {
                continue;
            }
            seen[b] = true;

            // 在当前块使用的变量 + 离开当前块依旧活跃的变量（这些变量未在当前块重新定义）
            epoch++;
            count = 0;
            for (int i = 0; i < s->use_count[b]; ++i) {
                int id = s->use[b][i];
                mark[id] = epoch;
                list[count++] = id;
            }
            for (int i = 0; i < s->live_out_count[b]; ++i) {
                int id = s->live_out[b][i];
                if (mark[id] != epoch && !bit_has(s->def, s->words, b, id)) {
                    mark[id] = epoch;
                    list[count++] = id;
                }
            }
            if (count != s->live_in_count[b]) {
                s->live_in[b] = mallocz(sizeof(int) * count);
                memcpy(s->live_in[b], list, sizeof(int) * count);
                s->live_in_count[b] = count;
                changed = true;
                for (int i = 0; i < block->preds->count; ++i) {
                    stale[((basic_block_t *) block->preds->take[i])->id] = true;
                }
            }
        }
    }
}

/**
 * 剪枝静态单赋值
 *
 * 添加了 phi 函数，还未进行重新编号
 * 支配边界其实就是两条线路的汇聚点,如果其中一条线路 n 中定义的每个变量 x 都需要在，
 * df(n) 支配边界中的块声明对应的 x = phi(x_pred1,x_pred2), 即使在 df(n) 中没有使用该变量
 * 毕竟谁能保证后续用不到呢(live_out 可以保证哈哈）
 */
static void ssa_add_phi(ssa_t *s) {
    closure_t *c = s->c;
    int blocks = c->blocks->count;
    uint64_t *live_in = mallocz(sizeof(uint64_t) * blocks * s->words);
    for (int b = 0; b < blocks; ++b) {
        for (int k = 0; k < s->live_in_count[b]; ++k) {
            bit_set(live_in, s->words, b, s->live_in[b][k]);
        }
    }
    int *inserted = mallocz(sizeof(int) * blocks); // block id -> the last var + 1 a phi was put there for

    for (int i = 0; i < s->globals_count; ++i) {
        int id = s->globals[i];
        lir_var_t *var = s->vars[id];

        linked_t *work_list = s->def_blocks[id];
        assertf(work_list, "var '%s' has use, but lack def", var->ident);
        lir_operand_t *named = NULL;
        while (!linked_empty(work_list)) {
            basic_block_t *var_def_block = linked_pop(work_list);
            for (int j = 0; j < var_def_block->df->count; ++j) {
                basic_block_t *df_block = var_def_block->df->take[j];
                int b = (int) df_block->id;
                if (inserted[b] == id + 1) {
                    continue;
                }

                // 变量 a 在虽然在 var_def_block 中进行了定义，但是可能在 df_block 中已经不在活跃了(live_in)
                // 此时不需要在 df 中插入 phi
                if (!bit_has(live_in, s->words, b, id)) {
                    continue;
                }
                inserted[b] = id + 1;

                if (!named) {
                    named = lir_var_operand(c->module, var->ident);
                    ((lir_var_t *) named->value)->id = id;
                }
                lir_operand_t *body_param = lir_new_phi_body(named, df_block->preds->count);
                lir_op_t *phi_op = lir_op_new(LIR_OPCODE_PHI, body_param, NULL, named);
                // insert to list(可能只有一个 label )
                linked_node *label_node = df_block->operations->front;
                linked_insert_after(df_block->operations, label_node, phi_op);

                // df_block to work list, 起到一个向后传播 phi def 到作用
                linked_push(work_list, df_block);
            }
        }
    }
}

// the number of var before the renaming, an op may name one var object twice and rename it at the first
static inline int ssa_old_id(ssa_t *s, lir_var_t *var) {
    return var->id < (uint32_t) s->var_count ? (int) var->id : table_count(s->c->var_ids, var->old);
}

// var is a use of the version of it that reaches here
static void ssa_name_use(ssa_t *s, lir_var_t *var, basic_block_t *block) {
    var_versions_t *versions = &s->versions[ssa_old_id(s, var)];
    assertf(versions->count > 0, "var %s has no definition on the way to block %s", var->ident, block->name);
    var_version_t *version = &versions->versions[versions->count - 1];
    var->ident = version->ident;
    var->id = version->id;
}

// var is a def: a new version of it
static void ssa_name_def(ssa_t *s, lir_var_t *var) {
    var_versions_t *versions = &s->versions[ssa_old_id(s, var)];
    if (versions->count == versions->cap) {
        versions->cap = versions->cap ? versions->cap * 2 : 4;
        versions->versions = realloc(versions->versions, sizeof(var_version_t) * versions->cap);
    }

    size_t len = strlen(var->old);
    char *ident = mallocz(len + 16);
    memcpy(ident, var->old, len);
    snprintf(ident + len, 16, ".s%d", versions->next);
    versions->next += 2;

    var->ident = ident;
    var->id = ++s->c->var_count;
    versions->versions[versions->count++] = (var_version_t) {.ident = ident, .id = var->id};
}

// an entry of the live list of a block: var id under the version of it that reaches here
static lir_var_t *ssa_live_var(ssa_t *s, int id) {
    lir_var_t *var = NEW(lir_var_t);
    var->ident = s->vars[id]->old;
    var->old = s->vars[id]->old;
    var->flag = s->vars[id]->flag;
    var->id = id;
    var_versions_t *versions = &s->versions[id];
    if (versions->count > 0) {
        var->ident = versions->versions[versions->count - 1].ident;
        var->id = versions->versions[versions->count - 1].id;
    }
    return var;
}

// 前序遍历各个基本块
static void ssa_rename_block(ssa_t *s, basic_block_t *block) {
    slice_t *vars = s->op_vars;
    int b = (int) block->id;

    // rename live in(use)
    block->ssa_live_in = slice_capacity_new(s->live_in_count[b] + 1);
    for (int i = 0; i < s->live_in_count[b]; ++i) {
        slice_push(block->ssa_live_in, ssa_live_var(s, s->live_in[b][i]));
    }

    // 遍历块中的所有 var 进行重命名，如果符号不是 ssa_global, 则保持原封不动
    // the vars the block defines, to take their versions back at its end
    int *defs = NULL;
    int defs_count = 0;
    int defs_cap = 0;

    // skip label code
    for (linked_node *current = block->operations->front->succ; current->value != NULL; current = current->succ) {
        lir_op_t *op = current->value;
        // phi body 由当前块的前驱进行编号
        if (op->code != LIR_OPCODE_PHI) {
            // use
            lir_op_vars(op, FLAG(LIR_FLAG_USE), vars);
            for (int i = 0; i < vars->count; ++i) {
                ssa_name_use(s, vars->take[i], block);
            }
        }

        if (op->code == LIR_OPCODE_PHI) {
            vars->count = 0;
            slice_push(vars, op->output->value);
        } else {
            lir_op_vars(op, FLAG(LIR_FLAG_DEF), vars);
        }
        for (int i = 0; i < vars->count; ++i) {
            lir_var_t *var = vars->take[i];
            if (defs_count == defs_cap) {
                defs_cap = defs_cap ? defs_cap * 2 : 16;
                defs = realloc(defs, sizeof(int) * defs_cap);
            }
            defs[defs_count++] = ssa_old_id(s, var);
            ssa_name_def(s, var);
        }
    }

    // rename live_out
    block->live_out = slice_capacity_new(s->live_out_count[b] + 1);
    for (int i = 0; i < s->live_out_count[b]; ++i) {
        slice_push(block->live_out, ssa_live_var(s, s->live_out[b][i]));
    }

    // phi body 编号(之前已经放置好了 phi body，只是还没有编号)
    // 遍历当前块的 cfg 后继为 phi body 编号, 前序遍历，默认也会从左往右遍历的，应该会满足的吧！
    // 最后是否所有的 phi_body 中的每一个值都会被命名引用，是否有遗漏？
    // 不会，如果 A->B->D / A->C->D / A -> F -> E -> D
    // 假设在 D 是 A 和 E 的支配边界，
    // 当且仅当 x = live_in(D) 时
    // D 中变量 x = phi(x of pred-B, x of pred-C，x of pred-E)
    // 当计算到 B 时，即使变量，没有在 B 中定义，只要函数的作用域还在，在 stack 中也一定能找到的变量重命名，无非是同名而已！！！
    // phi body 生成时是根据 block->pred count 生成的，block->pred-N 的索引 等于对应的 phi_body 的索引
    for (int i = 0; i < block->succs->count; ++i) {
        basic_block_t *succ_block = block->succs->take[i];
        // 为 每个 phi 函数的 phi param 命名
        linked_node *op_node = linked_first(succ_block->operations)->succ; // front is label
        while (op_node->value != NULL && OP(op_node)->code == LIR_OPCODE_PHI) {
            // block 位于 succ 的 phi_body 的具体位置
            ssa_name_use(s, ssa_phi_body_of(OP(op_node)->first->value, succ_block->preds, block), block);
            op_node = op_node->succ;
        }
    }

    // 基于支配树进行 深度遍历-前序遍历
    for (int i = 0; i < block->imm_domees->count; ++i) {
        ssa_rename_block(s, block->imm_domees->take[i]);
    }

    // 子节点递归完毕需要回到父节点，然后去下一个兄弟节点
    // 此时如果父节点定义了 x (1), 在左子节点重新定义 了 x (2), 如果在右子节点有 b = x + 1, 然后又有 x = c + 2
    // 此时 stack[x].top = 2;  但实际上右子节点使用的是 x1, 所以此时需要探出在左子节点定义的所有变量的 stack 空间。
    // 右子节点则由 b_1 = x_1 + 1, 而对于 x = c + 2, 则应该是 x_3 = c_1 + 2, 所以 counter 计数不能减少
    //
    // every def pushes (whether the var has a phi or not), so every def pops too: else a var with no phi sees, in a
    // sibling block of the dominator tree, the number a sibling gave it (a branch that returns writes it)
    for (int i = 0; i < defs_count; ++i) {
        s->versions[defs[i]].count--;
    }
}

/**
 * @param c
 */
void ssa(closure_t *c) {
    if (c->fndef && c->fndef->is_asm) {
        ssa_asm_assign_check(c);
    }

    // 计算每个 basic_block 最近的支配者
    ssa_domers(c);

    // 计算支配边界
    ssa_df(c);

    ssa_t s = {.c = c, .op_vars = slice_new()};
    ssa_number(&s);

    // use def
    ssa_use_def(&s);

    // 活跃分析, 计算基本块入口活跃 live_in 和 出口活跃 live_out
    ssa_live(&s);

    // 放置 phi 函数
    ssa_add_phi(&s);

    // rename, 从根开始更名(rename 就相当于创建了一个新的变量)
    s.versions = mallocz(sizeof(var_versions_t) * s.var_count);
    ssa_rename_block(&s, c->entry);
}

lir_var_t *ssa_phi_body_of(slice_t *phi_body, slice_t *preds, basic_block_t *guide) {
    int index = -1;
    for (int i = 0; i < preds->count; ++i) {
        basic_block_t *p = preds->take[i];
        if (p == guide) {
            index = i;
        }
    }
    assert(index >= 0 && "preds not contain guide");
    assert(phi_body->count > index);

    return phi_body->take[index];
}

void live_remove(table_t *t, slice_t *lives, lir_var_t *var) {
    if (!table_exist(t, var->ident)) {
        return;
    }

    for (int i = 0; i < lives->count; ++i) {
        lir_var_t *item = lives->take[i];
        if (str_equal(item->ident, var->ident)) {
            slice_remove(lives, i);
            break;
        }
    }
    table_delete(t, var->ident);
}

void live_add(table_t *t, slice_t *lives, lir_var_t *var) {
    if (table_exist(t, var->ident)) {
        return;
    }

    slice_push(lives, var);
    table_set(t, var->ident, var);
}
