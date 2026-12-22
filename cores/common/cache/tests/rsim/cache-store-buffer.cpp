// Checks the committed-store FIFO, youngest-store forwarding, hazards and drain order.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
using store_t = std::remove_cvref_t<decltype(enqueue_in.pbits)>;

// Exercise the top implemented physical bit and a nonzero row within each line.
constexpr std::uint64_t address(unsigned entry) {
  return (UINT64_C(1) << 32) + 4096 * (entry + 1) + 16;
}
constexpr std::uint64_t row(unsigned entry) { return address(entry) >> 3; }

void enqueue(store_t store) {
  enqueue_in = {.pvalid = 1, .pbits = store};
  eval();
  CHECK(enqueue_out.pready);
  tick_model();
  enqueue_in = {};
}

void check_forwarding(unsigned start) {
  reset = 1; tick_model(); reset = 0;
  drain_in.pready = 0;
  query_address = probe_address = address(0);
  query_mask = 0x0f;
  const store_t old{.prow_unumber = row(0), .pdata = 0x12345678, .pmask = 0xff};
  const store_t newer{.prow_unumber = row(0), .pdata = 0xdeadbeef, .pmask = 0x0f};
  const store_t partial{.prow_unumber = row(0), .pdata = 0xab00, .pmask = 0x02};
  for (unsigned i = 0; i < start; ++i) {
    enqueue(old);
    drain_in.pready = 1; tick_model(); drain_in.pready = 0;
  }
  enqueue(old);
  enqueue(newer);
  enqueue({.prow_unumber = row(0), .pdata = UINT64_C(0x5500000000), .pmask = 0x10});
  enqueue({.prow_unumber = row(1), .pdata = 0x9876, .pmask = 0xff});
  enqueue_in = {.pvalid = 1, .pbits = partial};
  eval();
  CHECK(full && !enqueue_out.pready && forward_out.pvalid && forward_out.pbits == newer.pdata);
  // Replacement takes precedence immediately. Never fall through a younger
  // partial overlap to older complete data, even while the head drains.
  drain_in.pready = full_drain = 1;
  eval();
  CHECK(enqueue_out.pready && word_hazard && !forward_out.pvalid);
  query_mask = 0x02; eval();
  CHECK(forward_out.pvalid && forward_out.pbits == partial.pdata);
  tick_model();
  enqueue_in = {};
  drain_in.pready = full_drain = 0;
  query_mask = 0x0f; eval();
  CHECK(word_hazard && !forward_out.pvalid && queued_line_hazard);
  query_mask = 0x01; eval();
  CHECK(forward_out.pvalid && forward_out.pbits == newer.pdata);
  enqueue_in = {.pvalid = 1, .pbits = old};
  drain_in.pready = full_drain = 1;
  query_mask = 0xff; eval();
  CHECK(forward_out.pvalid && forward_out.pbits == old.pdata);
  tick_model();
  enqueue_in = {};
  drain_in.pready = full_drain = 0;
  eval();
  CHECK(forward_out.pvalid && forward_out.pbits == old.pdata);
  query_address |= UINT64_C(1) << 33; eval();
  CHECK(!forward_out.pvalid && !word_hazard);
}

void run_case() {
  reset = 1;
  tick_model();
  reset = 0;
  CHECK(empty && !full && enqueue_out.pready && count == 0 &&
        !drain_out.pvalid);
  enqueue_in = {.pvalid = 1,
                .pbits = {.prow_unumber = row(0),
                          .pway = 0,
                          .pdata = UINT64_C(4386),
                          .pmask = UINT64_C(3),
                          .pmark_udirty = 1}};
  query_address = address(0) + 1;
  query_mask = UINT64_C(2);
  probe_address = address(0) + 32;
  eval();
  CHECK(word_hazard && line_hazard && !queued_word_hazard &&
        !queued_line_hazard);
  // Bit 33 is within the CHI address but just outside this buffer's RAM bound.
  const auto alias_bit = UINT64_C(1) << 33;
  query_mask = 0xfc;
  eval();
  CHECK(!word_hazard && line_hazard); // Same row, disjoint bytes.
  query_mask = 2;
  query_address |= alias_bit;
  eval();
  CHECK(!word_hazard && line_hazard);
  query_address = address(0);
  probe_address |= alias_bit;
  eval();
  CHECK(word_hazard && !line_hazard);
  tick_model();
  enqueue_in = {};
  enqueue({.prow_unumber = row(1),
           .pway = 1,
           .pdata = UINT64_C(13124),
           .pmask = UINT64_C(12),
           .pmark_udirty = 0});
  enqueue({.prow_unumber = row(2),
           .pway = 0,
           .pdata = UINT64_C(21862),
           .pmask = UINT64_C(48),
           .pmark_udirty = 0});
  enqueue({.prow_unumber = row(3),
           .pway = 1,
           .pdata = UINT64_C(30600),
           .pmask = UINT64_C(192),
           .pmark_udirty = 0});
  CHECK(count == 4 && full && !enqueue_out.pready && !empty &&
        drain_out.pbits.prow_unumber == row(0));
  for (int entry = 0; entry < 4; entry++) {
    query_address = address(entry);
    query_mask = entry == 0   ? UINT64_C(3)
                 : entry == 1 ? UINT64_C(12)
                 : entry == 2 ? UINT64_C(48)
                              : UINT64_C(192);
    probe_address = query_address + 32;
    eval();
    CHECK(word_hazard && queued_word_hazard && line_hazard &&
          queued_line_hazard);
    query_mask ^= 0xff;
    eval();
    CHECK(!word_hazard && !queued_word_hazard && queued_line_hazard);
    query_mask = 0xff;
    query_address |= alias_bit;
    eval();
    CHECK(!word_hazard && !queued_word_hazard && line_hazard);
    query_address = address(entry);
    probe_address |= alias_bit;
    eval();
    CHECK(word_hazard && !line_hazard && !queued_line_hazard);
    probe_address = query_address + 32;
    query_address += 8;
    query_mask = UINT64_C(255);
    eval();
    CHECK(!word_hazard);
    query_address += UINT64_C(1048576);
    probe_address += UINT64_C(1048576);
    eval();
    CHECK(!word_hazard && !line_hazard);
  }
  for (unsigned repeat_index = 0; repeat_index < (10); ++repeat_index)
    tick_model();
  CHECK(urgent && drain_out.pbits.pdata == UINT64_C(4386) &&
        drain_out.pbits.pmark_udirty);

  enqueue_in = {.pvalid = 1,
                .pbits = {.prow_unumber = row(4),
                          .pway = 0,
                          .pdata = UINT64_C(39338),
                          .pmask = UINT64_C(255),
                          .pmark_udirty = 0}};
  drain_in.pready = 1;
  full_drain = 1;
  eval();
  CHECK(enqueue_out.pready);
  tick_model();
  enqueue_in = {};
  drain_in.pready = 0;
  full_drain = 0;
  CHECK(count == 4 && full && drain_out.pbits.prow_unumber == row(1) &&
        !urgent);

  drain_in.pready = 1;
  CHECK(drain_out.pbits.prow_unumber == row(1));
  tick_model();
  CHECK(drain_out.pbits.prow_unumber == row(2));
  tick_model();
  CHECK(drain_out.pbits.prow_unumber == row(3));
  tick_model();
  CHECK(drain_out.pbits.prow_unumber == row(4));
  tick_model();
  CHECK(empty && !full && count == 0 && !drain_out.pvalid);
  for (unsigned start = 0; start < 4; ++start) check_forwarding(start);
}

int main() { return run_test(run_case); }
