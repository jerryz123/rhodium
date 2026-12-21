// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

using Pc = decltype(update_in.pbits.ppc);

void launch(Pc pc) {
  lookup_in = {1, std::uint8_t((pc >> 3) & 127)};
  tick_model();
  lookup_in = {};
}

void check(Pc pc, Pc expected = 0) {
  cursor = pc;
  eval();
  CHECK(prediction.pvalid == (expected != 0));
  if (expected) {
    CHECK(prediction.ppc == expected);
    CHECK(prediction.ptarget == expected + 256);
    CHECK(prediction.pcompressed && prediction.pras_uaction == 2);
  }
}

void lookup(Pc pc, Pc expected = 0) {
  launch(pc);
  tick_model();
  check(pc, expected);
}

void train(Pc pc, bool conditional = false) {
  update_in = {1, {pc, pc + 256, 1, conditional, 1, 1, 2, 0, pc + 2}};
  tick_model();
  update_in = {};
}

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    lookup(0x100);
    for (Pc pc = 0x100; pc < 0x108; pc += 2) train(pc, true);
    conditional_taken = {};
    lookup(0x100);
    for (int i = 3; i >= 0; --i) {
      conditional_taken[i] = 1;
      lookup(0x100, 0x100 + 2 * i);
    }
    lookup(0x104, 0x104);
    lookup(0x500);
    train(0x500);
    lookup(0x100, 0x102);
    invalidate_in = {1, 0x100};
    tick_model();
    invalidate_in = {};
    lookup(0x500, 0x500); // Removing an alias must not clear the installed tag.
    invalidate_in = {1, 0x500};
    tick_model();
    invalidate_in = {};
    lookup(0x500); // Even the lookup immediately behind a removal misses.

    constexpr Pc high = Pc(-0x2000);
    train(high);
    train(0x208);
    launch(high);
    check(high);
    launch(0x208);
    check(high, high);
    tick_model();
    check(0x208, 0x208);
    if constexpr (sizeof(Pc) == 8) {
      lookup(Pc(UINT64_C(0x8000000208))); // Noncanonical alias.
      update_in = {1, {0x208, Pc(UINT64_C(0x100000300)), 1, 0, 1, 0, 0, 0, 0x20c}};
      tick_model();
      update_in = {};
      lookup(0x208);
    }
    lookup_in = {1, 0};
    train(high);
    lookup_in = {};
    tick_model();
    check(high); // No read-during-write dependency.
    lookup(high, high);
    launch(high);
    invalidate_all_in.pvalid = 1;
    tick_model();
    invalidate_all_in = {};
    check(high);
    lookup(high);
  });
}
