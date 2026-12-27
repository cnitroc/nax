#include "table.h"
#include "helper.h"
#include "stdlib.h"

void table_init(table_t *t) {
    t->count = 0;
    t->capacity = 0;
    t->entries = NULL;
}


// FxHash of rustc, a word of the key at a time
static uint32_t table_hash(const char *key, size_t len) {
    const uint64_t k = 0x517cc1b727220a95ULL;
    uint64_t hash = len;
    uint64_t word;
    while (len >= sizeof(word)) {
        memcpy(&word, key, sizeof(word));
        hash = (((hash << 5) | (hash >> 59)) ^ word) * k;
        key += sizeof(word);
        len -= sizeof(word);
    }
    if (len > 0) {
        word = 0;
        memcpy(&word, key, len);
        hash = (((hash << 5) | (hash >> 59)) ^ word) * k;
    }
    // the product mixes upwards, the index of an entry is taken from the low bits
    return (uint32_t) (hash >> 32);
}

/**
 * 寻找 hash 算法命中的 entry,可能是空桶或者已经存储了元素的桶，但是要需要考虑到开放寻址法
 * tombstone 相当于是一个删除占位符，由于采用了开放寻址法，所以我们无法简单的删除一个 entry。
 * 那会造成开放寻址寻找错误,开放寻址遇到 hash 冲突时会查找线性地址的下一个。删除有可能会造成中断。
 * capacity is a power of two
 */
static table_entry *table_find_entry(table_entry *entries, int capacity, const char *key, uint32_t hash, uint32_t len) {
    uint32_t mask = (uint32_t) capacity - 1;
    uint32_t index = hash & mask;

    table_entry *tombstone = NULL;
    for (;;) {
        table_entry *entry = &entries[index];

        if (entry->key == NULL) {
            if (entry->value == NULL) {
                return tombstone != NULL ? tombstone : entry;
            }

            // key = NULL, value 不为 NULL 表示这是一个被已经被删除的节点,被放置了 tombstone 在次数
            // 所以不只能停止遍历，继续进行开放寻址
            if (tombstone == NULL) {
                tombstone = entry;
            }
        } else if (entry->hash == hash && entry->len == len && memcmp(entry->key, key, len) == 0) {
            return entry;
        }

        // 使用开放寻址法解决 hash 冲突解决,如果当前 entry 已经被使用，则使用相邻的下一个 entry
        index = (index + 1) & mask;
    }
}

static table_entry *table_lookup(table_t *t, const char *key) {
    size_t len = strlen(key);
    return table_find_entry(t->entries, t->capacity, key, table_hash(key, len), (uint32_t) len);
}

void *table_get(table_t *t, string key) {
    assertf(t, "table is null, called: %s", key);

    if (t->count == 0) {
        return NULL;
    }

    table_entry *entry = table_lookup(t, key);
    if (entry->key == NULL) {
        return NULL;
    }

    return entry->value;
}

// the entry of key, made when the table has none
static table_entry *table_entry_of(table_t *t, const char *key, bool *is_new) {
    if (t->count + 1 > t->capacity * TABLE_MAX_LOAD) {
        int capacity = GROW_CAPACITY(t->capacity);
        table_adjust(t, capacity);
    }

    size_t len = strlen(key);
    uint32_t hash = table_hash(key, len);
    table_entry *entry = table_find_entry(t->entries, t->capacity, key, hash, (uint32_t) len);

    *is_new = entry->key == NULL;
    if (*is_new) {
        if (entry->value == NULL) {
            t->count++;
        }
        entry->key = strdup(key); // 由于需要内部使用，所以不依赖外部的 key
        entry->value = NULL;
        entry->hash = hash;
        entry->len = (uint32_t) len;
    }
    return entry;
}

bool table_set(table_t *t, char *key, void *value) {
    bool is_new;
    table_entry_of(t, key, &is_new)->value = value;
    return is_new;
}

void table_add(table_t *t, char *key, intptr_t delta) {
    bool is_new;
    table_entry *entry = table_entry_of(t, key, &is_new);
    entry->value = (void *) ((intptr_t) entry->value + delta);
}

void table_adjust(table_t *t, int capacity) {
    // 创建一个新的 entries 并初始化
    table_entry *entries = mallocz(sizeof(table_entry) * capacity);

    t->count = 0;
    for (int i = 0; i < t->capacity; i++) {
        table_entry *old_entry = &t->entries[i];
        if (old_entry->key == NULL) {
            continue;
        }

        // 重新分配到 new entries，但是依旧要考虑 hash_string 冲突
        table_entry *entry = table_find_entry(entries, capacity, old_entry->key, old_entry->hash, old_entry->len);
        *entry = *old_entry;
        t->count++;
    }

    // 释放旧 entries
    free(t->entries);
    t->entries = entries; // 修改指针值(而不是指针指向的数据的值)
    t->capacity = capacity;
}

table_t *table_new() {
    table_t *t = mallocz(sizeof(table_t));
    table_init(t);
    return t;
}

bool table_exist(table_t *t, char *key) {
    assert(t);
    if (t->count == 0) {
        return false;
    }

    table_entry *entry = table_lookup(t, key);
    if (entry->key == NULL) {
        return false;
    }

    return true;
}

/**
 * 由于使用了开放寻址法，所以不能直接清空 entries，而是需要需要删除的 value 置为 NULL 和 empty 区分开来
 * @param t
 * @param key
 */
void table_delete(table_t *t, char *key) {
    if (t->count == 0) {
        return;
    }

    table_entry *entry = table_lookup(t, key);
    if (entry->key == NULL) {
        return;
    }

    entry->key = NULL;
    entry->value = (void *) true;
}
