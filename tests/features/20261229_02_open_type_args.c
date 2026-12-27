#include "tests/test.h"

// types with default values are compared while their type arguments are open, fns are specialized before infer starts
int main(void) {
    feature_testar_test(NULL);
}
