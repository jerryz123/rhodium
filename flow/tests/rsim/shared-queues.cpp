// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <deque>
#include <random>
int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    std::deque<unsigned> pending[2];
    std::mt19937 gen(12);
    for (unsigned cycle = 0; cycle < 2000; ++cycle) {
      destination = gen() % 2;
      ingress_in.pvalid = gen() % 5 != 0;
      ingress_in.pbits = cycle & 255;
      egress_0_in.pready = gen() % 3 == 0;
      egress_1_in.pready = gen() % 3 == 0;
      eval();
      CHECK(ingress_out.pready == (pending[0].size() + pending[1].size() < 5));
      auto drain = [&](unsigned i, auto port, bool ready) {
        CHECK(port.pvalid == !pending[i].empty());
        if (port.pvalid) {
          CHECK(port.pbits == pending[i].front());
          if (ready) pending[i].pop_front();
        }
      };
      drain(0, egress_0_out, egress_0_in.pready);
      drain(1, egress_1_out, egress_1_in.pready);
      if (ingress_in.pvalid && ingress_out.pready)
        pending[destination].push_back(ingress_in.pbits);
      tick_model();
    }
  });
}
