// Checks eight-byte prediction order, shared-page eviction and writer priority.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

void train(int pc, bool conditional = 0, bool taken = 1) {
  tick_model();
  update_in = {UINT64_C(1),
               {((pc)&low_mask(64)), ((pc + 256) & low_mask(64)), UINT64_C(1),
                conditional, taken, UINT64_C(1), UINT64_C(0), UINT64_C(0),
                ((pc + 2) & low_mask(64))}};
  tick_model();
  update_in = {};
}
void check(std::uint64_t pc, std::int64_t selected) {
  cursor = ((pc)&low_mask(64));
  eval();
  CHECK(prediction.pvalid == (selected >= 0) &&
        (selected < 0 ||
         (prediction.ppc == ((selected)&low_mask(64)) &&
          prediction.ptarget == ((selected + 256) & low_mask(64)))));
}
constexpr std::uint64_t page(unsigned index) {
  return (std::uint64_t(index) << 14) + 0x100;
}

void install(std::uint64_t pc, std::uint64_t target) {
  update_in = {1, {pc, target, 1, 0, 1, 0, 0, 0, pc + 4}};
  tick_model();
  update_in = {};
}

void expect_target(std::uint64_t pc, std::uint64_t target) {
  cursor = pc;
  eval();
  CHECK(prediction.pvalid && prediction.ppc == pc && prediction.ptarget == target);
}

void seed_pages(bool full) {
  invalidate_all_in.pvalid = 1;
  tick_model();
  invalidate_all_in = {};
  for (unsigned i = 0; i < 6; i += 2)
    install(page(i), page(i + 1));
  install(page(6), page(full ? 7 : 6));
  install(page(2) + 8, page(0));
  install(page(1) + 8, page(4));
}

void check_page_evictions() {
  // With one free page, the source fills slot 7 and the target wraps to
  // slot 0. With no free page, the pair replaces both slots 0 and 1.
  for (bool full : {false, true}) {
    seed_pages(full);
    discover_in = {1, {1, page(8) + 16, page(9), 0, 0}};
    tick_model();
    discover_in = {};
    expect_target(page(8) + 16, page(9));
    check(page(2) + 8, -1); // Only the target referenced slot 0.
    check(page(full ? 8 : 9), -1); // Old slot 0 source must not reappear under its new tag.
    if (full)
      check(page(9) + 8, -1); // Old slot 1 source.
    else
      expect_target(page(1) + 8, page(4));
    expect_target(page(2), page(3));
    expect_target(page(6), page(full ? 7 : 6));
  }

  // Training protects its source at cursor 0; losing discovery would
  // evict both 0 and 1. A second reference to 0 must survive the collision.
  seed_pages(true);
  discover_in = {1, {1, page(9), page(10), 0, 0}};
  install(page(0), page(8));
  discover_in = {};
  expect_target(page(0), page(8));
  expect_target(page(2) + 8, page(0));
  check(page(8) + 8, -1);
  check(page(9), -1);

  // Cursor 2 is the existing target of discovery. Only slot 3 can go.
  discover_in = {1, {1, page(9) + 16, page(2), 0, 0}};
  tick_model();
  discover_in = {};
  expect_target(page(9) + 16, page(2));
  expect_target(page(2) + 8, page(0));
  check(page(2), -1);
  expect_target(page(4), page(5));
}

int main() {
  return run_test([] {
    reset = 1;
    cursor = 0;
    invalidate_all_in = {};
    update_in = {};
    discover_in = {};
    invalidate_in = {};

    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    reset = 0;

    train(UINT64_C(0x106));
    train(UINT64_C(0x104));
    train(UINT64_C(0x102));
    train(UINT64_C(0x100));
    for (int offset = 0; offset < 8; offset += 2)
      check(UINT64_C(256) + ((offset)&low_mask(64)),
            UINT64_C(256) + ((offset)&low_mask(64)));
    check(UINT64_C(0x108), -1);
    check(UINT64_C(4294967552), -1);
    tick_model();
    invalidate_in = {UINT64_C(1), UINT64_C(258)};
    tick_model();
    invalidate_in = {};
    check(UINT64_C(0x102), UINT64_C(0x104));
    train(UINT64_C(0x100), 1, 0);
    check(UINT64_C(0x100), UINT64_C(0x104));
    train(UINT64_C(0x100), 1, 1);
    check(UINT64_C(0x100), UINT64_C(0x100));
    train(UINT64_C(0x10e));
    check(UINT64_C(0x108), UINT64_C(0x10e));
    check(UINT64_C(0x10e), UINT64_C(0x10e));
    check(UINT64_C(0x110), -1);
    invalidate_all_in.pvalid = 1;
    check(UINT64_C(0x100), -1);
    tick_model();
    invalidate_all_in.pvalid = 0;
    check(UINT64_C(0x106), -1);
    check_page_evictions();
  });
}
