// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <initializer_list>

using Word = decltype(response_in.pbits.pdata);
constexpr unsigned unmasked = 1u << 25, e32 = 6u << 12;
constexpr unsigned load = unmasked | e32 | 0x07, store = unmasked | e32 | 0x27;
constexpr unsigned move = (23u << 26) | unmasked | (6u << 15) | 0x57;

static void step() {
  CHECK(test_cycles < 300);
  tick_model();
  eval();
}

static void offer(unsigned insn, Word integer, Word fp, bool packed, unsigned length, Word byte_stride = 8) {
  instruction = insn;
  scalar = integer;
  fp_scalar = fp;
  stride = byte_stride;
  packed_memory = packed;
  vl = length;
  request_valid = 1;
  eval();
}

static void accept() {
  while (!request_ready) step();
  step();
  request_valid = 0;
  eval();
}

static void pending(unsigned address, bool packed) {
  while (!resolution_out.pvalid) step();
  CHECK(resolution_out.pbits.paddress == address && resolution_out.pbits.ppacked == packed);
  CHECK(resolution_out.pbits.penabled);
}

static void decide() {
  decision_hold = 0;
  eval();
  step();
  decision_hold = 1;
  eval();
}

static void handoff() {
  CHECK(resolution_out.pvalid && resolution_out.pbits.plast && !request_ready);
  decision_hold = 0;
  eval();
  CHECK(sequencing_finished && request_ready);
  accept(); // The old memory tail and the new descriptor transfer on the same edge.
  decision_hold = 1;
  eval();
}

static Word mask_to_fused(bool old_vd_is_product, Word old_vd) {
  // vmand.mm v19,v9,v8 immediately precedes vfmacc.vv or vfmadd.vv v18,v9,v8.
  offer((25u << 26) | unmasked | (9u << 20) | (8u << 15) | (2u << 12) | (19u << 7) | 0x57, 0, 0, false, 1);
  accept();
  offer(((old_vd_is_product ? 40u : 44u) << 26) | unmasked | (8u << 20) | (9u << 15) |
        (1u << 12) | (18u << 7) | 0x57, 0, 0, false, 1);
  accept();
  while (!fp_request_out.pvalid) step();
  const auto tag = fp_request_out.pbits.ptag;
  const auto boxed = [](Word word) { return ~Word(UINT32_MAX) | word; };
  for (unsigned i = 0; i < 3; ++i) {
    const auto& req = fp_request_out.pbits;
    CHECK(fp_request_out.pvalid && !fp_request_in.pready && req.ptag == tag);
    CHECK(req.pleft == boxed(old_vd_is_product ? old_vd : 0x11112222));
    CHECK(req.pright == boxed(0x33334444));
    CHECK(req.pthird == boxed(old_vd_is_product ? 0x11112222 : old_vd));
    step();
  }
  fp_request_in.pready = 1;
  step();
  fp_request_in.pready = 0;
  const Word writeback = old_vd + 1;
  fp_result_in.pbits.ptag = tag;
  fp_result_in.pbits.pvalue = boxed(writeback);
  fp_result_in.pvalid = 1;
  eval();
  while (!fp_result_out.pready) step();
  step();
  fp_result_in.pvalid = 0;
  while (active) step();
  return writeback;
}

int main() {
  return run_test([] {
    reset = issue_ready = decision_hold = 1;
    step();
    reset = 0;
    vtype = 2 << 3; // e32,m1
    offer(load | (8u << 7), 0x100, 0xaaaa, true, 1);
    accept();
    offer(load | (2u << 26) | (3u << 20) | (9u << 7), 0x240, 0xbbbb, false, 2);
    pending(0x100, true);
    hit_data = 0x11112222;
    handoff(); // packed base -> ordinary base and stride (8, not EEW)

    constexpr Word gpr = 0x12345, bad_box = 0x3f800000;
    offer(move | (4u << 12) | (16u << 7), gpr, 0xcccc, false, 1);
    pending(0x240, false);
    hit_data = 0x33334444;
    decide();
    pending(0x248, false);
    hit_data = 0x55556666;
    handoff(); // stalled strided tail -> integer operand
    offer(move | (5u << 12) | (17u << 7), 0xdddd, bad_box, false, 1);
    accept(); // FP move with a different source on the very next offer

    auto readback = [&](unsigned vd, std::initializer_list<unsigned> words) {
      offer(store | (vd << 7), 0x380, 0xeeee, false, words.size());
      accept();
      unsigned address = 0x380;
      for (auto word : words) {
        pending(address, false);
        CHECK(resolution_out.pbits.pstore);
        if (std::uint32_t(resolution_out.pbits.pstore_udata) != word)
          throw std::runtime_error("v" + std::to_string(vd) + " readback mismatch: expected " + std::to_string(word) +
                                   ", got " + std::to_string(std::uint32_t(resolution_out.pbits.pstore_udata)));
        decide();
        address += 4;
      }
    };
    readback(8, {0x11112222});
    readback(9, {0x33334444, 0x55556666});
    readback(16, {gpr});
    constexpr unsigned fp_word = sizeof(Word) == 8 ? 0x7fc00000u : unsigned(bad_box);
    readback(17, {fp_word});
    while (active) step();

    // An older descending store must keep its base and stride while a VF
    // offer waits. Then stall VF issue with a younger descending store offered.
    constexpr unsigned descending = store | (2u << 26) | (3u << 20) | (9u << 7);
    constexpr unsigned vfadd = unmasked | (8u << 20) | (5u << 15) | (5u << 12) | (21u << 7) | 0x57;
    constexpr Word raw_fp = sizeof(Word) == 8 ? Word(UINT64_C(0x135724683f800000)) : Word(0x7fa12345);
    offer(descending, 0x508, 0x1234, false, 2, Word(-8));
    accept();
    offer(vfadd, 0xabcd, raw_fp, false, 1, 0x2222);
    pending(0x508, false);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == 0x33334444);
    decide();
    pending(0x500, false);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == 0x55556666);
    handoff();
    fp_request_in.pready = 0;
    issue_ready = 0;
    offer(descending, 0x640, 0x9876, false, 2, Word(-16));
    for (unsigned i = 0; i < 3; ++i) {
      CHECK(!request_ready && !issued);
      step();
    }
    issue_ready = 1;
    eval();
    accept();
    while (!fp_request_out.pvalid) step();
    auto fp_tag = fp_request_out.pbits.ptag;
    for (unsigned i = 0; i < 3; ++i) {
      CHECK(fp_request_out.pvalid && fp_request_out.pbits.ptag == fp_tag);
      CHECK(fp_request_out.pbits.pright == raw_fp); // unboxing belongs to the FP service
      step();
    }
    fp_request_in.pready = 1;
    step();
    fp_request_in.pready = 0;
    fp_result_in.pbits.ptag = fp_tag;
    fp_result_in.pbits.pvalue = ~Word(0);
    fp_result_in.pvalid = 1;
    eval();
    while (!fp_result_out.pready) step();
    step();
    fp_result_in.pvalid = 0;
    pending(0x640, false);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == 0x33334444);
    decide();
    pending(0x630, false);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == 0x55556666);
    decide();
    while (active) step();

    // A two-field store uses prepared v16/v17 data, not the direct-store bypass.
    // Hold a different scalar move at admission while the store cannot issue.
    issue_ready = 0;
    offer(store | (1u << 29) | (16u << 7), 0x500, 0xbadd, true, 1);
    accept();
    constexpr unsigned next_scalar = 0x2468ace;
    offer(move | (4u << 12) | (18u << 7), next_scalar, 0xbeef, false, 1);
    for (unsigned i = 0; i < 5; ++i) {
      CHECK(!issued && !request_ready);
      step();
    }
    issue_ready = 1;
    eval();
    pending(0x500, true);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == gpr);
    if constexpr (sizeof(Word) == 8) {
      CHECK((std::uint64_t(resolution_out.pbits.pstore_udata) >> 32) == fp_word);
    } else {
      decide();
      pending(0x504, true);
      CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == fp_word);
    }
    handoff();
    readback(18, {next_scalar});
    while (active) step();
    const Word acc = mask_to_fused(false, next_scalar);
    const Word product = mask_to_fused(true, acc);
    readback(18, {static_cast<unsigned>(product)});
    while (active) step();

    // Both clients use port 0: prepare v16/v17, then read v9
    // for an ordinary store accepted on the packed tail's authorization.
    constexpr unsigned segmented_store = store | (1u << 29) | (16u << 7);
    offer(segmented_store, 0x700, 0, true, 1);
    accept();
    offer(store | (9u << 7), 0x780, 0, false, 1);
    pending(0x700, true);
    auto check_packed = [&](Word data) {
      for (unsigned i = 0; i < 3; ++i) {
        CHECK(!request_ready && resolution_out.pvalid && resolution_out.pbits.pstore);
        CHECK(resolution_out.pbits.pstore_udata == data);
        step();
      }
    };
    if constexpr (sizeof(Word) == 8) {
      check_packed(Word((std::uint64_t(fp_word) << 32) | gpr));
    } else {
      check_packed(gpr);
      decide();
      pending(0x704, true);
      check_packed(fp_word);
    }
    handoff();
    pending(0x780, false);
    CHECK(resolution_out.pbits.pstore && std::uint32_t(resolution_out.pbits.pstore_udata) == 0x33334444);
    decide();
    while (active) step();

    // Enter Read, then cancel on the first source-row read edge. Releasing
    // the issue stall must not resurrect the canceled segmented store.
    issue_ready = 0;
    offer(segmented_store, 0x800, 0, true, 1);
    accept();
    step();
    cancel = 1;
    eval();
    CHECK(!issued && !resolution_out.pvalid);
    step();
    cancel = 0;
    issue_ready = 1;
    readback(8, {0x11112222});
    while (active) step();

    // Port 1 reads the gather index in v20 while issue is blocked. The
    // immediately following add must read v8 on that port, not v20.
    offer(move | (4u << 12) | (20u << 7), 1, 0, false, 1);
    accept();
    while (active) step();
    constexpr unsigned gather = (12u << 26) | unmasked | (9u << 20) | (20u << 15) | (21u << 7) | 0x57;
    constexpr unsigned add = unmasked | (21u << 20) | (8u << 15) | (22u << 7) | 0x57;
    issue_ready = 0;
    offer(gather, 0, 0, false, 1);
    accept();
    offer(add, 0, 0, false, 1);
    for (unsigned i = 0; i < 3; ++i) {
      CHECK(!request_ready && !issued);
      step();
    }
    issue_ready = 1;
    eval();
    CHECK(request_ready);
    accept();
    readback(21, {0x55556666});
    readback(22, {0x55556666 + 0x11112222});
    while (active) step();

    // Replace a certified packed store on its last read, one cycle before
    // the operand return. The next descriptor must not change its byte lane.
    issue_ready = 0;
    certify_page_zero = 1;
    offer(unmasked | (8u << 7) | 0x27, 0x981, 0, true, 1);
    accept();
    certify_page_zero = 0;
    offer(move | (4u << 12) | (23u << 7), 0xabcdef, 0, false, 1);
    step();
    CHECK(!request_ready && !issued);
    issue_ready = 1;
    eval();
    CHECK(sequencing_finished && request_ready && !issued);
    accept();
    CHECK(issued && issue_finished);
    pending(0x980, true);
    CHECK(resolution_out.pbits.pstore && resolution_out.pbits.pbyte_umask == 2);
    CHECK(((resolution_out.pbits.pstore_udata >> 8) & 0xff) == 0x22);
    decide();
    while (active) step();
    readback(23, {0xabcdef});
    while (active) step();
  });
}
