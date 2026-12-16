// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    append[0] = append[1] = 1;
    ids[0] = 4;
    ids[1] = 2;
    destinations[1] = 1;
    tick_model();
    CHECK(head[0] == 4 && head[1] == 2);
    pop[0] = 1;
    destinations[1] = 0;
    ids[0] = 3;
    ids[1] = 1;
    tick_model();
    CHECK(count[0] == 2 && head[0] == 3 && tail[0] == 1);
    ids[0] = 0;
    ids[1] = 4;
    pop[1] = 1;
    tick_model();
    CHECK(count[0] == 3 && head[0] == 1 && tail[0] == 4 && !count[1]);
    append = {};
    pop[1] = 0;
    tick_model();
    CHECK(head[0] == 0 && count[0] == 2);
    tick_model();
    CHECK(head[0] == 4 && count[0] == 1);
    tick_model();
    CHECK(count[0] == 0);
  });
}
