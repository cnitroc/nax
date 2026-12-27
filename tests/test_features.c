#include <stdio.h>
#include <string.h>

// test_cases.inc has a TEST_CASE(name) for each test of features and x, see CMakeLists.txt
#define TEST_CASE(name) int test_main_##name(void);
#include "test_cases.inc"
#undef TEST_CASE

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test name>\n", argv[0]);
        return 2;
    }

#define TEST_CASE(name) \
    if (strcmp(argv[1], #name) == 0) return test_main_##name();
#include "test_cases.inc"

    fprintf(stderr, "no test %s\n", argv[1]);
    return 2;
}
