#include "slice.h"
#include "helper.h"
#include "stdlib.h"
#include <assert.h>

// what an empty slice points at, a read of take[0] finds NULL there
static void *const slice_empty[8];

slice_t *slice_new() {
    slice_t *s = mallocz(sizeof(slice_t));
    s->count = 0;
    s->take = (void **) slice_empty;
    s->capacity = 0;
    return s;
}

void slice_grow(slice_t *s) {
    if (s->capacity == 0) {
        s->capacity = 8;
        s->take = mallocz(sizeof(void *) * s->capacity);
        return;
    }
    s->capacity *= 2;
    s->take = realloc(s->take, sizeof(void *) * s->capacity);
}

static void slice_free_take(slice_t *s) {
    if (s->capacity > 0) {
        free(s->take);
    }
}

slice_t *slice_capacity_new(int capacity) {
    slice_t *s = slice_new();
    if (capacity > 0) {
        s->take = mallocz(sizeof(void *) * capacity);
        s->capacity = capacity;
    }
    return s;
}

void slice_insert(slice_t *s, int index, void *value) {
    if (s->count == s->capacity) {
        slice_grow(s);
    }
    for (int i = s->count; i > index; --i) {
        s->take[i] = s->take[i - 1];
    }
    s->take[index] = value;
    s->count++;
}

void slice_free(slice_t *s) {
    if (s == NULL) {
        return;
    }
    slice_free_take(s);
    free(s);
}

void slice_concat(slice_t *dst, slice_t *src) {
    assert(src);
    for (int i = 0; i < src->count; ++i) {
        slice_push(dst, src->take[i]);
    }
}

void slice_concat_free(slice_t *dst, slice_t *src) {
    assert(src);
    for (int i = 0; i < src->count; ++i) {
        slice_push(dst, src->take[i]);
    }
    slice_free_take(src);
    free(src);
}

/**
 * @param s
 * @param i
 * @return
 */
void *slice_remove(slice_t *s, int i) {
    void *value = s->take[i];
    for (int j = i; j < s->count - 1; ++j) {
        s->take[j] = s->take[j + 1]; // 从 i 开始重拍
    }
    s->count--;
    return value;
}