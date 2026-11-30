// Checks nested VS/G walks, stage permissions, precise faults, and
// canceled-response ownership.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
int reads{};
int checks{};
constexpr unsigned NONE = 0, PAGE = 1, GUEST = 2, PHYSICAL = 3;
constexpr unsigned FETCH = 0, LOAD = 1, STORE = 2;
constexpr std::uint64_t VR = UINT64_C(0x43), VW = UINT64_C(0xc7),
                        GX = UINT64_C(0x59), GR = UINT64_C(0x53),
                        GW = UINT64_C(0xd7);

void falling() {
  eval();
  eval();
}
std::uint64_t entry(std::uint64_t ppn, std::uint64_t flags) {
  return (ppn << 10) | flags;
}
void defaults() {
  vs_mode = 0;
  g_mode = 0;
  vs_root = 1;
  g_root = 4;
  privilege = 1;
  vs_sum = 0;
  vs_mxr = 0;
  hs_mxr = 0;
  vs_pbmte = 0;
  g_pbmte = 0;
}
void launch(std::uint64_t va, std::uint8_t kind) {
  address = va;
  access = kind;
  command_valid = 1;
  eval();
  if (!command_ready)
    fail(1, "walker not available");
  tick_model();
  falling();
  command_valid = 0;
}
void wait_read(std::uint64_t expected, std::uint8_t expected_pbmt = 0) {
  int timeout;
  timeout = 0;
  while (!memory_valid && timeout < 60) {
    tick_model();
    timeout++;
  }
  if (!memory_valid || memory_address != expected ||
      memory_pbmt != expected_pbmt)
    fail(1, "PTE request expected %h, got valid=%b address=%h", expected,
         memory_valid, memory_address);
  checks++;

  for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index) {
    tick_model();
    if (!memory_valid || memory_address != expected ||
        memory_pbmt != expected_pbmt)
      fail(1, "unstable PTE offer");
  }
  falling();
}
void reply(std::uint64_t expected, std::uint64_t value,
           std::uint8_t expected_pbmt = 0) {
  wait_read(expected, expected_pbmt);
  memory_ready = 1;
  tick_model();
  falling();
  memory_ready = 0;
  reads++;
  tick_model();
  falling();
  pte = value;
  response_valid = 1;
  tick_model();
  falling();
  response_valid = 0;
}
void translate_g(std::uint64_t gpa, std::uint64_t flags) {
  reply(UINT64_C(0x4000) + (((gpa >> 30) & UINT64_C(0x7ff)) << 3), entry(8, 1));
  reply(UINT64_C(0x8000) + (((gpa >> 21) & UINT64_C(0x1ff)) << 3), entry(9, 1));
  reply(UINT64_C(0x9000) + (((gpa >> 12) & UINT64_C(0x1ff)) << 3),
        entry(UINT64_C(256) + ((gpa >> 12) & low_mask(44)), flags));
}
void finish(std::uint8_t expected_fault, std::uint64_t va, std::uint8_t kind,
            std::uint64_t pa, std::uint64_t fault_gpa = 0,
            bool implicit_pte = 0) {
  int timeout;
  timeout = 0;
  while (!completed && timeout < 60) {
    tick_model();
    timeout++;
  }
  if (!completed || fault != expected_fault || result_virtual != va ||
      result_access != kind)
    fail(1,
         "completion expected fault=%d va=%h access=%d, got valid=%b fault=%d "
         "va=%h access=%d",
         expected_fault, va, kind, completed, fault, result_virtual,
         result_access);
  if (expected_fault == NONE && result_address != pa)
    fail(1, "physical address expected %h got %h", pa, result_address);
  if (expected_fault == GUEST &&
      (fault_guest != fault_gpa || implicit_read != implicit_pte || !gva))
    fail(1,
         "guest provenance expected GPA=%h implicit=%b got GPA=%h implicit=%b",
         fault_gpa, implicit_pte, fault_guest, implicit_read);
  for (unsigned repeat_index = 0; repeat_index < (3); ++repeat_index) {
    tick_model();
    if (!completed || fault != expected_fault || result_virtual != va ||
        memory_valid)
      fail(1, "unstable completion");
  }
  falling();
  completion_ready = 1;
  tick_model();
  falling();
  completion_ready = 0;
  checks++;
}
void cancel_now() {
  cancel = 1;
  tick_model();
  falling();
  cancel = 0;
  eval();
}

// The completion must be independent of an unaccepted request and of the
// now-unowned PTE bus, including on the edge that finally transfers it.
void finish_guest_under_stall(unsigned expected_fault, std::uint64_t va, unsigned kind,
                              std::uint64_t pa, std::uint64_t mapping_gpa, std::uint64_t trap_gpa,
                              bool implicit = false) {
  for (unsigned n = 0; !completed && n < 60; ++n)
    tick_model();
  const auto held_vs_leaf = vs_leaf, held_g_leaf = g_leaf;
  const auto check = [&] {
    CHECK(completed && !command_ready && !memory_valid);
    CHECK(result_virtual == va && result_access == kind && fault == expected_fault);
    CHECK(result_address == pa && result_guest == mapping_gpa);
    CHECK(gva && fault_guest == trap_gpa && implicit_read == implicit);
    CHECK(vs_leaf == held_vs_leaf && g_leaf == held_g_leaf);
  };
  for (unsigned i = 0; i < 4; ++i) {
    address = ~va - i;
    access = (kind + i + 1) % 3;
    virtualized = vs_mode = i & 1;
    g_mode = !vs_mode;
    pte = entry(0xabc00 + i, (i & 1) ? VW : GR);
    command_valid = (i == 3);
    completion_ready = (i == 3);
    eval();
    check();
    tick_model();
  }
  command_valid = completion_ready = 0;
  virtualized = 1;
  eval();
  CHECK(command_ready && !completed);
}

void check_nested_frame_reuse() {
  // VPN[2:0] = {0x12, 0x157, 0xea}; each saved level addresses a different PTE slot.
  constexpr auto va = UINT64_C(0x4aaeeaabc);
  constexpr std::uint64_t slots[] = {0x2f090, 0x183ab8, 0x2b6750};
  constexpr std::uint64_t next_tables[] = {0x183, 0x2b6};
  const auto begin_walk = [&] {
    defaults();
    vs_mode = g_mode = 1;
    vs_root = 0x2f;
    launch(va, STORE);
    address = ~va;
    vs_root = g_root = 0xdead;
  };
  const auto descend = [&](unsigned tables) {
    for (unsigned i = 0; i < tables; ++i) {
      translate_g(slots[i], GR);
      reply(0x100000 + slots[i], entry(next_tables[i], 1));
    }
  };

  // Fail the implicit G read at each VS level. Report the PTE's GPA, not the
  // original VA, the live root, or the G-stage table that rejected the read.
  for (unsigned i = 0; i < 3; ++i) {
    begin_walk();
    descend(i);
    reply(0x4000, 0);
    finish_guest_under_stall(GUEST, va, STORE, 0, slots[i], slots[i], true);
  }

  struct Leaf {
    unsigned tables;
    std::uint64_t ppn, flags, translated;
  };
  constexpr Leaf leaves[] = {
      {0, 0x80000, VW, 0xaaeeaabc}, // 1 GiB
      {1, 0x88600, VW, 0x886eaabc}, // 2 MiB
      {2, 0x88878, VW | (UINT64_C(1) << 63), 0x8887aabc}, // 64 KiB NAPOT
      {2, 0x88875, VW, 0x88875abc}, // 4 KiB
  };
  for (const auto &leaf : leaves) {
    begin_walk();
    const int start_reads = reads;
    descend(leaf.tables);
    translate_g(slots[leaf.tables], GR);
    reply(0x100000 + slots[leaf.tables], entry(leaf.ppn, leaf.flags));
    translate_g(leaf.translated, GW);
    finish_guest_under_stall(NONE, va, STORE, 0x100000 + leaf.translated,
                             leaf.translated, leaf.translated);
    CHECK(reads - start_reads == 4 * static_cast<int>(leaf.tables + 1) + 3);
  }

  // A 4 KiB VS leaf changes bits 29:12. The final G leaf must merge
  // its superpage offset from that GPA, not the original VA or the raw G PPN.
  constexpr auto gpa = UINT64_C(0x88875abc);
  constexpr auto base = UINT64_C(0x80000180000000);
  constexpr Leaf g_leaves[] = {
      {0, base >> 12, GW, 0x80000188875abc}, // 1 GiB
      {1, base >> 12, GW, 0x80000180075abc}, // 2 MiB
      {2, (base >> 12) | 8, GW | (UINT64_C(1) << 63), 0x80000180005abc}, // NAPOT
  };
  for (const auto &leaf : g_leaves) {
    begin_walk();
    descend(2);
    translate_g(slots[2], GR);
    reply(0x100000 + slots[2], entry(gpa >> 12, VW));
    constexpr std::uint64_t g_slots[] = {0x4010, 0x8220, 0x93a8};
    for (unsigned i = 0; i < leaf.tables; ++i)
      reply(g_slots[i], entry(8 + i, 1));
    reply(g_slots[leaf.tables], entry(leaf.ppn, leaf.flags));
    finish_guest_under_stall(NONE, va, STORE, leaf.translated, gpa, gpa);
  }
}

void check_translated_pte_offer_and_drain() {
  defaults();
  vs_mode = g_mode = g_pbmte = 1;
  // VS root in G root slot 0x605; VS VPN[2] = 0x12. G translates the
  // table page above 4 GiB with a 1 GiB leaf, preserving its 0x090 slot.
  vs_root = (UINT64_C(0x605) << 18) | 0x123;
  launch(UINT64_C(0x4aaeeaabc), LOAD);
  reply(0x7028, entry(0x140000, GR | (UINT64_C(1) << 61)));
  constexpr auto physical_pte = UINT64_C(0x140123090);
  wait_read(physical_pte, 1);
  for (unsigned i = 0; i < 3; ++i) {
    address = UINT64_C(0xbad00000) + (UINT64_C(1) << (30 + i));
    vs_root = g_root = 0x10 + i;
    vs_mode = g_pbmte = i & 1;
    pte = entry(0x40000 * (i + 1), GR);
    eval();
    CHECK(memory_valid && memory_address == physical_pte && memory_pbmt == 1);
    tick_model();
  }

  memory_ready = 1;
  tick_model();
  memory_ready = 0;
  cancel_now();
  defaults();
  g_mode = 1;
  // Same low nine root-index bits as the canceled walk, different quadrant.
  const auto next = (UINT64_C(0x205) << 30) | 0x678;
  address = next;
  command_valid = 1;
  for (unsigned i = 0; i < 3; ++i) {
    eval();
    CHECK(!command_ready && !completed && !memory_valid);
    tick_model();
  }
  response_valid = 1;
  pte = entry(0x40000, VR);
  tick_model();
  response_valid = 0;
  eval();
  CHECK(command_ready && !completed && !memory_valid);
  launch(next, LOAD);
  reply(0x5028, entry(0x80000, GR));
  finish_guest_under_stall(NONE, next, LOAD, 0x80000678, next, next);
}

void stall_host_fault(std::uint64_t va, std::uint8_t kind,
                      std::uint64_t waiting_va, std::uint8_t waiting_kind) {
  launch(va, kind);
  address = waiting_va;
  access = waiting_kind;
  command_valid = 1;
  for (int cycle = 0; cycle < 4; ++cycle) {
    eval();
    CHECK(completed && !command_ready && !memory_valid && fault == PAGE);
    CHECK(accepted_virtual == va && result_virtual == va && result_access == kind);
    CHECK(!result_address && !result_guest && !vs_leaf && !g_leaf &&
          !fault_guest && !implicit_read && !gva);
    tick_model();
  }
}

void check_host_walk_owner() {
  constexpr auto first = UINT64_C(0x40001234);
  constexpr auto next = UINT64_C(0xffffffff81234567);
  defaults();
  virtualized = 0;
  vs_mode = 1;
  // Neither idle bus activity nor a valid but canceled offer admits a walk.
  const auto previous = accepted_virtual;
  for (unsigned i = 0; i < 4; ++i) {
    command_valid = i & 1;
    cancel = command_valid;
    address = next + i;
    vs_root = 0x30 + i;
    g_root = 0x80 + i;
    vs_mode = i & 1;
    eval();
    CHECK(bool(command_ready) == !cancel && !memory_valid && !completed);
    tick_model();
    CHECK(accepted_virtual == previous && !memory_valid && !completed);
  }
  cancel = 0;
  vs_mode = 1;
  vs_root = 5;
  launch(first, FETCH);
  vs_root = 9;
  eval();
  CHECK(accepted_virtual == first && memory_valid && memory_address == 0x5008);
  wait_read(0x5008);
  memory_ready = 1;
  tick_model();
  memory_ready = 0;
  address = next;
  access = LOAD;
  command_valid = 1;
  cancel_now();
  for (int i = 0; i < 3; ++i) {
    CHECK(accepted_virtual == first && !command_ready && !memory_valid && !completed);
    tick_model();
  }
  pte = entry(0, VR);
  response_valid = 1;
  tick_model();
  response_valid = 0;
  eval();
  CHECK(command_ready && !completed && accepted_virtual == first);

  // First idle edge after draining a canceled PTE. The orphan leaf and the
  // waiting load must not replace the immediate fault or its access kind.
  const auto bad = next ^ (UINT64_C(1) << 53);
  stall_host_fault(bad, STORE, next, LOAD);
  finish(PAGE, bad, STORE, 0);
  vs_root = 0x15;
  launch(next, LOAD);
  vs_root = 0x33;
  address = first;
  access = FETCH;
  command_valid = 1;
  // All three VPN indices and the final byte offset must come from next.
  reply(0x15ff0, entry(2, 1));
  reply(0x2048, entry(3, 1));
  reply(0x31a0, entry(0xabc, VR));
  for (int i = 0; i < 3; ++i) {
    vs_root = 0x40 + i;
    eval();
    CHECK(completed && !command_ready && accepted_virtual == next &&
          result_virtual == next && result_address == 0xabc567 && result_access == LOAD);
    tick_model();
  }
  command_valid = 0;
  finish(NONE, next, LOAD, 0xabc567);
  CHECK(command_ready && accepted_virtual == next);
}

void check_host_leaf_offsets() {
  constexpr auto va = UINT64_C(0xffffffff9234d5ab);
  constexpr auto napot = UINT64_C(1) << 63;
  struct Leaf {
    unsigned level;
    std::uint64_t flags, ppn, expected;
  };
  constexpr Leaf leaves[] = {
      {0, VR,         0xabcde123456, 0xabcde1234565ab}, // 4 KiB
      {0, VR | napot, 0xabcde123458, 0xabcde12345d5ab}, // 64 KiB
      {1, VR,         0xabcde123400, 0xabcde12354d5ab}, // 2 MiB
      {2, VR,         0xabcdec00000, 0xabcdec1234d5ab}, // 1 GiB
  };
  defaults();
  virtualized = 0;
  vs_mode = 1;
  unsigned root = 4;
  for (const auto &leaf : leaves) {
    vs_root = root++;
    launch(va, LOAD);
    auto slot = (vs_root << 12) + 0xff0;
    if (leaf.level < 2) {
      reply(slot, entry(2, 1));
      slot = 0x2488;
    }
    if (leaf.level == 0) {
      reply(slot, entry(3, 1));
      slot = 0x3a68;
    }
    const auto leaf_pte = entry(leaf.ppn, leaf.flags);
    reply(slot, leaf_pte);
    command_valid = 1;
    for (unsigned i = 1; i <= 3; ++i) {
      address = va + i;
      vs_root = root + i;
      pte = entry(i, 1);
      eval();
      CHECK(completed && !memory_valid && !command_ready && fault == NONE);
      CHECK(result_virtual == va && result_address == leaf.expected &&
            result_guest == leaf.expected && vs_leaf == leaf_pte);
      tick_model();
    }
    if (leaf.level == 1) {
      // Cancel this held success on its acceptance edge. The next walk must
      // read its new root, not this leaf or the offered replacement address.
      cancel = 1;
      completion_ready = 1;
      eval();
      CHECK(!completed && !command_ready);
      tick_model();
      cancel = completion_ready = 0;
      command_valid = 0;
      eval();
      CHECK(command_ready && !completed);
    } else {
      command_valid = 0;
      finish(NONE, va, LOAD, leaf.expected);
    }
  }

  // A fault must not expose a table PPN as a physical result.
  launch(va, LOAD);
  reply((vs_root << 12) + 0xff0, 0);
  CHECK(result_address == 0 && result_guest == 0);
  finish(PAGE, va, LOAD, 0);

  // A Bare host success has no leaf PPN; it returns the accepted VA unchanged.
  constexpr auto bare = UINT64_C(0xabcdef12345dbe);
  defaults();
  launch(bare, LOAD);
  address = va;
  finish(NONE, bare, LOAD, bare);
}

int main() {
  return run_test([] {
    reset = 1;
    virtualized = 1;
    command_valid = 0;
    vs_mode = 0;
    g_mode = 0;
    address = 0;
    access = 1;
    privilege = 1;
    vs_root = 1;
    g_root = 4;
    vs_sum = 0;
    vs_mxr = 0;
    hs_mxr = 0;
    vs_pbmte = 0;
    g_pbmte = 0;
    cancel = 0;
    memory_ready = 0;
    memory_fault = 0;
    response_valid = 0;
    completion_ready = 0;
    pte = 0;

    for (unsigned repeat_index = 0; repeat_index < (3); ++repeat_index)
      tick_model();
    falling();
    reset = 0;
    defaults();
    launch(UINT64_C(0x123456), LOAD);
    finish(NONE, UINT64_C(0x123456), LOAD, UINT64_C(0x123456));

    defaults();
    launch(UINT64_C(549755813888), FETCH);
    finish(NONE, UINT64_C(549755813888), FETCH, UINT64_C(549755813888));
    defaults();
    launch(UINT64_C(72057594037927936), LOAD);
    finish(PHYSICAL, UINT64_C(72057594037927936), LOAD, 0);
    defaults();
    vs_mode = 1;
    launch(UINT64_C(549755813888), LOAD);
    finish_guest_under_stall(PAGE, UINT64_C(549755813888), LOAD, 0, UINT64_C(549755813888), 0);

    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    defaults();
    vs_root = 99;
    privilege = 0;
    reply(UINT64_C(0x1000), entry(2, UINT64_C(0x21)));
    reply(UINT64_C(0x2000), entry(3, 1));
    reply(UINT64_C(0x3008), entry(5, VR));
    while (!completed)
      tick_model();
    if (!((vs_leaf >> 5) & 1) || g_leaf != 0 ||
        result_guest != UINT64_C(0x5234))
      fail(1, "VS leaf or Bare G snapshot");
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x5234));

    defaults();
    g_mode = 1;
    launch(UINT64_C(1099511632436), LOAD);
    reply(UINT64_C(0x6000), entry(8, 1));
    reply(UINT64_C(0x8000), entry(9, 1));
    reply(UINT64_C(0x9008), entry(UINT64_C(0x222), GR | UINT64_C(0x20)));
    while (!completed)
      tick_model();
    if (((g_leaf >> 5) & 1) || vs_leaf != 0)
      fail(1, "G global bool must be ignored");
    finish(NONE, UINT64_C(1099511632436), LOAD, UINT64_C(0x222234));
    check_nested_frame_reuse();
    // A G-Bare bit-55 success and its bit-63 alias have identical low 56
    // bits. Only the former supplies a PA; the latter retains the full fault GPA.
    constexpr auto high_bare = UINT64_C(0x80000188875abc);
    defaults();
    launch(high_bare, LOAD);
    finish_guest_under_stall(NONE, high_bare, LOAD, high_bare, high_bare, high_bare);
    defaults();
    constexpr auto bare_alias = high_bare | (UINT64_C(1) << 63);
    launch(bare_alias, LOAD);
    finish_guest_under_stall(PHYSICAL, bare_alias, LOAD, 0, bare_alias, bare_alias);
    // A subsequent G-only walk must ignore the previously saved final VS page.
    for (unsigned high_bit : {41u, 63u}) {
      defaults();
      g_mode = 1;
      const auto bad_gpa = (UINT64_C(1) << high_bit) | 0x1234;
      launch(bad_gpa, LOAD);
      finish_guest_under_stall(GUEST, bad_gpa, LOAD, 0, bad_gpa, bad_gpa);
    }
    check_translated_pte_offer_and_drain();
    defaults();
    g_mode = 1;
    g_root = 5;
    launch(UINT64_C(0x1234), LOAD);
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    g_mode = 1;
    vs_root = UINT64_C(536870912);
    launch(UINT64_C(0x1234), LOAD);
    constexpr auto implicit_gpa = UINT64_C(1) << 41;
    finish_guest_under_stall(GUEST, 0x1234, LOAD, 0, implicit_gpa, implicit_gpa, true);

    defaults();
    vs_mode = 1;
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(UINT64_C(0x40000), GR));
    reply(UINT64_C(0x40001000), entry(2, 1));
    reply(UINT64_C(0x4000), entry(UINT64_C(0x40000), GR));
    reply(UINT64_C(0x40002000), entry(UINT64_C(0x200), VR));
    reply(UINT64_C(0x4000), entry(UINT64_C(0x40000), GR));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x40201234));

    for (int kind = 0; kind < 3; kind++) {
      defaults();
      vs_mode = 1;
      g_mode = 1;
      launch(UINT64_C(0x1234), slice(kind, 1, 0));
      reply(UINT64_C(0x4000), 0);
      finish(GUEST, UINT64_C(0x1234), slice(kind, 1, 0), 0, UINT64_C(0x1000),
             1);
    }
    defaults();
    vs_mode = 1;
    g_mode = 1;
    launch(UINT64_C(0x1234), FETCH);
    reply(UINT64_C(0x4000), entry(0, GR));
    reply(UINT64_C(0x1000), 0);
    finish(PAGE, UINT64_C(0x1234), FETCH, 0);
    defaults();
    vs_mode = 1;
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR));
    reply(UINT64_C(0x1000), entry(0, VR));
    reply(UINT64_C(0x4000), 0);
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));

    for (int mxr_bits = 0; mxr_bits < 4; mxr_bits++) {
      for (int kind = 0; kind < 3; kind++) {
        defaults();
        vs_mode = 1;
        g_mode = 1;
        hs_mxr = ((mxr_bits >> (0)) & 1);
        vs_mxr = ((mxr_bits >> (1)) & 1);
        launch(UINT64_C(0x1234), slice(kind, 1, 0));
        reply(UINT64_C(0x4000), entry(0, GX));
        finish(GUEST, UINT64_C(0x1234), slice(kind, 1, 0), 0, UINT64_C(0x1000),
               1);
      }
    }

    defaults();
    vs_mode = 1;
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, VR));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1000), 1);
    defaults();
    g_mode = 1;
    vs_mxr = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GX));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    hs_mxr = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GX));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    vs_mxr = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, UINT64_C(0x49)));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    hs_mxr = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, UINT64_C(0x49)));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, GR));
    finish(PAGE, UINT64_C(0x1234), LOAD, 0);
    defaults();
    vs_mode = 1;
    vs_sum = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, GR));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    vs_sum = 1;
    launch(UINT64_C(0x1234), FETCH);
    reply(UINT64_C(0x1000), entry(0, GX));
    finish(PAGE, UINT64_C(0x1234), FETCH, 0);
    defaults();
    vs_mode = 1;
    privilege = 0;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, VR));
    finish(PAGE, UINT64_C(0x1234), LOAD, 0);
    defaults();
    vs_mode = 1;
    privilege = 0;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(0, GR));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), FETCH);
    reply(UINT64_C(0x4000), entry(0, GX));
    finish(NONE, UINT64_C(0x1234), FETCH, UINT64_C(0x1234));

    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(2, 1));
    reply(UINT64_C(0x2000), entry(3, 1));
    reply(UINT64_C(0x3008), entry(8, VR | (UINT64_C(1) << 63)));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(8, 1));
    reply(UINT64_C(0x8000), entry(9, 1));
    reply(UINT64_C(0x9008), entry(UINT64_C(0x108), GR | (UINT64_C(1) << 63)));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x101234));

    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), STORE);
    reply(UINT64_C(0x4000), entry(0, GW & ~UINT64_C(128)));
    finish(GUEST, UINT64_C(0x1234), STORE, 0, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), STORE);
    reply(UINT64_C(0x1000), entry(0, VW & ~UINT64_C(128)));
    finish(PAGE, UINT64_C(0x1234), STORE, 0);
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR & ~UINT64_C(64)));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(1, VR));
    finish(PAGE, UINT64_C(0x1234), LOAD, 0);
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR | (UINT64_C(1) << 54)));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(1, GR));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(8, UINT64_C(0x41)));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    vs_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x1000), entry(2, 1));
    reply(UINT64_C(0x2000), entry(3, 1));
    reply(UINT64_C(0x3008), entry(4, 1));
    finish(PAGE, UINT64_C(0x1234), LOAD, 0);

    defaults();
    vs_mode = 1;
    vs_pbmte = 1;
    launch(UINT64_C(0x1234), LOAD);
    vs_pbmte = 0;
    reply(UINT64_C(0x1000), entry(0, VR | (UINT64_C(2) << 61)));
    while (!completed)
      tick_model();
    if (slice(vs_leaf, 62, 61) != 2)
      fail(1, "VS PBMT or captured PBMTE lost");
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    vs_pbmte = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR | (UINT64_C(1) << 61)));
    finish(GUEST, UINT64_C(0x1234), LOAD, 0, UINT64_C(0x1234));
    defaults();
    g_mode = 1;
    g_pbmte = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR | (UINT64_C(1) << 61)));
    while (!completed)
      tick_model();
    if (slice(g_leaf, 62, 61) != 1)
      fail(1, "G PBMT lost");
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));

    defaults();
    vs_mode = 1;
    g_mode = 1;
    g_pbmte = 1;
    launch(UINT64_C(0x1234), LOAD);
    reply(UINT64_C(0x4000), entry(0, GR | (UINT64_C(1) << 61)));
    reply(UINT64_C(0x1000), entry(0, VR), 1);
    reply(UINT64_C(0x4000), entry(0, GR));
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));

    defaults();
    vs_mode = 1;
    g_mode = 1;
    launch(UINT64_C(0x1234), STORE);
    wait_read(UINT64_C(0x4000));
    memory_fault = 1;
    memory_ready = 1;
    tick_model();
    falling();
    memory_fault = 0;
    memory_ready = 0;
    finish(PHYSICAL, UINT64_C(0x1234), STORE, 0);

    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    wait_read(UINT64_C(0x4000));
    memory_ready = 1;
    response_valid = 1;
    pte = entry(0, GR);
    tick_model();
    falling();
    memory_ready = 0;
    response_valid = 0;
    finish(NONE, UINT64_C(0x1234), LOAD, UINT64_C(0x1234));

    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    wait_read(UINT64_C(0x4000));
    cancel_now();
    if (!command_ready || memory_valid || completed)
      fail(1, "unaccepted cancel did not release");
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    wait_read(UINT64_C(0x4000));
    memory_ready = 1;
    tick_model();
    falling();
    memory_ready = 0;
    cancel_now();
    command_valid = 1;
    address = UINT64_C(0x5678);
    for (unsigned repeat_index = 0; repeat_index < (3); ++repeat_index) {
      tick_model();
      if (command_ready || memory_valid || completed)
        fail(1, "orphan response owner lost");
    }
    falling();
    cancel_now();
    if (command_ready)
      fail(1, "repeated cancellation forgot pending PTE");
    response_valid = 1;
    pte = entry(0, GR);
    tick_model();
    falling();
    response_valid = 0;
    command_valid = 0;
    if (!command_ready || completed)
      fail(1, "drain did not release silently");
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x5678), LOAD);
    reply(UINT64_C(0x4000), 0);
    finish(GUEST, UINT64_C(0x5678), LOAD, 0, UINT64_C(0x5678));
    defaults();
    g_mode = 1;
    launch(UINT64_C(0x1234), LOAD);
    wait_read(UINT64_C(0x4000));
    memory_ready = 1;
    tick_model();
    falling();
    memory_ready = 0;
    response_valid = 1;
    pte = entry(0, GR);
    cancel_now();
    response_valid = 0;
    if (!command_ready || completed)
      fail(1, "cancel on response edge leaked completion");

    // Consume a mapping with a nonzero leaf and address, then use the very
    // first idle edge to admit a fault with a different access kind.
    constexpr auto original = UINT64_C(0xa5a5800000004321);
    constexpr auto replacement = UINT64_C(0x4321);
    defaults();
    virtualized = 0;
    vs_mode = 1;
    launch(replacement, LOAD);
    reply(0x1000, entry(0x40000, VR));
    CHECK(completed && vs_leaf == entry(0x40000, VR));
    finish(NONE, replacement, LOAD, 0x40004321);
    stall_host_fault(original, FETCH, replacement, LOAD);

    // Cancel wins over both completion acceptance and the waiting replacement.
    completion_ready = 1;
    cancel = 1;
    eval();
    if (completed || command_ready)
      fail(1, "transfer escaped cancellation");
    tick_model();
    cancel = 0;
    completion_ready = 0;
    eval();
    if (!command_ready || completed)
      fail(1, "canceled completion did not release the walker");
    launch(replacement, LOAD);
    address = original;
    reply(UINT64_C(0x1000), entry(0, VR));
    finish(NONE, replacement, LOAD, replacement);
    check_host_walk_owner();
    check_host_leaf_offsets();
  });
}
