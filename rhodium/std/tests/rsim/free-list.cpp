// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    take = 3;
    eval();
    CHECK(offered == 3 && ids[0] == 0 && ids[1] == 1 && ids[2] == 2);
    tick_model();
    take = 2;
    eval();
    CHECK(busy == 7 && offered == 2 && ids[0] == 3 && ids[1] == 4);
    tick_model();
    take = 0;
    eval();
    CHECK(busy == 31 && !offered);
    release_0_in = {.pvalid = 1, .pbits = 4};
    release_1_in = {.pvalid = 1, .pbits = 1};
    take = 1;
    eval();
    CHECK(offered == 2 && ids[0] == 1 && ids[1] == 4);
    tick_model();
    release_0_in = release_1_in = {};
    take = 0;
    eval();
    CHECK(busy == 15 && offered == 1 && ids[0] == 4);
    tick_model();
    CHECK(busy == 15);
  });
}
