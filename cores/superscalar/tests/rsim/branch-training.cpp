// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <deque>
#include <random>

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    std::deque<unsigned> queue;
    std::mt19937 gen(557);
    for (unsigned cycle = 0; cycle < 500; ++cycle) {
      unsigned before = queue.size();
      clear_in.pvalid = cycle % 13 == 0;
      auto offer = [&](auto &lane, unsigned id) {
        lane.pvalid = (clear_in.pvalid || queue.size() < 3) && gen() % 2;
        lane.pbits.ptarget = id;
        if (lane.pvalid) queue.push_back(id);
      };
      offer(incoming_0_in, 3 * cycle);
      offer(incoming_1_in, 3 * cycle + 1);
      offer(incoming_2_in, 3 * cycle + 2);
      eval();
      CHECK(pending == before);
      if (clear_in.pvalid) queue.clear();
      CHECK(training_out.pvalid == !queue.empty());
      if (!queue.empty()) {
        CHECK(training_out.pbits.ptarget == queue.front());
        queue.pop_front();
      }
      tick_model();
    }
  });
}
