// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <deque>
#include <random>
int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    const unsigned pushes = std::size(ingress_in.pbits);
    const unsigned pops = std::size(egress_out.pbits);
    const unsigned depth = pushes == 3 ? 5 : 2;
    std::deque<unsigned> pending;
    std::mt19937 gen(791);
    unsigned seq = 0;
    for (unsigned cycle = 0; cycle < 1500; ++cycle) {
      clear = cycle % 79 == 78;
      ingress_in.psendable = gen() % (pushes + 1);
      egress_in.preceivable = gen() % (pops + 1);
      for (auto &x : ingress_in.pbits) x = ++seq & 255;
      eval();
      unsigned size = pending.size();
      unsigned send = clear ? 0 : std::min(pops, size);
      unsigned remove = std::min<unsigned>(send, egress_in.preceivable);
      unsigned room = clear ? 0 : std::min(pushes, depth - size + remove);
      CHECK(count == size);
      CHECK(egress_out.psendable == send && ingress_out.preceivable == room);
      for (unsigned i = 0; i < send; ++i) CHECK(egress_out.pbits[i] == pending[i]);
      for (unsigned i = 0; i < remove; ++i) pending.pop_front();
      for (unsigned i = 0; i < std::min<unsigned>(room, ingress_in.psendable); ++i)
        pending.push_back(ingress_in.pbits[i]);
      if (clear) pending.clear();
      tick_model();
    }
  });
}
