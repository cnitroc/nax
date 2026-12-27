#ifndef NAX_SRC_LIB_TABLE_H_
#define NAX_SRC_LIB_TABLE_H_

#include "helper.h"

// hash_string 表写入负载
#define TABLE_MAX_LOAD 0.75

typedef struct {
    char *key;
    void *value;
    uint32_t hash; // of key, compared before the strings are
    uint32_t len; // strlen of key
} table_entry;

typedef struct {
    int count;
    int capacity;
    table_entry *entries;
} table_t;

// the hash the tables use, the low bits are the mixed ones
uint32_t table_hash(const char *key, size_t len);

table_t *table_new();

void table_init(table_t *t);

static inline void table_free(table_t *t) {
    for (int i = 0; i < t->capacity; i++) {
        if (t->entries[i].key != NULL) {
            free(t->entries[i].key);
        }
    }
    free(t->entries);
    free(t);
}

bool table_exist(table_t *t, string key);

void *table_get(table_t *t, string key);

bool table_set(table_t *t, string key, void *value);

void table_delete(table_t *t, string key);

void table_adjust(table_t *t, int capacity);

// a table of counts: the count of key, 0 when it has none
static inline int table_count(table_t *t, string key) {
    return (int) (intptr_t) table_get(t, key);
}

// add delta to the count of key
void table_add(table_t *t, string key, intptr_t delta);

static inline void table_incr(table_t *t, string key) {
    table_add(t, key, 1);
}

#endif //NAX_SRC_LIB_TABLE_H_
