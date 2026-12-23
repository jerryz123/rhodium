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

void branch(Pc pc, Pc target, bool conditional = false, bool taken = true) {
  update_in = {1, {pc, target, 1, conditional, taken, 1, 2, 0, pc + 2}};
  tick_model();
  update_in = {};
}

void train(Pc pc, bool conditional = false) {
  branch(pc, pc + 256, conditional);
}

void collision(Pc remove, Pc pc) {
  invalidate_in = {1, remove};
  train(pc);
  invalidate_in = {};
}

void test_updates() {
  constexpr Pc pc = 0x346, alias = pc + 0x400, other = 0x380;
  train(pc);

  // Even a tag miss or a rejected invalidation owns the update port.
  collision(alias, other);
  lookup(pc, pc);
  lookup(other);
  collision(pc + 1, alias);
  lookup(pc, pc);
  if constexpr (sizeof(Pc) == 8) {
    constexpr Pc upper = Pc(UINT64_C(1) << 39);
    collision(pc | upper, other);
    lookup(pc, pc);
    lookup(other);
    train(alias | upper);
    lookup(pc, pc);
  }

  // An invalidation also vetoes a simultaneous training-driven removal.
  invalidate_in = {1, other};
  branch(pc, pc + 1);
  invalidate_in = {};
  lookup(pc, pc);

  // A hit suppresses training in a different bank as well as its own row.
  collision(pc, other);
  lookup(pc);
  lookup(other);
  train(pc);
  collision(pc, alias);
  lookup(alias);
  lookup(pc);

  // An older tag-checked removal must not erase a replacement installed
  // on either the SRAM return edge or the erase edge.
  for (bool at_erase : {false, true}) {
    train(pc);
    invalidate_in = {1, pc};
    tick_model();
    invalidate_in = {};
    if (at_erase) tick_model();
    train(alias);
    lookup(alias, alias);
  }

  // An odd target removes only the matching source, never a row alias.
  branch(pc, pc + 1);
  lookup(alias, alias);
  branch(alias, alias + 1, true, false);
  lookup(alias, alias);
  branch(alias, alias + 1);
  lookup(alias);

  // A non-branch correction also removes the old entry, even without taken.
  train(pc);
  update_in = {1, {pc, pc + 256, 0, 0, 0, 0, 0, 0, pc + 4}};
  tick_model();
  update_in = {};
  lookup(pc);

  invalidate_all_in.pvalid = 1;
  train(other);
  invalidate_all_in = {};
  lookup(other);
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
      branch(0x208, Pc(UINT64_C(0x100000300)));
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
    test_updates();
  });
}
