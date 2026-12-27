#ifndef NAX_SRC_LOWER_LOWER_H_
#define NAX_SRC_LOWER_LOWER_H_

// room for the number of the final name
#define CONST_NAME_CAP(_prefix) (strlen(_prefix) + 32)

static inline void lower_imm_symbol(closure_t *c, lir_operand_t *imm_operand, linked_t *list, linked_t *symbol_operations) {
    lir_imm_t *imm = imm_operand->value;
    assert(imm);

    // check value exists, if exists assign unique var ident, and add lea global to var ident
    // and change op use imm to var ident
    char *key;
    if (imm->kind == TYPE_RAW_STRING) {
        key = str_connect("s:", imm->string_value);
    } else {
        // f32 and f64 constants with the same bits, such as 0.0, are not the same constant
        key = dsprintf("f%d:%" PRIu64, imm->kind, imm->uint_value);
    }

    asm_global_symbol_t *global_symbol = table_get(c->const_table, key);
    if (!global_symbol) {
        arena_keep_begin(); // the assembler reads the symbol
        // the name is one of the closure for now, all that refer to the constant share the string
        global_symbol = NEW(asm_global_symbol_t);
        global_symbol->name = mallocz(CONST_NAME_CAP(c->module->label_prefix));
        strcpy(global_symbol->name, ident_with_count(c->module->label_prefix, "g", c->const_count));
        global_symbol->const_key = strdup(key);
        global_symbol->const_names = c->module->var_unique_count;
        global_symbol->const_strlen = imm->strlen;
        c->const_count++;

        if (imm->kind == TYPE_RAW_STRING) {
            assert(imm->string_value);
            global_symbol->size = imm->strlen + 1;
            global_symbol->alignment = 1;
            global_symbol->value = (uint8_t *) imm->string_value;
        } else if (imm->kind == TYPE_FLOAT64) {
            global_symbol->size = type_kind_sizeof(imm->kind);
            global_symbol->alignment = type_kind_sizeof(imm->kind);
            global_symbol->value = memcpy(mallocz(sizeof(double)), &imm->f64_value, sizeof(double));
        } else if (imm->kind == TYPE_FLOAT32) {
            global_symbol->size = type_kind_sizeof(imm->kind);
            global_symbol->alignment = type_kind_sizeof(imm->kind);
            global_symbol->value = memcpy(mallocz(sizeof(float)), &imm->f32_value, sizeof(float));
        } else {
            assertf(false, "not support type %s", type_kind_str[imm->kind]);
        }

        slice_push(c->asm_symbols, global_symbol);
        table_set(c->const_table, key, global_symbol);
        arena_keep_end();
    }

    lir_symbol_var_t *symbol_var = NEW(lir_symbol_var_t);
    symbol_var->t = type_kind_new(imm->kind);
    symbol_var->ident = global_symbol->name;
    symbol_var->is_local = true;

    lir_operand_t *local_var_operand = NULL;
    // float 采用共享插入方案，然后尝试通过 interval split 进行优化
    if (imm->kind == TYPE_RAW_STRING) {
        symbol_var->t = type_kind_new(TYPE_ANYPTR);

        local_var_operand = temp_var_operand(c->module, type_kind_new(imm->kind));
        linked_push(list, lir_op_lea(local_var_operand, operand_new(LIR_OPERAND_SYMBOL_VAR, symbol_var)));
    } else {
        // 插入到函数开头，后续在尝试优化
        local_var_operand = table_get(c->local_imm_table, key);
        if (local_var_operand == NULL) {
            local_var_operand = temp_var_operand(c->module, type_kind_new(imm->kind));
            // add const flag
            lir_var_t *var = local_var_operand->value; // def
            var->flag |= FLAG(LIR_FLAG_CONST);
            var->imm_value.f64_value = imm->f64_value;
            var->remat_ops = linked_new();

            linked_push(symbol_operations, lir_op_nop_def(local_var_operand));

            // the allocator reloads the constant from its symbol, native finds a register for the address where the
            // load needs one
            linked_push(var->remat_ops, lir_op_move(local_var_operand, operand_new(LIR_OPERAND_SYMBOL_VAR, symbol_var)));
            table_set(c->local_imm_table, key, local_var_operand);
        }
    }

    // imm replace to local var
    lir_operand_t *temp_operand = lir_reset_operand(local_var_operand, imm_operand->pos);

    // use
    if (is_float(imm->kind)) {
        lir_var_t *var = temp_operand->value;
        var->flag |= FLAG(LIR_FLAG_CONST);
        var->imm_value.f64_value = imm->f64_value;
    }

    imm_operand->assert_type = temp_operand->assert_type;
    imm_operand->value = temp_operand->value;
}

/**
 * After the backend, in the order of the closures: the constants of c become symbols of the module m. One the module
 * has from an earlier closure gives its name to the ops of c, a new one gets a name of the module. first and last are
 * the names of m when the backend started c and when it was done, m->var_unique_count goes on as if the closures had
 * been compiled one after the other.
 */
static inline void lower_imm_symbols_merge(module_t *m, closure_t *c, int first, int last) {
    int made = 0;
    slice_t *symbols = slice_new();
    SLICE_FOR(c->asm_symbols) {
        asm_global_symbol_t *symbol = SLICE_VALUE(c->asm_symbols);
        if (!symbol->const_key) {
            slice_push(symbols, symbol);
            continue;
        }

        asm_global_symbol_t *known = table_get(m->global_symbol_table, symbol->const_key);
        if (known) {
            strcpy(symbol->name, known->name);
            continue;
        }
        int number = m->var_unique_count + (symbol->const_names - first) + made++;
        strcpy(symbol->name, ident_with_count(m->label_prefix, "g", number));
        symbol_table_set_raw_string(m, symbol->name, type_kind_new(TYPE_RAW_STRING), symbol->const_strlen);
        table_set(m->global_symbol_table, symbol->const_key, symbol);
        slice_push(symbols, symbol);
    }
    c->asm_symbols = symbols;
    m->var_unique_count += last - first + made;
}

#endif //NAX_SRC_LOWER_LOWER_H_
