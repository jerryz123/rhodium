// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    ingress_0_in = {.pvalid = 1, .pbits = 10};
    ingress_1_in = {.pvalid = 1, .pbits = 11};
    ingress_2_in = {.pvalid = 1, .pbits = 12};
    auto check = [](unsigned lane, bool ready) {
      egress_in.pready = ready;
      eval();
      CHECK(egress_out.pvalid && chosen == lane && egress_out.pbits == 10 + lane);
      CHECK(ingress_0_out.pready == (ready && lane == 0));
      CHECK(ingress_1_out.pready == (ready && lane == 1));
      CHECK(ingress_2_out.pready == (ready && lane == 2));
      tick_model();
    };
    for (int round = 0; round < 4; ++round)
      for (unsigned lane : {0, 0, 1, 2, 2, 2}) {
        check(lane, false);
        check(lane, true);
      }
    check(0, true);
    ingress_0_in.pvalid = 0;
    check(1, true);
    ingress_0_in.pvalid = 1;
    check(2, true);
    ingress_2_in.pvalid = 0;
    check(0, true);
    check(0, true);
    ingress_0_in.pvalid = ingress_1_in.pvalid = 0;
    eval();
    CHECK(!egress_out.pvalid);
  });
}
