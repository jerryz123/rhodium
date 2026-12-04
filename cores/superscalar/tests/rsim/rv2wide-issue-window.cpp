// SPDX-License-Identifier: Apache-2.0
#include "driver.hpp"
#ifndef GROUP_WIDTH
#define GROUP_WIDTH 2
#endif
constexpr unsigned group_width = GROUP_WIDTH;
using Instruction = std::remove_cvref_t<decltype(ingress_in.pbits.pentries[0])>;
using Fault = decltype(Instruction{}.pfault);
template <class T> constexpr bool has_guest = requires(T t) { t.pguest; };
constexpr unsigned xlen = sizeof(Instruction{}.ppc) * 8;
std::deque<Instruction> expected;
unsigned sequence = 0;

Instruction token(unsigned id) {
  Instruction result{};
  const std::uint64_t pcs[] = {0xffe, UINT64_C(0xffffffc000001ffc),
                              UINT64_C(0x0000003ffffffffc), UINT64_MAX - 1};
  const bool fault = id % 3 == 1;
  result.ppc = fault ? UINT64_C(0x0000004000000000) + id * 2 : pcs[id % 4];
  if (fault && id % 4 >= 2) result.ppc = UINT64_MAX - 1;
  result.pinstruction = (id * 0x9e3779b9u & ~127u) | 0x13;
  // Vary the canonical upper half independently of a compressed raw parcel.
  result.praw_uinstruction = id & 1 ? ((id * 17u & 0xfffcu) | ((id >> 1) % 3))
                                     : result.pinstruction;
  result.psequential_upc = result.ppc + (id & 1 ? 2 : 4);
  result.pcompressed_uillegal = id & 1;
  constexpr unsigned causes[] = {0, 1, 12, 20};
  result.pfault.pvalid = fault;
  result.pfault.pcause = causes[(id / 3) % (has_guest<Fault> ? 4 : 3)];
  result.pfault.pcontinuation = id & 1;
  set_fetch_guest(result.pfault, true, UINT64_C(0x123456780) + id, id % 3);
  result.pprediction.pvalid = !fault && id % 4 != 0;
  result.pprediction.ppc = result.pprediction.pvalid ? result.ppc : 0xdead;
  result.pprediction.ptarget = sign_extend((UINT64_C(0x1234fedcba987654) ^ id) ^
                                          (std::uint64_t(id & 1) << 38), xlen == 64 ? 39 : 32);
  result.pprediction.pcompressed = id & 1;
  result.pprediction.pras_uaction = id % 4;
  result.pspeculated_uras_uaction = (id + 1) % 4;
  result.pdirection.pvalid = id & 1;
  result.pdirection.pindex = (((id * 37 + 0x155) & 1023) << 2) | ((result.ppc >> 1) & 3);
  result.pdirection.phistory = (id * 13 + 0x2aa) & 1023;
  result.pdirection.ptaken = id & 1;
  result.pdirection.pbase_uindex = (result.ppc >> 1) & 4095;
  result.pdirection.pbase_utaken = (id >> 1) & 1;
  result.pdirection.pgshare_utaken = (id >> 2) & 1;
  if (!result.pdirection.pvalid) {
    result.pdirection.pindex ^= 3;
    result.pdirection.pbase_uindex ^= 0x5a5;
  }
  return result;
}

void check_entry(const Instruction &actual, const Instruction &want) {
  CHECK(same_instruction(actual, want));
  CHECK(actual.pprediction.ptarget == (want.pprediction.pvalid ? want.pprediction.ptarget : 0));
  CHECK(!want.pdirection.pvalid || actual.pdirection.pbase_uindex == want.pdirection.pbase_uindex);
  CHECK(actual.pdirection.pbase_utaken == want.pdirection.pbase_utaken);
  CHECK(actual.pdirection.pgshare_utaken == want.pdirection.pgshare_utaken);
}

void issue_prefix(unsigned count) {
  for (unsigned lane = 0; lane < group_width; ++lane) admitted[lane] = lane < count;
}

void cycle(unsigned remove, unsigned append, bool clear = false, unsigned offer_offset = 0) {
  issue_prefix(remove);
  clear_in.pvalid = clear;
  ingress_in.pvalid = append != 0;
  ingress_in.pbits.pcount = append ? append : 1;
  for (unsigned lane = 0; lane < group_width; ++lane)
    ingress_in.pbits.pentries[lane] = token(sequence + offer_offset + lane);
  eval();
  CHECK(available == 8 - expected.size());
  CHECK(head.pcount == std::min<std::size_t>(group_width, expected.size()));
  CHECK(bool(ingress_out.pready) == (!clear && expected.size() - remove <= 8 - group_width));
  const auto candidates = std::array{candidates_0_out, candidates_1_out
#if GROUP_WIDTH == 3
      , candidates_2_out
#endif
  };
  for (unsigned lane = 0; lane < group_width; ++lane) {
    const auto &candidate = candidates[lane];
    CHECK(bool(candidate.pvalid) == (!clear && lane < expected.size()));
    if (lane < expected.size()) {
      check_entry(head.pentries[lane], expected[lane]);
      check_entry(candidate.pbits, expected[lane]);
    }
  }
  if (clear) {
    expected.clear();
  } else {
    for (unsigned lane = 0; lane < remove; ++lane)
      expected.pop_front();
    if (append && ingress_out.pready) {
      for (unsigned lane = 0; lane < append; ++lane)
        expected.push_back(ingress_in.pbits.pentries[lane]);
      sequence += append;
    }
  }
  tick_model();
}

int main() {
  return run_test([] {
    reset = 1;
    ingress_in = {};
    clear_in = {};
    issue_prefix(0);
    eval();
    tick_model();
    reset = 0;
    // Fill all eight entries, hold the heads, then append while consuming a prefix.
    while (expected.size() <= 8 - group_width) {
      const unsigned append = expected.size() == 0 ? 8 % group_width : group_width;
      cycle(0, append ? append : group_width);
    }
    CHECK(expected.size() == 8);
    for (unsigned i = 0; i < 12; ++i) cycle(0, group_width);
    // At capacity, a short offer still needs a whole group's worth of room.
    // Probe every prefix on the same registered occupancy, without a clock.
    ingress_in.pbits.pcount = 1;
    for (unsigned issued = 0; issued <= group_width; ++issued) {
      issue_prefix(issued);
      eval();
      CHECK(bool(ingress_out.pready) == (issued == group_width));
    }
    // Replace a full group twice without a bubble, then use the same edge
    // for a partial append. The scoreboard checks survivors before new lanes.
    cycle(group_width, group_width);
    cycle(group_width, group_width);
    cycle(group_width, 1);
    CHECK(expected.size() == 8 - group_width + 1);
    cycle(1, group_width);
    CHECK(expected.size() == 8);
    for (unsigned remove = 1; remove <= group_width; ++remove) cycle(remove, group_width);
    while (!expected.empty()) cycle(std::min<std::size_t>(group_width, expected.size()), 0);

    // Seven live rows leave a writable tail, but not enough room to accept a
    // packet. Change both the length and payload of the stalled offer.
    cycle(0, 7 % group_width);
    while (expected.size() < 7) cycle(0, group_width);
    for (unsigned i = 0; i < 6; ++i) {
      cycle(0, 1 + i % group_width, false, 1000 + 17 * i);
      CHECK(expected.size() == 7);
    }
    cycle(group_width - 1, group_width, false, 2000);
    CHECK(expected.size() == 8);
    while (!expected.empty()) cycle(1, 0);

    // A pop and push could both proceed here without clear. Flush wins, and
    // neither the old suffix nor the coincident offer may reach the next group.
    cycle(0, group_width);
    cycle(0, group_width);
    cycle(group_width, group_width, true, 3000);
    cycle(0, 0, false, 4000);
    cycle(0, group_width, false, 5000);
    while (!expected.empty()) cycle(1, 0);

    // Exercise every legal survivor distance and append length at every
    // occupancy. Draining exposes ordering mistakes even at the last row.
    for (unsigned occupancy = 0; occupancy <= 8; ++occupancy)
      for (unsigned remove = 0; remove <= std::min(group_width, occupancy); ++remove)
        for (unsigned append = 0; append <= group_width; ++append) {
          if (const auto prefix = occupancy % group_width) cycle(0, prefix);
          while (expected.size() < occupancy) cycle(0, group_width);
          cycle(remove, append);
          while (!expected.empty()) cycle(std::min<std::size_t>(group_width, expected.size()), 0);
        }

    unsigned random = 0x43a09b1;
    for (unsigned i = 0; i < 1500; ++i) {
      random = random * 1664525 + 1013904223;
      const unsigned remove = std::min<std::size_t>((random >> 16) % (group_width + 1), expected.size());
      cycle(remove, (random >> 24) % (group_width + 1), i % 97 == 96);
    }
    while (!expected.empty()) cycle(1, 0);
    cycle(0, 0);
    // A younger grant without its older neighbor is not an issue prefix.
    cycle(0, group_width);
    ingress_in.pvalid = 0;
    admitted[1] = 1;
    expect_failure("superscalar_issue_contiguous_1", [] { eval(); tick_model(); });
    issue_prefix(0);
    reset = 1;
    tick_model();
    reset = 0;
    expected.clear();

    // A producer cannot supply an independent high parcel for either length.
    for (unsigned id : {2u, 3u}) {
      auto invalid = token(id);
      invalid.praw_uinstruction ^= 0x80000000u;
      ingress_in.pbits.pentries[0] = invalid;
      ingress_in.pbits.pcount = ingress_in.pvalid = 1;
      expect_failure("superscalar_window_raw_encoding", [] { eval(); tick_model(); });
      ingress_in = {};
      reset = 1;
      tick_model();
      reset = 0;
    }

    // Reject inconsistent valid indices; arbitrary invalid index bits remain irrelevant.
    for (unsigned mutation = 0; mutation < 2; ++mutation) {
      auto invalid = token(3);
      if (mutation == 0) invalid.pdirection.pindex ^= 1;
      else invalid.pdirection.pbase_uindex ^= 0x100;
      ingress_in.pbits.pentries[0] = invalid;
      ingress_in.pbits.pcount = 1;
      ingress_in.pvalid = 1;
      expect_failure("superscalar_window_direction_indices", [] { eval(); tick_model(); });
      ingress_in = {};
      reset = 1;
      tick_model();
      reset = 0;
    }

    auto invalid_prediction = token(1);
    invalid_prediction.pprediction.pvalid = 1;
    invalid_prediction.pprediction.ppc = invalid_prediction.ppc;
    ingress_in.pbits.pentries[0] = invalid_prediction;
    ingress_in.pbits.pcount = 1;
    ingress_in.pvalid = 1;
    expect_failure("superscalar_fault_does_not_predict", [] { eval(); tick_model(); });
    if constexpr (xlen == 64) {
      auto bad_target = token(3);
      bad_target.pprediction.ptarget ^= UINT64_C(1) << 50;
      ingress_in.pbits.pentries[0] = bad_target;
      expect_failure("superscalar_window_prediction_target", [] { eval(); tick_model(); });

      // A compact successful PC must be representable; faults use the escape bits.
      auto invalid = token(0);
      invalid.ppc = UINT64_C(0x123456789abc0000);
      invalid.psequential_upc = invalid.ppc + 4;
      ingress_in.pbits.pentries[0] = invalid;
      ingress_in.pbits.pcount = 1;
      ingress_in.pvalid = 1;
      expect_failure("superscalar_window_success_pc_fits", [] { eval(); tick_model(); });
    }
  });
}
