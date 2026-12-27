#include "tests/test.h"

static void test_basic() {
    char *raw = exec_output();
    assert_string_equal(raw, "handshake timeout\n");
}

int main(void) {
    TEST_BASIC
}
