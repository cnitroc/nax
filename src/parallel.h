#ifndef NAX_SRC_PARALLEL_H_
#define NAX_SRC_PARALLEL_H_

/**
 * Runs fn(ctx, i) for each i of [0, n), on up to `threads` threads (0: one per core). A thread takes the next i when it
 * is done with one, so the items start in order and end in any. What fn makes must not depend on which thread runs it
 * or on what the other items have done.
 */
void parallel_for(int n, int threads, void (*fn)(void *ctx, int i), void *ctx);

#endif // NAX_SRC_PARALLEL_H_
