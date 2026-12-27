#include "parallel.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "utils/helper.h"

#define PARALLEL_MAX_THREADS 64
// the passes walk the dominator tree and the expressions by recursion, as deep as on the main thread
#define PARALLEL_STACK_SIZE ((size_t) 16 << 20)

typedef struct {
    int n;
    void (*fn)(void *ctx, int i);
    void *ctx;
    atomic_int next;
} parallel_t;

static int core_count() {
#ifdef _WIN32
    int cores = pthread_num_processors_np();
#else
    int cores = (int) sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return cores > 0 ? cores : 1;
}

static void *parallel_run(void *arg) {
    parallel_t *p = arg;
    int i;
    while ((i = atomic_fetch_add_explicit(&p->next, 1, memory_order_relaxed)) < p->n) {
        p->fn(p->ctx, i);
    }
    return NULL;
}

void parallel_for(int n, int threads, void (*fn)(void *ctx, int i), void *ctx) {
    parallel_t p = {.n = n, .fn = fn, .ctx = ctx};
    atomic_init(&p.next, 0);

    if (threads <= 0) {
        threads = core_count();
    }
    threads = threads > n ? n : threads;
    threads = threads > PARALLEL_MAX_THREADS ? PARALLEL_MAX_THREADS : threads;

    // this thread works too. A thread that cannot be made leaves its share to the others
    pthread_t made[PARALLEL_MAX_THREADS];
    int count = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, PARALLEL_STACK_SIZE);
    while (count < threads - 1 && pthread_create(&made[count], &attr, parallel_run, &p) == 0) {
        count++;
    }
    pthread_attr_destroy(&attr);

    parallel_run(&p);
    for (int i = 0; i < count; ++i) {
        pthread_join(made[i], NULL);
    }
}
