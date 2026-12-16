// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    request_in.pvalid = 1;
    for (unsigned owner = 0; owner < 4; ++owner) {
      no_work = owner == 2;
      eval();
      CHECK(available && allocate_id == owner && !reclaimed_out.pvalid);
      tick_model();
    }
    request_in.pvalid = 0;
    CHECK(!available);
    external_fault_in = {.pvalid = 1, .pbits = 1};
    externally_finished[1] = externally_finished[3] = 1;
    tick_model();
    CHECK(!reclaimed_out.pvalid && closed[1] && closed[2] && closed[3]);
    external_fault_in = {};
    externally_finished = {};
    externally_finished[0] = 1;
    tick_model();
    externally_finished = {};
    for (unsigned owner = 0; owner < 4; ++owner) {
      CHECK(reclaimed_out.pvalid && reclaimed_out.pbits == owner);
      CHECK(retire_out.pvalid == (owner != 1));
      tick_model();
    }
    CHECK(!active && available && allocate_id == 0);
  });
}
