// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <algorithm>
#include <bit>
int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    // Visit every request set, start position, and legal prefix size.
    unsigned start = 0;
    for (unsigned target = 0; target < 5; ++target) {
      for (unsigned mask = 0; mask < 32; ++mask) {
        for (unsigned take = 0; take <= std::min(3, std::popcount(mask)); ++take) {
          for (unsigned i = 0; i < 5; ++i)
            requests[i] = i == (target + 4) % 5;
          accepted = 1;
          tick_model();
          start = target;
          for (unsigned i = 0; i < 5; ++i)
            requests[i] = (mask >> i) & 1;
          accepted = take;
          eval();
          unsigned count = 0, selected = 0;
          for (unsigned offset = 0; offset < 5 && count < 3; ++offset) {
            unsigned id = (start + offset) % 5;
            if (!requests[id]) continue;
            selected |= 1u << id;
            CHECK(offers.pordered[count] == (1u << id));
            ++count;
          }
          CHECK(offers.pcount == count && offers.pmask == selected);
          for (unsigned i = count; i < 3; ++i) CHECK(!offers.pordered[i]);
          if (take) start = (std::countr_zero(unsigned(offers.pordered[take - 1])) + 1) % 5;
          tick_model();
          for (auto &r : requests) r = 1;
          accepted = 0;
          eval();
          CHECK(offers.pordered[0] == (1u << start));
        }
      }
    }
  });
}
