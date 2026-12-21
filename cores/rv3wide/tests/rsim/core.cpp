// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include "../../../superscalar/tests/rsim/fetch-fault-group.hpp"
#include "../../../superscalar/tests/rsim/mem-branch-recovery.hpp"
#include <deque>

struct Expected { std::uint64_t pc; unsigned rd; std::uint64_t value; std::uint32_t raw; };
std::deque<Expected> expected;
std::array<std::uint64_t, 32> registers{};
unsigned triples = 0, issues3 = 0, redirects = 0;
bool inject = false;
std::uint64_t inject_pc = 0;
unsigned inject_disposition = 2;
std::uint64_t last_redirect = 0;
auto &resolution(unsigned lane) {
  if (lane == 0) return resolution_0_in;
  if (lane == 1) return resolution_1_in;
  return resolution_2_in;
}
const auto &mem(unsigned lane) {
  if (lane == 0) return memory_stage_0_out;
  if (lane == 1) return memory_stage_1_out;
  return memory_stage_2_out;
}
const auto &retired(unsigned lane) {
  if (lane == 0) return retired_0_out;
  if (lane == 1) return retired_1_out;
  return retired_2_out;
}
std::uint32_t addi(unsigned rd, unsigned rs, int value) {
  return (std::uint32_t(value & 4095) << 20) | (rs << 15) | (rd << 7) | 0x13;
}
std::uint32_t add(unsigned rd, unsigned a, unsigned b) {
  return (b << 20) | (a << 15) | (rd << 7) | 0x33;
}
void step() {
  for (unsigned lane = 0; lane < 3; ++lane) resolution(lane) = {};
  eval();
  for (unsigned lane = 0; lane < 3; ++lane) {
    if (inject && mem(lane).pvalid && mem(lane).pbits.ppc == inject_pc) {
      resolution(lane).pvalid = 1;
      resolution(lane).pbits.pdisposition = inject_disposition;
      resolution(lane).pbits.pcause = 13;
      resolution(lane).pbits.pvalue = 0xdead000;
    }
  }
  eval();
  if (!reset) {
    CHECK(!memory_out.prequest.pvalid);
    CHECK(!pipeline_out.pcommit);
    CHECK(!completed_out.pvalid);
    unsigned count = 0;
    for (unsigned lane = 0; lane < 3; ++lane) {
      if (!retired(lane).pvalid) continue;
      CHECK(!expected.empty());
      const auto want = expected.front(); expected.pop_front();
      const auto &got = retired(lane).pbits;
      CHECK(got.pfetched.ppc == want.pc);
      CHECK(got.pfetched.praw_uinstruction == want.raw);
      CHECK(!got.pdeferred);
      CHECK(got.prd == want.rd);
      CHECK(bool(got.pwrite) == bool(want.rd));
      if (want.rd) CHECK(got.pdata == want.value);
      ++count;
    }
    CHECK(retired_count == count);
    triples += count == 3;
    issues3 += issued == 3;
    if (redirect_out.pvalid) {
      CHECK(inject);
      CHECK(redirect_out.pbits.ppc == inject_pc);
      CHECK(redirect_out.pbits.presolution.pdisposition == inject_disposition);
      last_redirect = redirect_out.pbits.ppc;
      ++redirects;
    }
  }
  tick_model();
}
void expect(std::uint64_t pc, std::uint32_t insn) {
  const unsigned rd = (insn >> 7) & 31, a = (insn >> 15) & 31, b = (insn >> 20) & 31;
  const auto value = (insn & 127) == 0x13
      ? registers[a] + std::int64_t(std::int32_t(insn) >> 20)
      : registers[a] + registers[b];
  expected.push_back({pc, rd, value, insn});
  if (rd) registers[rd] = value;
}
void send(std::uint64_t pc, std::initializer_list<std::uint32_t> insns,
          unsigned successful = 3, unsigned bytes = 4) {
  instructions_in = {};
  instructions_in.pvalid = 1;
  instructions_in.pbits.pcount = insns.size();
  unsigned index = 0;
  for (auto insn : insns) {
    auto &entry = instructions_in.pbits.pentries[index];
    entry.ppc = pc + bytes * index;
    entry.pinstruction = insn;
    entry.praw_uinstruction = insn;
    entry.psequential_upc = entry.ppc + bytes;
    if (index < successful) expect(entry.ppc, insn);
    ++index;
  }
  for (unsigned wait = 0;; ++wait) {
    CHECK(wait < 200);
    eval();
    const bool accepted = instructions_out.pready;
    step();
    if (accepted) break;
  }
  instructions_in.pvalid = 0;
}
void drain() {
  for (unsigned wait = 0; !expected.empty(); ++wait) { CHECK(wait < 300); step(); }
  for (unsigned i = 0; i < 8; ++i) step();
}
void reset_core() {
  reset = 1;
  inject = false;
  instructions_in = {};
  memory_in = {};
  memory_in.pdrained = 1;
  pipeline_in = {};
  split_in = {};
  vector_precheck_in = {};
  vector_fast_in = {};
  interrupts = {};
  expected.clear(); registers.fill(0);
  step(); step(); reset = 0;
  for (unsigned rd = 1; rd < 32; ++rd) send(0x10000 + 4 * rd, {addi(rd, 0, 0)});
  drain();
}
int main() {
  return run_test([] {
    check_mem_branch_recovery(memory_stage_2_out, resolution_2_in);
    check_fetch_fault_group({&memory_stage_0_out, &memory_stage_1_out, &memory_stage_2_out});
    reset_core();
    triples = issues3 = 0;
    // Standalone backend groups sustain three expanded instructions per cycle.
    // The integrated fetch fixture separately checks the byte-oriented frontend.
    for (unsigned n = 0; n < 32; ++n)
      send(0x1000 + 12*n, {addi(1, 0, n), addi(2, 0, -int(n)), addi(3, 0, n+1)});
    drain(); CHECK(triples >= 28); CHECK(issues3 >= 28);
    send(0x2000, {addi(3, 1, 9), addi(4, 2, 8)}); drain();
    // A younger same-destination write wins without merging retirement records.
    send(0x2040, {addi(1, 0, 21), addi(2, 0, 22), addi(2, 0, 23)}); drain();
    send(0x2080, {add(3, 1, 2)}); drain();
    // Both read paths are borrowed; each lane retains its own write port.
    send(0x20c0, {addi(0, 0, 0), addi(5, 0, 9), add(6, 1, 2)}); drain();
    send(0x2100, {add(7, 5, 6)}); drain();
    // All three alias: each retires its own value, only the youngest updates storage.
    send(0x2140, {addi(8, 0, 11), addi(8, 0, 12), addi(8, 0, 13)}); drain();
    send(0x2180, {addi(9, 8, 1)}); drain();
    // Three distinct writers retire together and persist through all three ports.
    const auto before = issues3;
    send(0x2200, {addi(10, 0, 1), addi(11, 0, 2), addi(12, 0, 3)}); drain();
    CHECK(issues3 == before + 1);
    send(0x2220, {addi(13, 10, 4), addi(14, 11, 5), addi(15, 12, 6)}); drain();
    // The late ADD reads both registered results and is the youngest writer of x10.
    const auto before_late = issues3;
    send(0x2240, {addi(10, 0, 5), addi(11, 0, 6), add(10, 10, 11)}); drain();
    CHECK(issues3 == before_late + 1);
    send(0x2280, {addi(12, 10, 0)}); drain();
    // A fixed WAW chooses the nearest result; the next group cannot see the placeholder.
    send(0x2290, {add(1, 10, 11), add(1, 12, 12), addi(3, 1, -3)});
    send(0x229c, {addi(4, 3, 7)}); drain();
    CHECK(issues3 == before_late + 2);
    // Move forwarding preserves per-instruction values, RF writes, and three-wide issue.
    send(0x2300, {addi(10, 0, 37), addi(11, 0, 91)}); drain();
    // Read sharing adds no RF ports: two older 2R instructions leave no donors,
    // but the third still reads their values and all three retire together.
    auto prior_shared = issues3;
    send(0x2310, {add(1, 10, 11), add(2, 11, 10), add(3, 10, 11)}); drain();
    CHECK(issues3 == prior_shared + 1);
    // One shared source leaves the free donor for the other unique source.
    prior_shared = issues3;
    send(0x2320, {add(1, 10, 11), addi(2, 10, 1), add(3, 10, 12)}); drain();
    CHECK(issues3 == prior_shared + 1);
    // A same-group overwrite replaces the stale shared read in MEM.
    prior_shared = issues3;
    send(0x2330, {add(1, 10, 11), addi(10, 11, 1), add(3, 10, 12)}); drain();
    CHECK(issues3 == prior_shared + 1);
    for (auto move : {addi(1, 10, 0), add(1, 0, 10), add(1, 10, 0)}) {
      auto prior = issues3;
      send(0x2340, {move, addi(0, 0, 0), add(2, 1, 1)}); drain();
      CHECK(issues3 == prior + 1);
      prior = issues3;
      send(0x2380, {addi(0, 0, 0), move, add(2, 1, 1)}); drain();
      CHECK(issues3 == prior + 1);
      send(0x23c0, {add(3, 1, 2)}); drain();
    }
    auto prior_moves = issues3;
    send(0x2400, {addi(1, 10, 0), add(2, 0, 1), addi(1, 2, 5)}); drain();
    CHECK(issues3 == prior_moves + 1);
    send(0x2440, {add(3, 1, 2)}); drain();
    prior_moves = issues3;
    send(0x2480, {addi(1, 10, 0), addi(10, 11, 1), addi(1, 1, 2)}); drain();
    CHECK(issues3 == prior_moves + 1);
    send(0x24c0, {add(3, 1, 10)}); drain();
    send(0x2500, {addi(1, 10, 0), add(1, 10, 11), addi(0, 1, 1)}); drain();
    send(0x2540, {addi(3, 1, 0)}); drain();
    // A trap/replay in the third slot must use its own next-page PC, including sign extension.
    constexpr std::uint64_t group_pc = UINT64_C(0xffffffff80002ff8);
    // Shortened successful prefixes preserve older writes on their fixed ports.
    for (unsigned failed = 0; failed < 3; ++failed) {
      for (unsigned disposition : {1u, 2u}) {
        reset_core();
        send(0x2f00, {addi(10, 0, 41), addi(11, 0, 42)}); drain();
        inject = true; inject_pc = group_pc + 4*failed; inject_disposition = disposition;
        const auto prior = redirects;
        const auto prior_issue = issues3;
        send(group_pc, {addi(1, 10, 0), addi(2, 11, 0), addi(1, 1, 2)}, failed);
        drain(); CHECK(redirects == prior + 1); CHECK(last_redirect == inject_pc);
        CHECK(issues3 == prior_issue + 1);
        inject = false;
        send(0x4000, {addi(3, 1, 0), addi(4, 2, 0)}); drain();
        if (disposition == 2) {
          // Refetch only the rejected suffix; older retirement must not repeat.
          if (failed == 0) send(group_pc, {addi(1, 10, 0), addi(2, 11, 0), addi(1, 1, 2)});
          if (failed == 1) send(group_pc + 4, {addi(2, 11, 0), addi(1, 1, 2)});
          if (failed == 2) send(group_pc + 8, {addi(1, 1, 2)});
          drain();
          send(0x4040, {addi(3, 1, 0), addi(4, 2, 0)}); drain();
        }
      }
    }
    // Region-prefix reconstruction covers a third slot on the next 4 KiB page.
    send(0x4ff8, {addi(1, 0, 1), addi(2, 0, 2), addi(1, 0, 3)}); drain();
  });
}
