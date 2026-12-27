#ifndef NAX_SRC_SEMANTIC_GLOBAL_EVAL_H_
#define NAX_SRC_SEMANTIC_GLOBAL_EVAL_H_

#include "src/ast.h"
#include "src/types.h"

// 对全局变量做编译期求值与内存布局初始化
void global_eval(module_t *m, ast_vardef_stmt_t *vardef);

#endif // NAX_SRC_SEMANTIC_GLOBAL_EVAL_H_
