// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    retire_ready = 1;
    allocate = 1;
    for (unsigned i = 0; i < 3; ++i) {
      eval();
      CHECK(available && allocate_id == i && !retire_valid);
      precompleted = i == 2;
      tick_model();
    }
    allocate = 0;
    completed[1] = 1;
    tick_model();
    completed[1] = 0;
    CHECK(!available && !retire_valid && oldest_id == 0);
    completed[0] = 1;
    retire_ready = 0;
    tick_model();
    completed[0] = 0;
    CHECK(retire_valid && !available && oldest_id == 0);
    tick_model();
    retire_ready = 1;
    for (unsigned i = 0; i < 3; ++i) {
      CHECK(retire_valid && oldest_id == i);
      allocate = i == 1;
      precompleted = 0;
      tick_model();
    }
    CHECK(oldest_id == 0 && live[0] && !closed[0] && !retire_valid);
  });
}
