#include "arena.h"

#define ARENA_CHUNK_SIZE ((size_t) 4 << 20)
// a block this large gets a chunk of its own, the rest of the current one stays in use
#define ARENA_LARGE (ARENA_CHUNK_SIZE / 8)

_Thread_local arena_t arena_thread;

void *arena_alloc_chunk(size_t size) {
    size_t need = ((size + 7) & ~(size_t) 7) + ARENA_HEADER;
    if (need < size) {
        return NULL;
    }
    if (need >= ARENA_LARGE) {
        uint8_t *own = calloc(1, need);
        if (!own) {
            return NULL;
        }
        *(uint64_t *) own = size;
        return own + ARENA_HEADER;
    }

    uint8_t *chunk = calloc(1, ARENA_CHUNK_SIZE);
    if (!chunk) {
        return NULL;
    }
    arena_thread.cur = chunk;
    arena_thread.end = chunk + ARENA_CHUNK_SIZE;
    return arena_alloc(size);
}

void *arena_realloc(void *ptr, size_t size) {
    if (!ptr) {
        return arena_alloc(size);
    }
    uint64_t *header = (uint64_t *) ((uint8_t *) ptr - ARENA_HEADER);
    size_t old = *header;
    size_t old_end = (old + 7) & ~(size_t) 7;
    if (size <= old_end) {
        *header = size > old ? size : old;
        return ptr;
    }

    // the last block of the chunk grows where it is
    arena_t *a = &arena_thread;
    size_t new_end = (size + 7) & ~(size_t) 7;
    if ((uint8_t *) ptr + old_end == a->cur && new_end >= size && new_end - old_end <= (size_t) (a->end - a->cur)) {
        a->cur += new_end - old_end;
        *header = size;
        return ptr;
    }

    void *copy = arena_alloc(size);
    if (copy) {
        memcpy(copy, ptr, old);
    }
    return copy;
}
