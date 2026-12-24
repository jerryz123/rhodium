// SPDX-License-Identifier: Apache-2.0
#include "driver.hpp"
#include <algorithm>

using Block = std::remove_cvref_t<decltype(blocks_in.pbits)>;
using Instruction = std::remove_cvref_t<decltype(instructions_out.pbits.pentries[0])>;
struct Expected { std::uint64_t pc; unsigned bytes; std::uint32_t raw; };
unsigned triples = 0;

void clear_assembly() {
  blocks_in = {};
  instructions_in.pready = false;
  clear_in.pvalid = true;
  eval();
  CHECK(!instructions_out.pvalid && !speculate_out.pvalid && !repair_out.pvalid);
  tick_model();
  clear_in.pvalid = false;
  eval();
  CHECK(available == 3);
}

unsigned seed(std::uint64_t pc) { return ((pc >> 3) ^ 0x155) & 1023; }

Block block(std::uint64_t pc, std::uint64_t data) {
  Block result{};
  result.ppc = pc;
  result.pdata = data;
  unsigned history = ((seed(pc) << 1) | 1) & 1023;
  for (unsigned i = 0; i < 4; ++i) {
    auto &direction = result.pdirections[i];
    direction.pvalid = i == 1 || i == 2;
    direction.ptaken = i != 1;
    direction.pindex = (0x180 | i);
    direction.pbase_uindex = ((pc & ~UINT64_C(7)) / 2 + i) & 4095;
    direction.phistory = history;
    if (direction.pvalid) history = ((history << 1) | direction.ptaken) & 1023;
    direction.pbase_utaken = i & 1;
    direction.pgshare_utaken = !(i & 1);
  }
  result.pprefix_udirection = result.pdirections[3];
  result.pprefix_udirection.pvalid = true;
  result.pprefix_udirection.pindex = 0x2af;
  result.pprefix_udirection.pbase_uindex = ((pc & ~UINT64_C(7)) / 2 - 1) & 4095;
  result.pprefix_udirection.phistory = seed(pc);
  return result;
}

void enqueue(const Block &value) {
  blocks_in.pvalid = true;
  blocks_in.pbits = value;
  eval();
  CHECK(blocks_out.pready);
  tick_model();
  blocks_in = {};
  eval();
}

void check_token(const Instruction &actual, const Expected &expected) {
  CHECK(actual.ppc == expected.pc);
  CHECK(actual.praw_uinstruction == expected.raw);
  CHECK(actual.pinstruction == 0x13); // C.NOP and ADDI x0,x0,0.
  CHECK(actual.psequential_upc == expected.pc + expected.bytes);
  CHECK(!actual.pcompressed_uillegal && !actual.pfault.pvalid);
  CHECK(!actual.pprediction.pvalid);
  CHECK(actual.pdirection.pindex % 4 == (expected.pc / 2) % 4);
  CHECK(actual.pdirection.pbase_uindex == (expected.pc / 2) % 4096);
  const bool straddles = expected.pc % 8 == 6 && expected.bytes == 4;
  const auto parcel = (expected.pc / 2) % 4;
  const auto initial = seed(expected.pc);
  const unsigned checkpoints[] = {(initial << 1) | 1, (initial << 1) | 1,
                                  (initial << 2) | 2, (initial << 3) | 5};
  CHECK(bool(actual.pdirection.pvalid) == (straddles || parcel == 1 || parcel == 2));
  CHECK(actual.pdirection.phistory == (straddles ? seed(expected.pc + 2) : checkpoints[parcel] & 1023));
}

void parcel_streams() {
  for (auto base : {UINT64_C(0x1000), UINT64_C(0xffffffc000001ff8), UINT64_MAX - 15}) {
    for (unsigned start = 0; start < 4; ++start) {
      for (unsigned lengths = 0; lengths < 8; ++lengths) {
        clear_assembly();
        std::array<std::uint16_t, 12> parcels;
        parcels.fill(1);
        std::deque<Expected> expected;
        unsigned position = start;
        for (unsigned lane = 0; lane < 3; ++lane) {
          const unsigned size = lengths & (1 << lane) ? 2 : 1;
          parcels[position] = size == 2 ? 0x13 : 1;
          if (size == 2) parcels[position + 1] = 0;
          expected.push_back({base + 2 * position, size * 2, parcels[position]});
          position += size;
        }
        while (position < parcels.size()) {
          expected.push_back({base + 2 * position, 2, 1});
          ++position;
        }
        for (unsigned b = 0; b < 3; ++b) {
          std::uint64_t data = 0;
          for (unsigned p = 0; p < 4; ++p) data |= std::uint64_t(parcels[b * 4 + p]) << (16 * p);
          enqueue(block(base + (b ? b * 8 : start * 2), data));
        }
        CHECK(!blocks_out.pready && available == 0);
        while (!expected.empty()) {
          eval();
          CHECK(instructions_out.pvalid);
          unsigned count = 0, bytes = expected.front().pc % 8;
          while (count < 3 && count < expected.size() && bytes + expected[count].bytes <= 16) {
            bytes += expected[count].bytes;
            ++count;
          }
          CHECK(instructions_out.pbits.pcount == count);
          triples += count == 3;
          for (unsigned held = 0; held < 3; ++held) {
            CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
            for (unsigned lane = 0; lane < count; ++lane) check_token(instructions_out.pbits.pentries[lane], expected[lane]);
            tick_model();
          }
          instructions_in.pready = true;
          tick_model();
          instructions_in.pready = false;
          for (unsigned lane = 0; lane < count; ++lane) expected.pop_front();
        }
        eval();
        CHECK(!instructions_out.pvalid && available == 3);
      }
    }
  }
  CHECK(triples > 100);
}

void compaction_handoff() {
  constexpr std::uint64_t base = 0x9000;
  constexpr std::uint64_t nops = 0x0001000100010001;
  for (bool release_two : {false, true}) {
    for (bool discard : {false, true}) {
      clear_assembly();
      enqueue(block(base + 6, UINT64_C(0x0013) << 48));
      CHECK(!instructions_out.pvalid); // Missing the high parcel of ADDI.
      enqueue(block(base + 8, release_two ? UINT64_C(0x0000001300010000)
                                          : UINT64_C(0x0001000100010000)));
      for (unsigned stall = 0; stall < 3; ++stall) {
        blocks_in.pbits = block(base + 32 + 8 * stall, ~nops);
        eval();
        CHECK(available == 1 && instructions_out.pvalid && instructions_out.pbits.pcount == 3);
        const auto &lanes = instructions_out.pbits.pentries;
        check_token(lanes[0], {base + 6, 4, 0x13});
        check_token(lanes[1], {base + 10, 2, 1});
        check_token(lanes[2], {base + 12, release_two ? 4u : 2u, release_two ? 0x13u : 1u});
        tick_model();
      }

      // Accept the packet and a new block together, unless WB discards both.
      instructions_in.pready = true;
      blocks_in.pvalid = true;
      blocks_in.pbits = block(base + 16, nops);
      clear_in.pvalid = discard;
      eval();
      CHECK(blocks_out.pready && bool(instructions_out.pvalid) == !discard);
      CHECK(available == (discard ? 1 : release_two ? 3 : 2));
      CHECK(!repair_out.pvalid && !speculate_out.pvalid && !discover_out.pvalid);
      tick_model();
      blocks_in = {};
      clear_in.pvalid = false;
      instructions_in.pready = false;
      eval();
      if (discard) {
        CHECK(!instructions_out.pvalid && available == 3);
        enqueue(block(base + 64, nops));
        CHECK(instructions_out.pvalid);
        check_token(instructions_out.pbits.pentries[0], {base + 64, 2, 1});
        continue;
      }

      CHECK(available == (release_two ? 2 : 1));
      unsigned offset = release_two ? 16 : 14;
      while (offset < 24) {
        const unsigned count = std::min(3u, (24 - offset) / 2);
        for (unsigned stall = 0; stall < 2; ++stall) {
          blocks_in.pbits = block(base + 80 + 8 * stall, 0);
          eval();
          CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == count);
          for (unsigned lane = 0; lane < count; ++lane)
            check_token(instructions_out.pbits.pentries[lane], {base + offset + 2 * lane, 2, 1});
          tick_model();
        }
        instructions_in.pready = true;
        tick_model();
        instructions_in.pready = false;
        offset += 2 * count;
      }
      eval();
      CHECK(!instructions_out.pvalid && available == 3);
    }
  }
}

void third_lane_control() {
  // A cold or stale prediction on the third instruction repairs only after acceptance.
  for (unsigned prediction = 0; prediction < 3; ++prediction) {
    clear_assembly();
    const std::uint64_t base = 0x2000 + prediction * 0x100;
    const std::uint32_t raw = prediction == 2 ? 0x13 : 0x040000ef; // JAL x1,+64.
    auto value = block(base, (std::uint64_t(raw) << 32) | 0x00010001);
    if (prediction) value.pprediction = {true, base + 4, base + 0x80, false, 0};
    enqueue(value);
    CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 3);
    const auto &third = instructions_out.pbits.pentries[2];
    CHECK(third.ppc == base + 4 && third.praw_uinstruction == raw);
    for (unsigned hold = 0; hold < 4; ++hold) {
      CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
      tick_model();
    }
    instructions_in.pready = true;
    eval();
    CHECK(repair_out.pvalid && repair_out.pbits.pinvalidate == bool(prediction));
    CHECK(repair_out.pbits.ptarget == base + (prediction == 2 ? 8 : 68));
    CHECK(discover_out.pvalid == (prediction == 0));
    if (!prediction) {
      const auto &jump = discover_out.pbits;
      CHECK(jump.pvalid && jump.ppc == base + 4 && jump.ptarget == base + 68);
      CHECK(!jump.pcompressed && jump.pras_uaction == 1);
    }
    CHECK(speculate_out.pvalid == (prediction != 2));
    if (prediction != 2) CHECK(speculate_out.pbits.preturn_uaddress == base + 8);
    tick_model();
    CHECK(!instructions_out.pvalid); // Repair discards only the following suffix.
    tick_model();
    CHECK(available == 3);
  }

  // A third-position branch cuts the suffix without changing its valid prediction.
  clear_assembly();
  auto value = block(0x3000, (UINT64_C(0x0400006f) << 32) | 0x00010001);
  value.pprediction = {true, 0x3004, 0x3044, false, 0};
  enqueue(value);
  enqueue(block(0x3008, 0x0001000100010001));
  instructions_in.pready = true;
  eval();
  CHECK(instructions_out.pbits.pcount == 3 && !repair_out.pvalid);
  CHECK(instructions_out.pbits.pentries[2].pprediction.ptarget == 0x3044);
  tick_model();

  // Two unknown indirect calls cannot both update the single RAS port.
  clear_assembly();
  enqueue(block(0x4000, (UINT64_C(0x00e7) << 48) | (UINT64_C(1) << 32) | 0x000100e7));
  enqueue(block(0x4008, 0x0001000100010001));
  CHECK(instructions_out.pbits.pcount == 2); // JALR x1,x2,0; C.NOP; straddling JALR.
  instructions_in.pready = true;
  eval();
  CHECK(speculate_out.pvalid && speculate_out.pbits.preturn_uaddress == 0x4004);
  tick_model();
  instructions_in.pready = false;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pentries[0].ppc == 0x4006);
}

void discovery_ownership() {
  constexpr std::uint64_t base = 0x12ff8;
  constexpr std::uint64_t target = 0xffffffc000004080;
  for (bool returning : {false, true}) {
    for (bool discard : {false, true}) {
      clear_assembly();
      ras_head_valid = true;
      ras_head = 0x1800;
      // C.NOP, then competing C.J +0 and C.JR x1 candidates in either order.
      enqueue(block(base, returning ? 0x0001a00180820001 : 0x00018082a0010001));
      for (int hold = 0; hold < 3; ++hold) {
        CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 2);
        CHECK(!discover_out.pvalid && !repair_out.pvalid && !speculate_out.pvalid);
        tick_model();
      }
      instructions_in.pready = true;
      ports::pause = true;
      eval();
      CHECK(!instructions_out.pvalid && !discover_out.pvalid && !repair_out.pvalid && !speculate_out.pvalid);
      tick_model();
      ports::pause = false;
      ras_head = target;
      clear_in.pvalid = discard;
      eval();
      CHECK(bool(instructions_out.pvalid) == !discard && bool(discover_out.pvalid) == !discard);
      CHECK(bool(repair_out.pvalid) == !discard && bool(speculate_out.pvalid) == (returning && !discard));
      if (!discard) {
        const auto &prediction = discover_out.pbits;
        CHECK(prediction.pvalid && prediction.pcompressed && prediction.ppc == base + 2);
        CHECK(prediction.ptarget == (returning ? target : base + 2));
        CHECK(prediction.pras_uaction == (returning ? 2 : 0));
        CHECK(!repair_out.pbits.pinvalidate && repair_out.pbits.ptarget == prediction.ptarget);
      }
      tick_model();
      clear_in.pvalid = false;
      eval();
      CHECK(!discover_out.pvalid && !repair_out.pvalid && !speculate_out.pvalid);
    }
  }
  ras_head_valid = false;

  // With an empty RAS, C.JR x1 must not hide a straddling JAL x0,+64.
  clear_assembly();
  enqueue(block(base + 2, 0x006f000180820001));
  CHECK(instructions_out.pbits.pcount == 2 && !discover_out.pvalid);
  blocks_in.pvalid = true;
  blocks_in.pbits = block(base + 8, 0x0001000100010400);
  instructions_in.pready = true;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 3);
  CHECK(discover_out.pvalid && discover_out.pbits.pvalid && !discover_out.pbits.pcompressed);
  CHECK(discover_out.pbits.ppc == base + 6 && discover_out.pbits.ptarget == base + 70);
  CHECK(discover_out.pbits.pras_uaction == 0 && speculate_out.pvalid && speculate_out.pbits.paction == 2);
  tick_model();

  // JALR x1,x2,0 uses the RAS port. JAL x1,+64 is next packet's discovery.
  clear_assembly();
  enqueue(block(base, 0x040000ef000100e7));
  instructions_in.pready = true;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 1);
  CHECK(speculate_out.pvalid && !discover_out.pvalid && !repair_out.pvalid);
  tick_model();
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 1);
  CHECK(speculate_out.pvalid && discover_out.pvalid && repair_out.pvalid);
  CHECK(discover_out.pbits.ppc == base + 4 && discover_out.pbits.ptarget == base + 68);
  tick_model();

  // A known taken branch ends delivery before the cold JAL in its suffix.
  clear_assembly();
  auto value = block(base, 0x040000ef00000463); // BEQ x0,x0,+8; JAL x1,+64.
  value.pprediction = {true, base, base + 8, false, 0};
  instructions_in.pready = true;
  blocks_in.pvalid = true;
  blocks_in.pbits = value;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 1);
  CHECK(!discover_out.pvalid && !repair_out.pvalid && !speculate_out.pvalid);
  tick_model();
  clear_assembly();
}

void stalled_history_bypass() {
  clear_assembly();
  constexpr std::uint64_t pc = 0x735a0;
  blocks_in.pbits = block(pc, UINT64_C(0x0001000100010001));
  blocks_in.pvalid = true;
  eval();
  CHECK(blocks_out.pready && instructions_out.pvalid && instructions_out.pbits.pcount == 3);
  const auto bypass = instructions_out.pbits;
  tick_model();
  blocks_in.pvalid = false;
  for (unsigned stall = 0; stall < 3; ++stall) {
    blocks_in.pbits = block(pc + (stall + 1) * 8, 0);
    eval();
    CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == bypass.pcount);
    for (unsigned lane = 0; lane < 3; ++lane) {
      const auto &entry = instructions_out.pbits.pentries[lane];
      check_token(entry, {pc + lane * 2, 2, 1});
      CHECK(entry.pdirection.phistory == bypass.pentries[lane].pdirection.phistory);
    }
    tick_model();
  }
}

void continuation_faults() {
  for (unsigned cause : {0u, 1u, 12u, 20u}) {
    clear_assembly();
    auto prefix = block(0x5ff8, (UINT64_C(0x0013) << 48) | (UINT64_C(1) << 32) | 0x13);
    // A stale hint on the C.NOP must not repair a packet ending in a fault.
    prefix.pprediction = {true, 0x5ffc, 0x8000, true, 0};
    enqueue(prefix);
    CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 2);
    auto continuation = block(0x6000, UINT64_C(0x040000ef040000ef));
    continuation.pfault.pvalid = 1;
    continuation.pfault.pcause = cause;
    continuation.pfault.pvalue = 0x6000;
    set_fetch_guest(continuation.pfault, true, UINT64_C(0xfedcba9876543210), 1);
    blocks_in.pvalid = true;
    blocks_in.pbits = continuation;
    // The live suffix enters retained storage while the packet is stalled.
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
      eval();
      CHECK(blocks_out.pready && instructions_out.pvalid && instructions_out.pbits.pcount == 3);
      const auto &lanes = instructions_out.pbits.pentries;
      check_token(lanes[0], {0x5ff8, 4, 0x13});
      check_token(lanes[1], {0x5ffc, 2, 1});
      const auto &faulting = lanes[2];
      CHECK(faulting.ppc == 0x5ffe && parcel_fault_address(faulting) == 0x6000);
      CHECK(faulting.pfault.pvalid && faulting.pfault.pcause == cause && same_fetch_guest(faulting.pfault, continuation.pfault));
      CHECK(faulting.praw_uinstruction == 0x13 && faulting.pinstruction == 0x13);
      CHECK(faulting.psequential_upc == 0x6002 && !faulting.pprediction.pvalid);
      CHECK(faulting.pdirection.phistory == seed(0x6000));
      CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
      tick_model();
      blocks_in = {};
      blocks_in.pbits = block(0x6008, UINT64_MAX - cycle);
    }
    instructions_in.pready = true;
    eval();
    CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
    tick_model();
    CHECK(!instructions_out.pvalid && available == 3);
  }
}

void stale_prediction_coverage() {
  // ADDI, C.NOP, then an ADDI straddling the next block. The accepted
  // tail covers both parcels of that ADDI, but not the following C.NOP.
  constexpr std::uint64_t base = 0xffffffc000001ff8;
  for (unsigned offset : {6u, 8u, 10u}) {
    for (bool recover : {false, true}) {
      clear_assembly();
      enqueue(block(base, 0x0013000100000013));
      CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 2);
      auto suffix = block(base + 8, 0x0001000100010000);
      suffix.pprediction = {true, base + offset, 0x4000, offset != 6, 0};
      blocks_in.pvalid = true;
      blocks_in.pbits = suffix;
      for (int stall = 0; stall < 3; ++stall) {
        eval();
        CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 3);
        CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
        tick_model();
        blocks_in = {};
      }
      instructions_in.pready = true;
      clear_in.pvalid = recover;
      eval();
      CHECK(bool(instructions_out.pvalid) == !recover);
      CHECK(bool(repair_out.pvalid) == (!recover && offset < 10));
      if (repair_out.pvalid) {
        CHECK(repair_out.pbits.pinvalidate && repair_out.pbits.pentry == base + offset);
        CHECK(repair_out.pbits.ptarget == base + 10);
      }
      tick_model();
      clear_in.pvalid = false;
      eval();
      // A prediction exactly at the boundary belongs to the next packet.
      CHECK(bool(repair_out.pvalid) == (!recover && offset == 10));
      if (repair_out.pvalid) {
        CHECK(repair_out.pbits.pinvalidate && repair_out.pbits.pentry == base + 10);
        CHECK(repair_out.pbits.ptarget == base + 16);
      }
      tick_model();
      CHECK(!repair_out.pvalid);
    }
  }

  // The third lane cannot cover its own hint until the suffix arrives.
  clear_assembly();
  auto prefix = block(base, 0x0013000100000013);
  prefix.pprediction = {true, base + 6, 0x4000, false, 0};
  enqueue(prefix);
  instructions_in.pready = true;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 2 && !repair_out.pvalid);
  tick_model();
  CHECK(!instructions_out.pvalid && !repair_out.pvalid);
  blocks_in.pvalid = true;
  blocks_in.pbits = block(base + 8, 0x0001000100010000);
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pentries[0].ppc == base + 6);
  CHECK(repair_out.pvalid && repair_out.pbits.pinvalidate && repair_out.pbits.pentry == base + 6);
  CHECK(repair_out.pbits.ptarget == base + 14);
  tick_model();

  // Preserve the unsigned [first_pc, tail_pc) test at XLEN wrap. A stale
  // hint inside the first instruction is not covered by the wrapped prefix.
  clear_assembly();
  auto last = block(UINT64_MAX - 7, 0x0013000100000013);
  last.pprediction = {true, UINT64_MAX - 5, 0x4000, true, 0};
  enqueue(last);
  enqueue(block(0, 0x0001000100010000));
  instructions_in.pready = true;
  eval();
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 3);
  CHECK(instructions_out.pbits.pentries[2].psequential_upc == 2);
  CHECK(!repair_out.pvalid && !discover_out.pvalid);
  tick_model();
}

void ordered_branch_and_fault() {
  constexpr std::uint64_t base = 0x8000;
  auto fault = block(base + 8, UINT64_C(0x040000ef040000ef)); // stale calls in the failed block
  fault.pfault.pvalid = true;
  fault.pfault.pcause = 12;
  fault.pfault.pvalue = base + 8;
  for (bool call : {false, true}) {
    clear_assembly();
    enqueue(block(base + 4, std::uint64_t(call ? 0x040000ef : 0x13) << 32));
    blocks_in.pvalid = true;
    blocks_in.pbits = fault;
    // The fault arrives on bypass, then stays resident across backpressure.
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
      eval();
      CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == (call ? 1 : 2));
      const auto &older = instructions_out.pbits.pentries[0];
      CHECK(older.ppc == base + 4 && !older.pfault.pvalid && bool(older.pprediction.pvalid) == call);
      if (!call) {
        const auto &younger = instructions_out.pbits.pentries[1];
        CHECK(younger.pfault.pvalid && younger.pfault.pcause == 12 && parcel_fault_address(younger) == base + 8);
        CHECK(younger.praw_uinstruction == 0);
        CHECK(younger.psequential_upc == base + 10 && !younger.pprediction.pvalid);
      }
      CHECK(!repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
      tick_model();
      blocks_in = {};
    }
    instructions_in.pready = true;
    eval();
    CHECK(bool(repair_out.pvalid) == call && bool(discover_out.pvalid) == call && bool(speculate_out.pvalid) == call);
    if (call) CHECK(repair_out.pbits.ptarget == base + 68 && speculate_out.pbits.preturn_uaddress == base + 8);
    tick_model();
    eval();
    CHECK(!instructions_out.pvalid && !repair_out.pvalid && !discover_out.pvalid && !speculate_out.pvalid);
    tick_model();
    CHECK(available == 3);
  }

  // At byte six a failed first parcel must not wait for a second block,
  // even when the untrusted low bits suggest an uncompressed instruction.
  clear_assembly();
  auto last = block(base + 6, UINT64_C(0x00ef000000000000));
  last.pfault = fault.pfault;
  last.pfault.pvalue = base + 6;
  enqueue(last);
  const auto &entry = instructions_out.pbits.pentries[0];
  CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 1 && entry.pfault.pvalid);
  CHECK(entry.praw_uinstruction == 0);
  CHECK(parcel_fault_address(entry) == base + 6 && entry.psequential_upc == base + 8 && !entry.pprediction.pvalid);
}

int main() {
  return run_test([] {
    reset = true;
    tick_model();
    reset = false;
    parcel_streams();
    compaction_handoff();
    stalled_history_bypass();
    third_lane_control();
    discovery_ownership();
    continuation_faults();
    stale_prediction_coverage();
    ordered_branch_and_fault();
    // Clear must suppress both resident and live-bypass offers.
    clear_assembly();
    blocks_in.pvalid = true;
    blocks_in.pbits = block(0x7000, 0x0001000100010001);
    eval();
    CHECK(instructions_out.pvalid && instructions_out.pbits.pcount == 3);
    clear_in.pvalid = true;
    eval();
    CHECK(!instructions_out.pvalid);
    tick_model();
    clear_in.pvalid = false;
    blocks_in = {};
    eval();
    CHECK(!instructions_out.pvalid && available == 3);
  });
}
