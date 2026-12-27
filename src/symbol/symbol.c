#include "symbol.h"

#include <sched.h>

#include "utils/helper.h"

slice_t *symbol_fn_list;

slice_t *symbol_var_list;

/**
 * The table of the symbols, with open addressing like utils/table.h. The passes that run on all cores look up far more
 * symbols than they enter, so a lookup takes no lock: a slot is published by its symbol, and a table that is full is
 * replaced by a larger copy while the readers go on in the old one. To enter a symbol takes a lock. The symbols are spread
 * over many tables by their hash, so that two threads seldom want the same lock.
 */
typedef struct {
    const char *key;
    uint32_t hash;
    uint32_t len;
    _Atomic(symbol_t *) symbol; // stored last, NULL: the slot is free
} symbol_slot_t;

typedef struct {
    uint32_t count;
    uint32_t capacity; // a power of two
    symbol_slot_t *slots;
} symbol_map_t;

#define SYMBOL_SHARD_BITS 6

// a lock is not in the cache line of another
typedef struct {
    _Alignas(128) _Atomic(symbol_map_t *) map;
    atomic_flag lock;
} symbol_shard_t;

static symbol_shard_t symbol_shards[1 << SYMBOL_SHARD_BITS];

// the slots of a map go by the low bits
static symbol_shard_t *symbol_shard(uint32_t hash) {
    return &symbol_shards[hash >> (32 - SYMBOL_SHARD_BITS)];
}

static symbol_map_t *symbol_map_new(uint32_t capacity) {
    symbol_map_t *map = NEW(symbol_map_t);
    map->capacity = capacity;
    map->slots = mallocz(sizeof(symbol_slot_t) * capacity);
    return map;
}

// The slot of key with its symbol, or the free one where it belongs and NULL. A reader has to take the symbol from here:
// by the time it looked into a free slot again, another key could be in it.
static symbol_slot_t *symbol_slot(symbol_map_t *map, const char *key, uint32_t hash, uint32_t len, symbol_t **symbol) {
    uint32_t mask = map->capacity - 1;
    for (uint32_t i = hash & mask;; i = (i + 1) & mask) {
        symbol_slot_t *slot = &map->slots[i];
        *symbol = atomic_load_explicit(&slot->symbol, memory_order_acquire);
        if (!*symbol) {
            return slot;
        }
        if (slot->hash == hash && slot->len == len && memcmp(slot->key, key, len) == 0) {
            return slot;
        }
    }
}

static symbol_t *symbol_map_get(const char *ident) {
    size_t len = strlen(ident);
    uint32_t hash = table_hash(ident, len);
    symbol_map_t *map = atomic_load_explicit(&symbol_shard(hash)->map, memory_order_acquire);
    symbol_t *symbol;
    symbol_slot(map, ident, hash, (uint32_t) len, &symbol);
    return symbol;
}

static void symbol_slot_fill(symbol_map_t *map, symbol_slot_t *slot, const char *key, uint32_t hash, uint32_t len,
                             symbol_t *s) {
    slot->key = key;
    slot->hash = hash;
    slot->len = len;
    map->count++;
    atomic_store_explicit(&slot->symbol, s, memory_order_release);
}

// false: s takes the place of another symbol of the same name
static bool symbol_map_set(symbol_t *s) {
    size_t len = strlen(s->ident);
    uint32_t hash = table_hash(s->ident, len);

    symbol_shard_t *shard = symbol_shard(hash);
    while (atomic_flag_test_and_set_explicit(&shard->lock, memory_order_acquire)) {
        sched_yield();
    }
    symbol_map_t *map = atomic_load_explicit(&shard->map, memory_order_relaxed);
    // half full at most, a lookup of a name that is not there goes on to the next free slot
    if ((map->count + 1) * 2 > map->capacity) {
        symbol_map_t *larger = symbol_map_new(map->capacity * 2);
        for (uint32_t i = 0; i < map->capacity; ++i) {
            symbol_slot_t *old = &map->slots[i];
            symbol_t *symbol = atomic_load_explicit(&old->symbol, memory_order_relaxed);
            if (symbol) {
                symbol_t *none;
                symbol_slot_t *slot = symbol_slot(larger, old->key, old->hash, old->len, &none);
                symbol_slot_fill(larger, slot, old->key, old->hash, old->len, symbol);
            }
        }
        atomic_store_explicit(&shard->map, larger, memory_order_release);
        map = larger;
    }

    symbol_t *former;
    symbol_slot_t *slot = symbol_slot(map, s->ident, hash, (uint32_t) len, &former);
    if (!former) {
        symbol_slot_fill(map, slot, s->ident, hash, (uint32_t) len, s);
    } else {
        atomic_store_explicit(&slot->symbol, s, memory_order_release);
    }
    atomic_flag_clear_explicit(&shard->lock, memory_order_release);
    return !former;
}

static ast_typedef_stmt_t *builtin_typedef_base(char *ident) {
    ast_typedef_stmt_t *stmt = NEW(ast_typedef_stmt_t);
    sc_map_init_sv(&stmt->method_table, 0, 0);
    stmt->ident = ident;
    stmt->params = NULL;
    stmt->type_expr = type_kind_new(TYPE_UNKNOWN);
    stmt->is_alias = false;
    stmt->is_interface = false;
    stmt->is_enum = false;
    stmt->is_tagged_union = false;
    stmt->impl_interfaces = NULL;
    stmt->hash = 0;
    return stmt;
}

static list_t *builtin_params_1(char *ident) {
    list_t *params = ct_list_new(sizeof(ast_generics_param_t));
    ast_generics_param_t *param = ast_generics_param_new(0, 0, ident);
    ct_list_push(params, param);
    return params;
}

static list_t *builtin_params_2(char *ident1, char *ident2) {
    list_t *params = ct_list_new(sizeof(ast_generics_param_t));
    ast_generics_param_t *param1 = ast_generics_param_new(0, 0, ident1);
    ast_generics_param_t *param2 = ast_generics_param_new(0, 0, ident2);
    ct_list_push(params, param1);
    ct_list_push(params, param2);
    return params;
}

static ast_typedef_stmt_t *builtin_typedef_simple(char *ident, type_kind kind) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    stmt->type_expr = type_kind_new(kind);
    return stmt;
}

static ast_typedef_stmt_t *builtin_typedef_vec(char *ident) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    stmt->params = builtin_params_1(TYPE_PARAM_T);

    type_t t = type_kind_new(TYPE_VEC);
    t.status = REDUCTION_STATUS_UNDO;
    t.vec = NEW(type_vec_t);
    t.vec->element_type = type_ident_new(TYPE_PARAM_T, TYPE_IDENT_GENERICS_PARAM);
    stmt->type_expr = t;
    return stmt;
}

static ast_typedef_stmt_t *builtin_typedef_set(char *ident) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    stmt->params = builtin_params_1(TYPE_PARAM_T);

    type_t t = type_kind_new(TYPE_SET);
    t.status = REDUCTION_STATUS_UNDO;
    t.set = NEW(type_set_t);
    t.set->element_type = type_ident_new(TYPE_PARAM_T, TYPE_IDENT_GENERICS_PARAM);
    stmt->type_expr = t;
    return stmt;
}

static ast_typedef_stmt_t *builtin_typedef_chan(char *ident) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    stmt->params = builtin_params_1(TYPE_PARAM_T);

    type_t t = type_kind_new(TYPE_CHAN);
    t.status = REDUCTION_STATUS_UNDO;
    t.chan = NEW(type_chan_t);
    t.chan->element_type = type_ident_new(TYPE_PARAM_T, TYPE_IDENT_GENERICS_PARAM);
    stmt->type_expr = t;
    return stmt;
}

static ast_typedef_stmt_t *builtin_typedef_map(char *ident) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    stmt->params = builtin_params_2(TYPE_PARAM_T, TYPE_PARAM_U);

    type_t t = type_kind_new(TYPE_MAP);
    t.status = REDUCTION_STATUS_UNDO;
    t.map = NEW(type_map_t);
    t.map->key_type = type_ident_new(TYPE_PARAM_T, TYPE_IDENT_GENERICS_PARAM);
    t.map->value_type = type_ident_new(TYPE_PARAM_U, TYPE_IDENT_GENERICS_PARAM);
    stmt->type_expr = t;
    return stmt;
}

static ast_typedef_stmt_t *builtin_typedef_tuple(char *ident) {
    ast_typedef_stmt_t *stmt = builtin_typedef_base(ident);
    type_tuple_t *tuple = NEW(type_tuple_t);
    tuple->elements = ct_list_new(sizeof(type_t));
    stmt->type_expr = type_new(TYPE_TUPLE, tuple);
    return stmt;
}

static void symbol_register_builtin_types() {
    symbol_table_set("bool", SYMBOL_TYPE, builtin_typedef_simple("bool", TYPE_BOOL), false);
    symbol_table_set("int", SYMBOL_TYPE, builtin_typedef_simple("int", TYPE_INT), false);
    symbol_table_set("uint", SYMBOL_TYPE, builtin_typedef_simple("uint", TYPE_UINT), false);
    symbol_table_set("float", SYMBOL_TYPE, builtin_typedef_simple("float", TYPE_FLOAT), false);
    symbol_table_set("i8", SYMBOL_TYPE, builtin_typedef_simple("i8", TYPE_INT8), false);
    symbol_table_set("i16", SYMBOL_TYPE, builtin_typedef_simple("i16", TYPE_INT16), false);
    symbol_table_set("i32", SYMBOL_TYPE, builtin_typedef_simple("i32", TYPE_INT32), false);
    symbol_table_set("i64", SYMBOL_TYPE, builtin_typedef_simple("i64", TYPE_INT64), false);
    symbol_table_set("u8", SYMBOL_TYPE, builtin_typedef_simple("u8", TYPE_UINT8), false);
    symbol_table_set("u16", SYMBOL_TYPE, builtin_typedef_simple("u16", TYPE_UINT16), false);
    symbol_table_set("u32", SYMBOL_TYPE, builtin_typedef_simple("u32", TYPE_UINT32), false);
    symbol_table_set("u64", SYMBOL_TYPE, builtin_typedef_simple("u64", TYPE_UINT64), false);
    symbol_table_set("f32", SYMBOL_TYPE, builtin_typedef_simple("f32", TYPE_FLOAT32), false);
    symbol_table_set("f64", SYMBOL_TYPE, builtin_typedef_simple("f64", TYPE_FLOAT64), false);
    symbol_table_set("string", SYMBOL_TYPE, builtin_typedef_simple("string", TYPE_STRING), false);

    symbol_table_set("vec", SYMBOL_TYPE, builtin_typedef_vec("vec"), false);
    symbol_table_set("set", SYMBOL_TYPE, builtin_typedef_set("set"), false);
    symbol_table_set("map", SYMBOL_TYPE, builtin_typedef_map("map"), false);
    symbol_table_set("chan", SYMBOL_TYPE, builtin_typedef_chan("chan"), false);
    symbol_table_set("tup", SYMBOL_TYPE, builtin_typedef_tuple("tup"), false);
    symbol_table_set(ERRSET_IDENT, SYMBOL_TYPE, builtin_typedef_simple(ERRSET_IDENT, TYPE_UINT32), false);
}

void symbol_init() {
    for (int i = 0; i < 1 << SYMBOL_SHARD_BITS; ++i) {
        atomic_store_explicit(&symbol_shards[i].map, symbol_map_new(64), memory_order_release);
        atomic_flag_clear_explicit(&symbol_shards[i].lock, memory_order_release);
    }
    symbol_fn_list = slice_new();
    symbol_var_list = slice_new();

    symbol_register_builtin_types();
}

static symbol_t *symbol_new(string ident, symbol_type_t type, void *ast_value, bool is_local, module_t *owner,
                            bool is_pub) {
    symbol_t *s = NEW(symbol_t);
    s->ident = ident;
    s->type = type;
    s->ast_value = ast_value;
    s->is_local = is_local;
    s->owner = owner;
    s->is_pub = is_pub;
    return s;
}

void symbol_list(symbol_t *symbol) {
    if (symbol->type == SYMBOL_FN) {
        slice_push(symbol_fn_list, symbol);
    }

    // the list serves the symbol table of the runtime, a local var is not in it
    if (symbol->type == SYMBOL_VAR && !symbol->is_local) {
        slice_push(symbol_var_list, symbol);
    }
}

symbol_t *symbol_table_put(string ident, symbol_type_t type, void *ast_value, bool is_local, module_t *owner,
                           bool is_pub) {
    symbol_t *s = symbol_new(ident, type, ast_value, is_local, owner, is_pub);
    symbol_map_set(s);
    return s;
}

// NULL when the ident had a symbol
static symbol_t *symbol_table_set_scoped(string ident, symbol_type_t type, void *ast_value, bool is_local,
                                         module_t *owner, bool is_pub) {
    symbol_t *s = symbol_new(ident, type, ast_value, is_local, owner, is_pub);
    bool is_new = symbol_map_set(s);
    symbol_list(s);
    return is_new ? s : NULL;
}

symbol_t *symbol_table_set(string ident, symbol_type_t type, void *ast_value, bool is_local) {
    return symbol_table_set_scoped(ident, type, ast_value, is_local, NULL, true);
}

symbol_t *symbol_table_set_module(string ident, symbol_type_t type, void *ast_value, module_t *owner, bool is_pub) {
    assert(owner);
    return symbol_table_set_scoped(ident, type, ast_value, false, owner, is_pub);
}

bool symbol_accessible_from(symbol_t *symbol, module_t *from) {
    return symbol && (!symbol->owner || symbol->owner == module_self(from) || symbol->is_pub);
}

symbol_t *symbol_table_get_noref(char *ident) {
    return symbol_map_get(ident);
}

symbol_t *symbol_table_get(char *ident) {
    symbol_t *s = symbol_map_get(ident);
    if (!s) {
        return NULL;
    }

    // linear runs on all cores: a symbol all of them name is written once, not each time
    if (!atomic_load_explicit(&s->is_used, memory_order_relaxed)) {
        atomic_store_explicit(&s->is_used, true, memory_order_relaxed);
    }

    return s;
}

symbol_t *symbol_typedef_add_method(char *typedef_ident, char *method_ident, ast_fndef_t *fndef) {
    symbol_t *symbol = symbol_table_get(typedef_ident);
    assert(symbol);
    assert(symbol->type == SYMBOL_TYPE);
    ast_typedef_stmt_t *typedef_stmt = symbol->ast_value;

    sc_map_put_sv(&typedef_stmt->method_table, method_ident, fndef);
}
