#ifndef NAX_SRC_PARALLEL_H_
#define NAX_SRC_PARALLEL_H_

#include "src/types.h"
#include "utils/slice.h"

/**
 * Runs fn(ctx, i) for each i of [0, n), on one thread per core. A thread takes the next i when it is done with one, so
 * the items start in order and end in any. What fn makes must not depend on which thread runs it or on what the other
 * items have done. With --verbose and in a build that dumps the passes it is one thread: the log is read in order.
 * A compile error ends its item only. When all are done the one of the smallest i is reported and ends the build.
 */
void parallel_for(int n, void (*fn)(void *ctx, int i), void *ctx);

/**
 * A closure a pass works on beside the others. The passes write the names they make, the line they are at and their
 * errors into the module of the closure, so each closure gets a copy of it while a pass runs.
 */
typedef struct {
    closure_t *closure;
    module_t *module;
    module_t view; // the copy, closure->module points to it while the pass runs
    int first_name; // view.var_unique_count at the start
    int64_t unnamed_unique_count; // the same two for the names of a module without a name
    int64_t first_unnamed;
} closure_task_t;

// a task for each closure of the modules in order, closure->id is its index
closure_task_t *closure_tasks_new(slice_t *modules, int *count);

// fn(ctx, closure). An error ends this closure only, closure_task_finish reports it
void closure_task_run(closure_task_t *task, void (*fn)(void *ctx, closure_t *c), void *ctx);

/**
 * To be called on one thread for each task in the order the closures have without threads: the first error ends the
 * build. Returns how many names the pass took from the module, which counts on as if it had run in order. The next
 * pass must not make a name this one made.
 */
int closure_task_finish(closure_task_t *task);

#endif // NAX_SRC_PARALLEL_H_
