// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    for (unsigned word = 0; word < 64; ++word) {
      for (unsigned active = 0; active < 8; ++active) {
        data = word;
        enable = active;
        eval();
        unsigned live = 0, matches = 0, found = 3, sum = 0;
        unsigned low = 4, best = 4, selected = 0, min_lane = 0;
        unsigned updates = 0, plus = 0, transposed = 0, with_index = 0;
        bool two = false, no_three = true, one = false;
        for (unsigned i = 0; i < 3; ++i) {
          const auto x = (word >> (2 * i)) & 3;
          const bool on = active & (1 << i);
          if (x && !live) found = x;
          if (x) live |= 1 << i;
          if (x < low) { low = x; min_lane = i; }
          if (on && x < best) { best = x; selected = i; }
          two |= x == 2;
          no_three &= x != 3;
          one |= x == 1;
          matches += x != 0;
          sum += x;
          updates |= (x == 1 ? 2 : x) << (2 * i);
          plus |= ((x + 1) & 3) << (2 * i);
          with_index |= (on ? x : i) << (2 * i);
          transposed |= ((x & 1) << i) | ((x >> 1) << (3 + i));
        }
        CHECK(hits == live && total == matches && first == found);
        CHECK(first_item == (live ? found : 0));
        CHECK(full_count == (active & 1 ? 4 : 0));
        CHECK(!singleton && singleton_valid == bool(active & 2));
        CHECK(some == two && every == no_three && member == one);
        CHECK(present == (active != 0) && winner == selected && minimum == min_lane);
        CHECK(serial == ((1 - sum) & 3) && balanced == (sum & 3));
        CHECK(changed == updates && zipped == plus && indexed == with_index);
        CHECK(columns == transposed && rotated == transposed);
      }
    }
  });
}
