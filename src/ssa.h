#ifndef NAX_SRC_SSA_H_
#define NAX_SRC_SSA_H_

#include "utils/table.h"
#include "lir.h"

void ssa(closure_t *c);

// 计算支配者
void ssa_domers(closure_t *c);

lir_var_t *ssa_phi_body_of(slice_t *phi_body, slice_t *preds, basic_block_t *guide);

#endif //NAX_SRC_SSA_H_
