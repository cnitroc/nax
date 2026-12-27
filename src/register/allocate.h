#ifndef NAX_SRC_REGISTER_ALLOCATE_H_
#define NAX_SRC_REGISTER_ALLOCATE_H_

#include "utils/slice.h"
#include "utils/linked.h"
#include "interval.h"

#define SET_USE_POS(_index, _pos) \
    set_pos(use_pos, _index, _pos)

#define SET_BLOCK_POS(_index, _pos) \
    set_pos(block_pos, _index, _pos); \
    set_pos(use_pos, _index, _pos);

// an interval with a register that did not end yet, with what the walk asks of it at every step
typedef struct {
    interval_t *interval;
    int next; // up to there it stays in the list it is in: where the range at hand ends, or the next one starts
    uint8_t assigned;
    uint8_t alloc_type;
} live_t;

// in the order they came to the list
typedef struct {
    live_t *items;
    int count;
    int cap;
} live_list_t;

typedef struct {
    linked_t *unhandled;
    live_list_t active; // the ones that cover the start of current
    live_list_t inactive; // the ones in a hole there
    interval_t *current; // 正在分配的寄存器
    slice_t *call_ids; // ids of the calls, ascending, when a value lives across a call in a callee-saved register
} allocate_t;

/**
 * 主分配方法
 */
void allocate_walk(closure_t *c);

bool allocate_free_reg(closure_t *c, allocate_t *a);

/**
 * 当没有物理寄存器用于分配时，则需要使用该方法，选择最长时间空闲的 interval 进行溢出
 * @param a
 * @return
 */
bool allocate_block_reg(closure_t *c, allocate_t *a);

/**
 * 将 interval 按照 first_range.from 有序插入到 unhandled 中
 * @param to
 * @param unhandled
 */
void sort_to_unhandled(linked_t *unhandled, interval_t *to);

#endif //NAX_SRC_REGISTER_ALLOCATE_H_
