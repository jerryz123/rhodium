// Checks speculative and authorized translations, invalidation, faults, and split accesses.
// SPDX-License-Identifier: Apache-2.0
#include "speculative-atomics.hpp"
#include "../../../common/cache/tests/rsim/committed-hlvx.hpp"
#include "../../../common/cache/tests/rsim/speculative-access.hpp"
#include "../../../common/mmu/tests/rsim/guest-bare-prefetch.hpp"
#include "../../../common/mmu/tests/rsim/prefetch-flush.hpp"

void falling() {
  eval();
  eval();
}
void offer_wb(std::uint64_t va) {
  falling();
  address = va;
  wb_valid = 1;
  tick_model();
  falling();
  wb_valid = 0;
}
void wait_request(std::uint64_t pa) {
  eval(); // Settle a just-withdrawn WB offer before observing the next PTE request.
  for (int i = 0; !physical_valid && i < 80; i++)
    tick_model();
  CHECK(physical_valid && physical_address == pa);
  falling();
}
void return_data(std::uint64_t data, bool core_reply = 0) {
  response_valid = 1;
  response_data = data;
  eval();
  CHECK(response_ready && completed == core_reply);
  if (core_reply)
    CHECK(completed_data == data);
  tick_model();
  falling();
  response_valid = 0;
}
void reply(std::uint64_t pa, std::uint64_t data) {
  wait_request(pa);
  CHECK(physical_locality == 0 && physical_pbmt == 0);
  physical_ready = 1;
  tick_model();
  falling();
  physical_ready = 0;
  return_data(data);
}
void fence() {
  falling();
  invalidate = 1;
  tick_model();
  falling();
  invalidate = 0;
  tick_model();
  falling();
}
void start_split(std::uint64_t va, int operation = 1, int width = 3) {
  falling();
  address = va;
  access = ((operation)&low_mask(4));
  split_width = ((width)&low_mask(2));
  split_valid = 1;
  eval();
  CHECK(split_ready);
  tick_model();
  falling();
  split_valid = 0;
}
void finish_split(std::uint64_t value, std::uint64_t fault_va = 0,
                  bool page = 0, bool access_error = 0) {
  for (int i = 0; !split_completed && i < 80; i++)
    tick_model();
  CHECK(split_completed && split_page_fault == page &&
        split_access_fault == access_error);
  if (page || access_error)
    CHECK(split_fault_address == fault_va);
  else
    CHECK(split_result == value);
  CHECK(!completed);
  tick_model();
  falling();
}
void check_first_page_fault(int operation) {
  constexpr std::uint64_t va = 0x500ffd;
  address = va;
  access = operation;
  ex_valid = 1;
  tick_model();
  falling();
  ex_valid = 0;
  eval();
  CHECK(result_valid && outcome == 0 && !resolve_valid && !physical_valid);
  start_split(va, operation);
  for (int cycle = 0; !split_completed && cycle < 20; ++cycle) {
    CHECK(!physical_valid);
    tick_model();
  }
  CHECK(split_completed && split_page_fault && !split_access_fault &&
        split_fault_address == va && !physical_valid && !completed);
  tick_model();
  falling();
}
void walk_data(std::uint64_t leaf) {
  reply(UINT64_C(0x10000), (UINT64_C(17) << 10) | 1);
  reply(UINT64_C(0x11010), (UINT64_C(18) << 10) | 1);
  reply(UINT64_C(0x12800), leaf);
  for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
    tick_model();
  falling();
}
void walk_at(std::uint64_t va, std::uint64_t leaf, int level = 0) {
  reply(UINT64_C(0x10000) + ((va >> 30) & 511) * 8,
        level == 2 ? leaf : (UINT64_C(17) << 10) | 1);
  if (level < 2)
    reply(UINT64_C(0x11000) + ((va >> 21) & 511) * 8,
          level == 1 ? leaf : (UINT64_C(18) << 10) | 1);
  if (level < 1)
    reply(UINT64_C(0x12000) + ((va >> 12) & 511) * 8, leaf);
  for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
    tick_model();
  falling();
}
void data_hit(std::uint64_t va, std::uint64_t pa, int operation = 1) {
  address = va;
  access = ((operation)&low_mask(4));
  ex_valid = 1;
  tick_model();
  falling();
  ex_valid = 0;
  eval();
  CHECK(result_valid && resolve_valid && resolve_address == pa &&
        !physical_valid);
  tick_model();
  falling();
  wb_valid = 1;
  eval();
  CHECK(physical_valid && physical_address == pa && physical_access == access &&
        !wb_fault);
  // No acceptance: inspect the authorization path without allocating a reply.
  wb_valid = 0;
}
void start_window(std::uint64_t first, std::uint64_t last) {
  vector_precheck_in.prequest = {1, {first, last, 0}};
  vector_precheck_in.presponse.pready = 0;
  eval();
  CHECK(vector_precheck_out.prequest.pready);
  tick_model();
  vector_precheck_in.prequest = {};
}
void accept_window(bool safe) {
  // Neither a different live range nor a stalled response changes the pinned mappings.
  vector_precheck_in.prequest.pbits = {0, 7, 1};
  for (unsigned stall = 0; stall < 3; ++stall) {
    eval();
    CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits == safe);
    CHECK(!vector_precheck_out.prequest.pready && !physical_valid && !wb_fault);
    tick_model();
  }
  vector_precheck_in.presponse.pready = 1;
  tick_model();
  vector_precheck_in.presponse.pready = 0;
}
void release_window() {
  vector_precheck_in.prelease.pvalid = 1;
  tick_model();
  vector_precheck_in.prelease.pvalid = 0;
}
// The MEM hit is partial, not permission to dispatch. On the next edge WB
// must select its captured VA/access even when a different MEM request is live.
void crossing_probe(std::uint64_t va, bool store, unsigned ppn, unsigned last_ppn,
                    bool allowed, bool check_revoke = false) {
  vector_fast_in.prequest = {1, {va, (va | 4095) + 8, store}};
  eval();
  CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.pneeds_ulast);
  auto first = vector_fast_out.presponse.pbits;
  CHECK(first.pppn == ppn && !physical_valid);
  CHECK(first.prange.plast == ((va | 4095) + 8) && first.prange.pstore == store);
  tick_model();
  vector_fast_in.pcandidate = first;
  // A partial proof has no second PPN. WB must probe the saved last VA.
  vector_fast_in.pcandidate.plast_uppn = 0xdead;
  vector_fast_in.pfinish = 1;
  vector_fast_in.prequest = {1, {va, va, !store}};
  eval();
  CHECK(!vector_fast_out.presponse.pvalid && !physical_valid && !wb_fault);
  CHECK(vector_fast_out.pcandidate_ucurrent && bool(vector_fast_out.plast_upage.pvalid) == allowed);
  if (allowed) CHECK(vector_fast_out.plast_upage.pbits == last_ppn);
  if (check_revoke) {
    invalidate = 1;
    eval(); CHECK(!vector_fast_out.pcandidate_ucurrent);
    tick_model(); invalidate = 0;
    eval(); CHECK(!vector_fast_out.pcandidate_ucurrent && !vector_fast_out.plast_upage.pvalid);
  }
  vector_fast_in.pfinish = vector_fast_in.prequest.pvalid = 0;
  eval();
}

void data_page_fault(std::uint64_t va, int operation = 1) {
  address = va;
  access = ((operation)&low_mask(4));
  wb_valid = 1;
  eval();
  CHECK(wb_fault && !physical_valid && !wb_ready &&
        wb_fault_bits.pcause == (operation == 1 ? 13 : 15) &&
        wb_fault_bits.pvalue == va);
  tick_model();
  falling();
  wb_valid = 0;
}

void check_queued_guest_root() {
  constexpr auto first = UINT64_C(0x8000000000000010);
  constexpr auto aligned = UINT64_C(0x8000000000000014);
  constexpr auto high = UINT64_C(1) << 40;
  constexpr auto va = (UINT64_C(1) << 30) + 0x6000;
  // The standalone resolver sees raw contexts, not just CSR-legalized roots.
  for (auto queued : {aligned, aligned | high, aligned | UINT64_C(1)}) {
    fence();
    guest_state.phgatp = first;
    fetch_address = 0x2000;
    fetch_valid = 1;
    tick_model();
    fetch_valid = 0;
    wait_request(0x10000);

    guest_state.phgatp = queued;
    offer_wb(va);
    guest_state.phgatp = first;
    fetch_valid = queued == aligned; // Compete for the next walk with a fresh fetch.
    fetch_address = (UINT64_C(2) << 30) + 0x2000;
    reply(0x10000, 0);
    if (fetch_valid) {
      wait_request(0x14008); // Queued HGATP and data VPN, not the new fetch or live root.
      fetch_valid = 0;
      reply(0x14008, 0);
    }
    for (unsigned cycle = 0; cycle < 16; ++cycle) {
      eval();
      CHECK(!physical_valid); // Neither a misaligned nor an unmapped root may alias RAM.
      tick_model();
    }

    wb_valid = 1;
    guest_state.phgatp = queued ^ high;
    eval();
    CHECK(!wb_fault);
    guest_state.phgatp = queued;
    eval();
    CHECK(wb_fault && wb_fault_bits.pcause == ((queued & high) ? 5 : 21) &&
          wb_fault_bits.pvalue == va);
    wb_valid = 0;
  }
  guest_state.phgatp = first;
}

void hint(std::uint64_t va, int operation, bool accepted, std::uint64_t pa = 0,
          int cancel_stage = 0) {
  // Two registered stages; neither a dropped hint nor a successful probe walks.
  falling();
  prefetch_in = {1, {va, std::uint8_t(operation & 3)}};
  eval();
  CHECK(!physical_prefetch_out.pvalid);
  tick_model();
  falling();
  CHECK(!physical_prefetch_out.pvalid);
  prefetch_in = {};
  if (cancel_stage == 1)
    invalidate = 1;
  tick_model();
  falling();
  if (cancel_stage == 2)
    invalidate = 1;
  prefetch_kill = cancel_stage == 3 || cancel_stage == 4; // Registered CSR status write.
  if (cancel_stage == 3)
    mstatus = mstatus ^ (UINT64_C(1) << 18);
  if (cancel_stage == 4)
    mstatus = mstatus ^ (UINT64_C(1) << 3);
  eval();
  CHECK(physical_prefetch_out.pvalid == accepted && !physical_valid &&
        !completed && !wb_fault);
  if (accepted)
    CHECK(physical_prefetch_out.pbits.paddress == pa &&
          physical_prefetch_out.pbits.poperation == ((operation)&low_mask(2)));
  tick_model();
  falling();
  prefetch_kill = 0;
  invalidate = 0;
  for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index) {
    tick_model();
    CHECK(!physical_valid && !physical_prefetch_out.pvalid);
  }
  falling();
}
constexpr uint64_t epoch_va = 0x16008, paged = UINT64_C(1) << 63;
enum class Root { Satp, Vsatp, Hgatp };

void map_epoch_page(unsigned root, unsigned page, unsigned flags, uint64_t va = epoch_va) {
  offer_wb(va);
  reply(uint64_t(root) << 12, (17u << 10) | 1);
  reply(0x11000, (18u << 10) | 1);
  reply(0x12000 + ((va >> 12) & 511) * 8, (page << 10) | flags);
  for (unsigned i = 0; i < 5; ++i) tick_model();
}

// A root write invalidates at retirement. The physical return still belongs to
// the old walk; neither that reply nor a previously resident hit can warm the new root.
void check_root_write(Root root) {
  constexpr auto va = epoch_va;
  auto set_root = [&](unsigned ppn) {
    switch (root) {
    case Root::Satp: satp = paged | ppn; break;
    case Root::Vsatp: guest_state.pvsatp = paged | ppn; break;
    case Root::Hgatp: guest_state.phgatp = paged | ppn; break;
    }
  };
  guest_state = {};
  satp = 0;
  guest_state.pvirtualized = root != Root::Satp;
  set_root(16);
  fence();
  const unsigned leaf = root == Root::Hgatp ? 0xdf : 0xcf;
  map_epoch_page(16, 22, leaf);
  hint(va, 2, true, 0x16000);

  // The ITLB is cold even though the DTLB has the same VA.
  fetch_address = va;
  fetch_valid = 1;
  wait_request(0x10000);
  physical_ready = 1;
  tick_model();
  physical_ready = fetch_valid = 0;
  // Queue a cold data page behind the accepted fetch PTE. A root write
  // must cancel this owner too, even if the physical response comes later.
  offer_wb(va + 4096);
  vector_fast_in.prequest = {1, {va, va + 4096, 0}};
  eval();
  CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.presponse.pbits.pppn == 22);
  CHECK(vector_fast_out.pneeds_ulast);
  const auto proof = vector_fast_out.presponse.pbits;
  CHECK(proof.pcontext.pvs_uroot_uppn == (!integrated_epoch && root != Root::Hgatp ? 16 : 0));
  CHECK(proof.pcontext.pg_uroot_uppn == (!integrated_epoch && root == Root::Hgatp ? 16 : 0));
  vector_fast_in.pcandidate = proof;
  eval();
  CHECK(vector_fast_out.pcandidate_ucurrent);
  mstatus ^= UINT64_C(1) << 19; // MXR changes permissions without changing roots.
  eval();
  CHECK(!vector_fast_out.pcandidate_ucurrent);
  mstatus ^= UINT64_C(1) << 19;
  invalidate = 1;
  eval();
  CHECK(!vector_fast_out.presponse.pvalid); // No old proof on the invalidate edge.
  tick_model(); // CSR state changes at this edge, not before it.
  invalidate = 0;
  set_root(20);
  tick_model();
  return_data(leaf); // An apparently successful old superpage must not fill.
  for (unsigned i = 0; i < 8; ++i) {
    tick_model();
    CHECK(!physical_valid);
  }
  eval();
  CHECK(!vector_fast_out.presponse.pvalid);
  vector_fast_in.prequest.pvalid = 0;
  hint(va, 2, false);
  hint(va, 1, false);
  map_epoch_page(20, 23, leaf);
  hint(va, 2, true, 0x17000);
  // Even a successful second-page probe cannot complete the old first page.
  map_epoch_page(20, 24, leaf, va + 4096);
  vector_fast_in.pfinish = 1;
  eval();
  CHECK(!vector_fast_out.pcandidate_ucurrent && !vector_fast_out.plast_upage.pvalid);
  vector_fast_in.pfinish = 0;
  crossing_probe(va, false, 23, 24, true);
  address = va;
  wb_valid = 1;
  eval();
  CHECK(!wb_fault && physical_valid && physical_address == 0x17008);
  wb_valid = 0;
}

// Repeated WB offers during each stage of one guest walk must leave the
// pending slot free. Every G lookup starts at HGATP, including the final one.
void check_active_guest_retries() {
  satp = paged | 16;
  guest_state = {};
  guest_state.pvirtualized = 1;
  guest_state.pvsatp = paged | 24;
  guest_state.phgatp = paged | 20;
  fence();
  address = epoch_va;
  wb_valid = 1;
  tick_model();
  reply(0x14000, 0xdf); // G identity superpage for the VS PTE.
  reply(0x18000, 0xcf); // VS identity superpage.
  reply(0x14000, 0xdf); // Final G translation.
  wb_valid = 0;
  for (unsigned i = 0; i < 12; ++i) {
    tick_model();
    CHECK(!physical_valid); // A queued duplicate would launch a second walk.
  }
  data_hit(epoch_va, epoch_va);
}

// The same VA with different execute-read intent is not a duplicate. A
// standalone client can also switch VS roots without invalidating the walk.
void check_distinct_guest_walk(bool change_root) {
  guest_state = {};
  guest_state.phstatus = 0x100; // SPVP=S for both guest loads.
  guest_state.pvsatp = paged | 24;
  guest_access = 1;
  fence();
  offer_wb(epoch_va);
  wait_request(0x18000);
  if (change_root) guest_state.pvsatp = paged | 28;
  else guest_access = speculative_access::hlvx;
  offer_wb(epoch_va);
  guest_state.pvsatp = paged | 24;
  guest_access = 1;
  reply(0x18000, 0);
  const auto next_pte = change_root ? 0x1c000 : 0x18000;
  wait_request(next_pte);
  wb_valid = 1;
  eval();
  CHECK(wb_fault && wb_fault_bits.pcause == 13 && wb_fault_bits.pvalue == epoch_va);
  if (change_root) guest_state.pvsatp = paged | 28;
  else guest_access = speculative_access::hlvx;
  eval();
  CHECK(!wb_fault);
  wb_valid = 0;
  reply(next_pte, 0xcf);
  for (unsigned i = 0; i < 5; ++i) tick_model();
  data_hit(epoch_va, epoch_va);
  guest_access = speculative_access::normal;
}

// The queued data owner, not the fetch or the newer MEM probe, selects
// the first-stage root. An HLVX walk also needs the independent G root.
void check_queued_epoch_owner(bool guest) {
  constexpr uint64_t va = (UINT64_C(1) << 30) + 0x6008;
  satp = paged | 16;
  guest_state = {};
  guest_state.pvsatp = paged | 32;
  guest_state.phgatp = paged | 20;
  guest_state.phstatus = 0x100; // SPVP=S
  fence();
  fetch_address = 0x400008;
  fetch_valid = 1;
  wait_request(0x10000);
  fetch_valid = 0;
  guest_access = guest ? speculative_access::hlvx : speculative_access::normal;
  offer_wb(va);
  guest_access = guest ? speculative_access::normal : speculative_access::hlvx;
  address = 0x800008;
  ex_valid = 1;
  reply(0x10000, 0);
  reply(guest ? 0x14000 : 0x10008, 0);
  ex_valid = 0;
  for (unsigned i = 0; i < 8; ++i) tick_model();
  address = va;
  guest_access = guest ? speculative_access::hlvx : speculative_access::normal;
  wb_valid = 1;
  eval();
  CHECK(wb_fault && !physical_valid && wb_fault_bits.pvalue == va);
  CHECK(wb_fault_bits.pcause == (guest ? 21 : 13));
  if (guest) {
    CHECK(wb_fault_bits.pguest.pguest_uvirtual_uaddress && wb_fault_bits.pguest.paccess);
    CHECK(wb_fault_bits.pguest.pguest_uphysical_uaddress == 0x20008);
    guest_access = 1; // Same guest address, but not execute-read.
    eval();
    CHECK(!wb_fault);
  }
  wb_valid = 0;
  guest_access = speculative_access::normal;
}

// An implicit VS PTE read faults at the VS root GPA; a G-only walk faults
// at the original address. A root write must discard both ports' failures.
void check_fault_epoch(Root root) {
  constexpr uint64_t pc = 0x400008, va = 0x500038;
  guest_state = {};
  satp = 0;
  const bool guest = root != Root::Satp, implicit = root == Root::Vsatp;
  guest_state.pvirtualized = guest;
  if (guest) guest_state.phgatp = paged | 16;
  else satp = paged | 16;
  if (implicit) guest_state.pvsatp = paged | 32;
  fence();
  fetch_address = pc;
  fetch_valid = 1;
  wait_request(0x10000);
  fetch_valid = 0;
  offer_wb(va); // Queue behind the fetch; both faults must retain their own provenance.
  reply(0x10000, 0);
  reply(0x10000, 0);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  fetch_valid = wb_valid = 1;
  for (unsigned i = 0; i < 3; ++i) {
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && fetch_resolution.pvalue == pc &&
          fetch_resolution.pcause == (guest ? 20 : 12));
    CHECK(wb_fault && wb_fault_bits.pvalue == va && wb_fault_bits.pcause == (guest ? 21 : 13));
    CHECK(!physical_valid);
    if (guest) {
      CHECK(fetch_resolution.pguest.pguest_uvirtual_uaddress && wb_fault_bits.pguest.pguest_uvirtual_uaddress);
      CHECK(fetch_resolution.pguest.pguest_uphysical_uaddress == (implicit ? 0x20000 : pc));
      CHECK(wb_fault_bits.pguest.pguest_uphysical_uaddress == (implicit ? 0x20000 : va));
      CHECK(fetch_resolution.pguest.paccess == implicit && wb_fault_bits.pguest.paccess == implicit);
    }
    tick_model();
  }
  mstatus ^= UINT64_C(1) << 19;
  eval();
  CHECK(fetch_resolution.pdisposition == 2 && !wb_fault);
  mstatus ^= UINT64_C(1) << 19;
  fetch_valid = wb_valid = 0;
  invalidate = 1;
  tick_model();
  invalidate = 0;
  if (!guest) satp = paged | 20;
  else if (implicit) guest_state.pvsatp = paged | 36;
  else guest_state.phgatp = paged | 20;
  fetch_valid = wb_valid = 1;
  eval();
  CHECK(fetch_resolution.pdisposition == 2 && !wb_fault && !physical_valid);
  fetch_valid = wb_valid = 0;
}

int main() {
  return run_test([] {
    request_width = 3;
    lookup_outcome = 1; // Physical LoadHit.
    reset = 1;
    privilege = 1;
    satp = UINT64_C(0x8000000000000010);
    mstatus = 0;
    pbmte = 0;
    guest_access = 0;
    invalidate = 0;
    fetch_valid = 0;
    ex_valid = 0;
    wb_valid = 0;
    commit = 0;
    access = 1;
    locality = 0;
    fetch_address = UINT64_C(0x400000);
    address = UINT64_C(0x500008);
    physical_ready = 0;
    physical_fault = 0;
    response_valid = 0;
    response_data = 0;
    split_valid = 0;
    split_width = 3;
    split_data = UINT64_C(0x8877665544332211);
    for (unsigned repeat_index = 0; repeat_index < (3); ++repeat_index)
      tick_model();
    falling();
    reset = 0;
    for (auto root : {Root::Satp, Root::Vsatp, Root::Hgatp}) check_root_write(root);
    check_active_guest_retries();
    check_distinct_guest_walk(false);
    if (integrated_epoch) {
      for (bool guest : {false, true}) check_queued_epoch_owner(guest);
      for (auto root : {Root::Satp, Root::Vsatp, Root::Hgatp}) check_fault_epoch(root);
      return;
    }
    check_distinct_guest_walk(true);
    // Identical VA and paging modes, different host and guest roots in one epoch.
    satp = paged | 16;
    guest_state = {};
    guest_state.pvsatp = paged | 20;
    fence();
    map_epoch_page(16, 22, 0xcf);
    guest_state.pvirtualized = 1;
    map_epoch_page(20, 23, 0xcf);
    for (bool guest : {false, true}) {
      guest_state.pvirtualized = guest;
      tick_model(); // Discard any hint belonging to the previous privilege context.
      hint(epoch_va, 2, true, guest ? 0x17000 : 0x16000);
      address = epoch_va;
      wb_valid = 1;
      eval();
      CHECK(!wb_fault && physical_valid && physical_address == (guest ? 0x17008 : 0x16008));
      wb_valid = 0;
    }
    guest_state = {};
    satp = UINT64_C(0x8000000000000010);
    fetch_address = 0x400000;
    address = 0x500008;
    fence();
    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    for (int operation = 1; operation <= 3; operation++)
      hint(UINT64_C(0x50003f), operation, 0);
    privilege = 3;
    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    for (int operation = 1; operation <= 3; operation++)
      hint(UINT64_C(0x83), operation, 1, UINT64_C(0x80));
    hint(UINT64_C(0x100000000000083), 2,
         0); // Bare PA overflow must not alias a mapped line.
    hint(UINT64_C(0x3000), 2, 0); // Unmapped.
    hint(UINT64_C(0x2000), 2, 0); // Device.
    hint(UINT64_C(0x2300), 2, 0); // Noncacheable.
    hint(UINT64_C(0x2400), 3, 0); // Region does not contain a complete block.
    hint(UINT64_C(0x2625), 1, 1, UINT64_C(0x2600)); // Sv39 permits instruction-only ROM.
    hint(UINT64_C(0x2500), 1, 0); // Cacheable but not executable.
    constexpr auto high_ram = UINT64_C(1) << 32, high_rom = UINT64_C(1) << 33;
    for (unsigned operation : {2u, 3u})
      hint((UINT64_C(1) << 43) + 8, operation, false);
    hint(high_ram + 0xfff, 2, true, high_ram + 0xfc0);
    hint(high_ram + 0x40, 3, true, high_ram + 0x40);
    check_prefetch_flush_burst(high_ram, true, [](bool flush) {
      invalidate = flush;
      eval();
    }, [] { tick_model(); });
    check_prefetch_flush_burst(high_ram, true, [](bool kill) {
      prefetch_kill = kill;
      eval();
    }, [] { tick_model(); });
    // This map needs more bits than Sv39x4. Preserve bit 43 in Bare and
    // reject an otherwise identical unmapped address before it can alias.
    constexpr auto wide_line = (UINT64_C(1) << 43) + 0x1080;
    hint(wide_line + 8, 2, true, wide_line);
    hint((UINT64_C(1) << 52) | (wide_line + 8), 2, false);
    hint(high_ram + 0x40, 1, false);
    hint(high_rom + 0x83, 1, true, high_rom + 0x80);
    hint(high_rom + 0x83, 2, false);
    hint(high_rom + 0x83, 3, false);
    hint((UINT64_C(1) << 34) | high_rom | 0x83, 1, false);
    hint(high_ram + 0x40, 3, false, 0, 1);
    hint(high_rom + 0x83, 1, false, 0, 2);
    hint(UINT64_C(0x83), 2, 0, 0, 1);
    hint(UINT64_C(0x83), 2, 0, 0, 2);
    hint(UINT64_C(0x83), 2, 0, 0, 3);
    // A committed status write may conservatively cancel a hint even for MIE.
    hint(UINT64_C(0x83), 2, 0, 0, 4);
    privilege = 1;
    mstatus = 0;
    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    falling();
    // Cold EX indexing is unconditional, but a speculative miss never walks.
    ex_valid = 1;
    eval();
    CHECK(index_valid && index_address == UINT64_C(0x500008) &&
          !resolve_valid && !result_valid);
    tick_model();
    falling();
    ex_valid = 0;
    eval();
    CHECK(result_valid && outcome == 0 && !resolve_valid);
    for (unsigned repeat_index = 0; repeat_index < (8); ++repeat_index) {
      tick_model();
      CHECK(!physical_valid);
    }
    // A canonical high VA still produces a hint when Sv39 maps it into RAM.
    constexpr auto high_va = UINT64_C(0xffffffc000500008);
    offer_wb(high_va);
    walk_at(high_va, (UINT64_C(21) << 10) | UINT64_C(0xc7));
    hint(high_va, 2, true, 0x15000);
    hint(high_va ^ (UINT64_C(1) << 55), 2, false);
    fence();
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(21) << 10) | UINT64_C(0xc7));
    hint(UINT64_C(0x50003f), 2, 1, UINT64_C(0x15000));
    hint(UINT64_C(0x50003f), 3, 1, UINT64_C(0x15000));
    hint(UINT64_C(0x50003f), 1,
         0); // A DTLB entry is not an instruction-side entry.
    hint(UINT64_C(0x800050003f), 2,
         0); // A noncanonical alias must not use the resident VPN.
    privilege = 0;
    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    hint(UINT64_C(0x50003f), 2, 0);
    privilege = 1;
    for (unsigned repeat_index = 0; repeat_index < (2); ++repeat_index)
      tick_model();
    falling();
    ex_valid = 1;
    eval();
    CHECK(index_valid && !resolve_valid);
    tick_model();
    falling();
    ex_valid = 0;
    address = UINT64_C(0xdeadbeef);
    eval();
    CHECK(result_valid && resolve_valid &&
          resolve_address == UINT64_C(0x15008) && outcome == 1);
    tick_model();
    falling();
    // Current permissions are checked even on a resident supervisor mapping.
    privilege = 0;
    ex_valid = 1;
    address = UINT64_C(0x500008);
    tick_model();
    falling();
    ex_valid = 0;
    eval();
    CHECK(result_valid && outcome == 4 && !resolve_valid);
    tick_model();
    falling();
    privilege = 3;
    mstatus = (UINT64_C(1) << 17) | (UINT64_C(1) << 11);
    ex_valid = 1;
    tick_model();
    falling();
    ex_valid = 0;
    eval();
    CHECK(resolve_valid && resolve_address == UINT64_C(0x15008));
    tick_model();
    falling();
    privilege = 1;
    mstatus = 0;
    // Architectural invalidation forces a fresh walk and permits remapping.
    fence();
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(22) << 10) | UINT64_C(0xc7));
    ex_valid = 1;
    tick_model();
    falling();
    ex_valid = 0;
    eval();
    CHECK(resolve_valid && resolve_address == UINT64_C(0x16008));
    tick_model();
    falling();
    // Atomic MEM translation checks permissions without exposing a speculative
    // physical cache request. WB carries the exact operation to the service.
    for (int operation = 3; operation <= 9; operation++) {
      access = ((operation)&low_mask(4));
      address = operation >= 6 ? UINT64_C(0x50003f) : UINT64_C(0x500008);
      ex_valid = 1;
      tick_model();
      falling();
      ex_valid = 0;
      eval();
      CHECK(result_valid && outcome == 0 && !resolve_valid);
      tick_model();
      falling();
      wb_valid = 1;
      physical_ready = 1;
      eval();
      CHECK(wb_ready && physical_valid &&
            physical_address ==
                (operation >= 6 ? UINT64_C(0x1603f) : UINT64_C(0x16008)) &&
            physical_access == access);
      tick_model();
      falling();
      wb_valid = 0;
      physical_ready = 0;
      return_data(operation == 4 ? UINT64_C(1) : UINT64_C(0xffffffff81234567),
                  1);
    }
    // Read-only mappings permit LR, but fault SC/AMO with the original VA.
    access = 1;
    fence();
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(22) << 10) | UINT64_C(0x43));
    // The resident supervisor leaf denies U loads and S stores on page one.
    privilege = 0;
    check_first_page_fault(1);
    privilege = 1;
    check_first_page_fault(2);
    address = UINT64_C(0x500008);
    hint(
        UINT64_C(0x50003f), 3, 1,
        UINT64_C(
            0x16000)); // Hints require some PTE permission, not store permission or D.
    access = 3;
    wb_valid = 1;
    physical_ready = 1;
    eval();
    CHECK(wb_ready && !wb_fault && physical_access == 3);
    tick_model();
    falling();
    wb_valid = 0;
    physical_ready = 0;
    return_data(UINT64_C(7), 1);
    for (int operation = 4; operation <= 6; operation++) {
      access = ((operation)&low_mask(4));
      address = operation == 6 ? UINT64_C(0x50003f) : UINT64_C(0x500008);
      wb_valid = 1;
      eval();
      CHECK(wb_fault && !wb_ready && !physical_valid &&
            wb_fault_bits.pcause == 15 && wb_fault_bits.pvalue == address);
      tick_model();
      falling();
      wb_valid = 0;
    }
    // Management uses read-or-write PTE permission, does not require D, and
    // still carries store/AMO fault classification when translation fails.
    for (int operation = 7; operation <= 9; operation++) {
      access = ((operation)&low_mask(4));
      address = UINT64_C(0x50003f);
      wb_valid = 1;
      physical_ready = 1;
      eval();
      CHECK(wb_ready && !wb_fault && physical_valid &&
            physical_access == access && physical_address == UINT64_C(0x1603f));
      tick_model();
      falling();
      wb_valid = 0;
      physical_ready = 0;
      return_data(0, 1);
    }
    access = 8;
    fence();
    offer_wb(UINT64_C(0x50003f));
    walk_data(0);
    wb_valid = 1;
    eval();
    CHECK(wb_fault && !wb_ready && !physical_valid &&
          wb_fault_bits.pcause == 15 &&
          wb_fault_bits.pvalue == UINT64_C(0x50003f));
    tick_model();
    falling();
    wb_valid = 0;
    privilege = 3; // Use physical addresses for the paired speculative PMA checks.
    check_speculative_atomics(0x15008, 0);
    check_speculative_atomics(0x2000, 5);
    // Zero uses its own PMA capability, not atomic permission or natural alignment.
    access = 6;
    for (std::uint64_t addr : {0x2000u, 0x2403u, 0x2103u, 0x253fu, 0x233fu}) {
      address = addr;
      ex_valid = 1;
      tick_model();
      falling();
      ex_valid = 0;
      eval();
      CHECK(result_valid && !resolve_valid &&
            outcome == (addr == 0x253f || addr == 0x233f ? 0 : 5));
      tick_model();
      falling();
    }
    // Maintenance has no zero/atomic capability requirement, but checks the
    // whole block and requires at least one of read/write even on device PMAs.
    for (int operation = 7; operation <= 9; operation++)
      for (int scenario = 0; scenario < 4; scenario++) {
        access = ((operation)&low_mask(4));
        address = scenario == 0   ? UINT64_C(0x2103)
                  : scenario == 1 ? UINT64_C(0x2403)
                  : scenario == 2 ? UINT64_C(0x203f)
                                  : UINT64_C(0x253f);
        ex_valid = 1;
        tick_model();
        falling();
        ex_valid = 0;
        eval();
        CHECK(result_valid && !resolve_valid &&
              outcome == (scenario < 2 ? 5 : 0));
        tick_model();
        falling();
      }
    access = 1;
    privilege = 1;
    address = UINT64_C(0x500008);
    fence();
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(22) << 10) | UINT64_C(0xc7));
    // A WB request owns the DTLB instead of the younger MEM lookup.
    ex_valid = 1;
    tick_model();
    falling();
    ex_valid = 0;
    wb_valid = 1;
    address = UINT64_C(0x500010);
    eval();
    CHECK(result_valid && outcome == 3 && !resolve_valid &&
          physical_address == UINT64_C(0x16010));
    tick_model();
    falling();
    wb_valid = 0;
    // Two cold misses on the same edge: WB wins. Different root-level VPNs
    // distinguish the owners on the very first PTE request of each walk.
    fence();
    fetch_address = UINT64_C(0x40400000);
    fetch_valid = 1;
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(21) << 10) | UINT64_C(0xc7));
    walk_at(UINT64_C(0x40400000), (UINT64_C(20) << 10) | UINT64_C(0xcb));
    CHECK(fetch_resolution.pdisposition == 0 && fetch_physical == UINT64_C(0x14000));
    fetch_valid = 0;
    fetch_address = UINT64_C(0x400000);

    // A pulsed older WB miss is remembered while an instruction walk runs.
    // Dropping the fetch consumer (ordinary replay) must not restart that walk.
    for (bool discard : {false, true}) {
      fence();
      fetch_valid = 1;
      wait_request(UINT64_C(0x10000));
      address = UINT64_C(0x500008);
      wb_valid = 1;
      tick_model();
      falling();
      wb_valid = 0;
      fetch_valid = 0;
      reply(UINT64_C(0x10000), (UINT64_C(17) << 10) | 1);
      reply(UINT64_C(0x11010), (UINT64_C(18) << 10) | 1);
      reply(UINT64_C(0x12000), (UINT64_C(20) << 10) | UINT64_C(0xcb));
      // WB keeps priority over a live fetch; a discard cannot veto WB either.
      fetch_valid = 1;
      fetch_discard = discard;
      fetch_address = UINT64_C(0x402000);
      walk_data((UINT64_C(21) << 10) | UINT64_C(0xc7));
      fetch_discard = 0;
      fetch_valid = 0;
      fetch_address = UINT64_C(0x400000);
    }
    // An accepted fetch PTE survives cancellation. A normal WB transaction can
    // issue while that old response is outstanding; FIFO ownership distinguishes both.
    fence();
    fetch_valid = 1;
    wait_request(UINT64_C(0x10000));
    CHECK(physical_access == 1 && physical_mask == 0xff && physical_data == 0);
    physical_ready = 1;
    tick_model();
    falling();
    physical_ready = 0;
    fetch_valid = 0;
    invalidate = 1;
    tick_model();
    falling();
    invalidate = 0;
    privilege = 3;
    address = UINT64_C(0x80);
    wb_valid = 1;
    physical_ready = 1;
    eval();
    CHECK(wb_ready && physical_valid && physical_address == UINT64_C(0x80));
    tick_model();
    falling();
    wb_valid = 0;
    physical_ready = 0;
    privilege = 1;
    fetch_valid = 1;
    fetch_address = UINT64_C(0x400000);
    for (unsigned repeat_index = 0; repeat_index < (4); ++repeat_index) {
      tick_model();
      CHECK(!physical_valid);
    }
    falling();
    return_data((UINT64_C(17) << 10) | 1);
    return_data(UINT64_C(0xdeadbeef), 1);
    // A fresh translation must start at the root, never use the canceled PTE.
    reply(UINT64_C(0x10000), (UINT64_C(17) << 10) | 1);
    reply(UINT64_C(0x11010), (UINT64_C(18) << 10) | 1);
    reply(UINT64_C(0x12000), (UINT64_C(20) << 10) | UINT64_C(0xcb));
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    CHECK(fetch_resolution.pdisposition == 0 &&
          fetch_physical == UINT64_C(0x14000));
    fetch_valid = 0;
    hint(UINT64_C(0x40003f), 1, 1, UINT64_C(0x14000));
    // A distinct executable PTE would alias that valid instruction page if
    // the ITLB discarded its upper PPN before testing the physical bound.
    fetch_address = 0x401038;
    fetch_valid = 1;
    walk_at(0x401038, (((UINT64_C(1) << 42) | 20) << 10) | 0xcb);
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && fetch_resolution.pcause == 1 &&
          fetch_resolution.pvalue == 0x401038 && !physical_valid);
    fetch_valid = 0;
    hint(0x401038, 1, false);
    // PTE physical admission failure becomes a precise original data VA fault.
    offer_wb(UINT64_C(0x501038));
    wait_request(UINT64_C(0x10000));
    physical_fault = 1;
    tick_model();
    falling();
    physical_fault = 0;
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    wb_valid = 1;
    eval();
    CHECK(wb_fault && !wb_ready && wb_fault_bits.pcause == 5 &&
          wb_fault_bits.pvalue == UINT64_C(0x501038));
    // An architecturally invalid page table in a device region faults locally;
    // admitting ordinary MMIO must not accidentally admit speculative PTE reads.
    falling();
    wb_valid = 0;
    fence();
    satp = UINT64_C(0x8000000000000002);
    offer_wb(UINT64_C(0x500008));
    for (unsigned repeat_index = 0; repeat_index < (12); ++repeat_index) {
      tick_model();
      CHECK(!physical_valid);
    }
    falling();
    wb_valid = 1;
    eval();
    CHECK(wb_fault && !wb_ready && wb_fault_bits.pcause == 5 &&
          wb_fault_bits.pvalue == UINT64_C(0x500008));
    falling();
    wb_valid = 0;
    privilege = 3;
    satp = 0;
    fence();
    // Byte masks and shifts preserve all neighboring lanes. Prefix acceptance
    // is irrevocable, but no second fragment appears before its response.
    locality = 4;
    start_split(UINT64_C(0x307), 2, 3);
    locality = 0;
    wait_request(UINT64_C(0x300));
    CHECK(physical_locality == 4);
    CHECK(physical_mask == UINT64_C(0x80) &&
          physical_data == UINT64_C(0x1100000000000000));
    physical_ready = 1;
    tick_model();
    falling();
    physical_ready = 0;
    for (unsigned repeat_index = 0; repeat_index < (4); ++repeat_index) {
      tick_model();
      CHECK(!physical_valid && !split_completed);
    }
    falling();
    return_data(UINT64_C(0xdeadbeefdeadbeef)); // A store reply must not replace its payload.
    wait_request(UINT64_C(0x308));
    CHECK(physical_locality == 4);
    CHECK(physical_mask == UINT64_C(0x7f) &&
          physical_data == UINT64_C(0x88776655443322));
    physical_ready = 1;
    tick_model();
    falling();
    physical_ready = 0;
    return_data(0);
    finish_split(0);
    start_split(UINT64_C(0x303), 1, 1);
    reply(UINT64_C(0x300), UINT64_C(0x8877665544332211));
    finish_split(UINT64_C(0x5544));
    // Stall the second page walk after the first fragment completes. A fault
    // must report page two, neither publishing a partial load nor repeating a store.
    privilege = 1;
    satp = UINT64_C(0x8000000000000010);
    for (int operation : {1, 2}) {
      fence();
      locality = 2;
      start_split(UINT64_C(0x500ffd), operation, 3);
      locality = 0;
      walk_data((UINT64_C(21) << 10) | UINT64_C(0xc7));
      wait_request(UINT64_C(0x15ff8));
      CHECK(physical_mask == UINT64_C(0xe0));
      CHECK(physical_locality == 2);
      physical_ready = 1;
      tick_model();
      falling();
      physical_ready = 0;
      return_data(UINT64_C(0x123456789abcdef0));
      reply(UINT64_C(0x10000), (UINT64_C(17) << 10) | 1);
      reply(UINT64_C(0x11010), (UINT64_C(18) << 10) | 1);
      wait_request(UINT64_C(0x12808));
      for (unsigned stall = 0; stall < 3; ++stall) {
        CHECK(physical_valid && physical_address == UINT64_C(0x12808) && !split_completed);
        tick_model();
        falling();
      }
      reply(UINT64_C(0x12808), 0);
      finish_split(0, UINT64_C(0x501000), 1);
    }
    // Device fragments are rejected locally, even when one natural beat would
    // otherwise cover the access. Atomic alignment remains a core decision.
    privilege = 3;
    start_split(UINT64_C(0x2001), 1, 1);
    finish_split(0, UINT64_C(0x2001), 0, 1);
    // One accepted leaf supplies the full 64 KiB mapping through each bank.
    // Cold walks begin at different subpages; neighboring PTEs are never read.
    privilege = 1;
    satp = UINT64_C(0x8000000000000010);
    access = 1;
    for (int first = 0; first < 16; first += 7) {
      std::uint64_t va;
      va = UINT64_C(0x500000) + ((first * 4096) & low_mask(64)) +
           UINT64_C(0x128);
      fence();
      offer_wb(va);
      walk_at(va, UINT64_C(0x80000000000060cf));
      for (int page = 0; page < 16; page++) {
        data_hit(UINT64_C(0x500000) + ((page * 4096) & low_mask(64)),
                 UINT64_C(0x10000) + ((page * 4096) & low_mask(64)));
        data_hit(UINT64_C(0x500128) + ((page * 4096) & low_mask(64)),
                 UINT64_C(0x10128) + ((page * 4096) & low_mask(64)), 2);
        data_hit(UINT64_C(0x500ff8) + ((page * 4096) & low_mask(64)),
                 UINT64_C(0x10ff8) + ((page * 4096) & low_mask(64)));
      }
      hint(UINT64_C(0x50ffff), 2, 1, UINT64_C(0x1ffc0));
      // Outside the mapping, speculative MEM returns Slow, without walking.
      for (int side = 0; side < 2; side++) {
        address = side == 0 ? UINT64_C(0x4ffff8) : UINT64_C(0x510000);
        ex_valid = 1;
        tick_model();
        falling();
        ex_valid = 0;
        eval();
        CHECK(result_valid && outcome == 0 && !resolve_valid &&
              !physical_valid);
        tick_model();
        falling();
      }
      fetch_address = UINT64_C(0x400128) + ((first * 4096) & low_mask(64));
      fetch_valid = 1;
      walk_at(fetch_address, UINT64_C(0x80000000000060cb));
      for (int page = 0; page < 16; page++) {
        fetch_address = UINT64_C(0x400ff8) + ((page * 4096) & low_mask(64));
        eval();
        CHECK(fetch_resolution.pdisposition == 0 &&
              fetch_physical ==
                  UINT64_C(0x10ff8) + ((page * 4096) & low_mask(64)) &&
              !physical_valid);
        tick_model();
        falling();
      }
      fetch_address = UINT64_C(0x410000);
      eval();
      CHECK(fetch_resolution.pdisposition == 2);
      fetch_valid = 0;
    }
    // Fence removes both banks' whole-region entries, allowing a new base.
    fence();
    fetch_address = UINT64_C(0x400008);
    eval();
    CHECK(fetch_resolution.pdisposition == 2);
    access = 1;
    offer_wb(UINT64_C(0x500008));
    walk_at(UINT64_C(0x500008), UINT64_C(0x80000000000020cf));
    data_hit(UINT64_C(0x500008), 8);
    fetch_valid = 1;
    walk_at(UINT64_C(0x400008), UINT64_C(0x80000000000020cb));
    CHECK(fetch_resolution.pdisposition == 0 && fetch_physical == 8);
    fetch_valid = 0;
    address = 0x500008;
    ex_valid = 1;
    check_warm_lookup_invalidation(invalidate, tick_model, [&](unsigned expected) {
      eval();
      CHECK(result_valid && outcome == expected);
      CHECK(resolve_valid == speculative_access::issues_lookup(expected));
      if (resolve_valid)
        CHECK(resolve_address == 8);
      CHECK(!physical_valid);
    });
    ex_valid = 0;
    tick_model();
    // Warm permission checks must apply to every subpage, including current U mode.
    fence();
    offer_wb(UINT64_C(0x503008));
    walk_at(UINT64_C(0x503008), UINT64_C(0x8000000000006043));
    data_hit(UINT64_C(0x50f008), UINT64_C(0x1f008));
    data_page_fault(UINT64_C(0x50e008), 2);
    privilege = 0;
    data_page_fault(UINT64_C(0x50d008));
    privilege = 1;
    // Missing A, missing D, reserved low PPN, and upper-level N fault, not fill.
    for (int scenario = 0; scenario < 4; scenario++) {
      std::uint64_t leaf;
      fence();
      access = scenario == 1 ? 2 : 1;
      leaf = scenario == 0   ? UINT64_C(0x800000000000608f)
             : scenario == 1 ? UINT64_C(0x800000000000604f)
             : scenario == 2 ? UINT64_C(0x80000000000064cf)
                             : UINT64_C(0x80000000000060cf);
      offer_wb(UINT64_C(0x507128));
      walk_at(UINT64_C(0x507128), leaf, scenario == 3 ? 1 : 0);
      data_page_fault(UINT64_C(0x507128), scenario == 1 ? 2 : 1);
    }
    fence();
    fetch_address = UINT64_C(0x40f008);
    fetch_valid = 1;
    walk_at(fetch_address,
            UINT64_C(0x8000000000006043)); // Readable but not executable.
    CHECK(fetch_resolution.pdisposition == 1 && fetch_resolution.pcause == 12 &&
          fetch_resolution.pvalue == UINT64_C(0x40f008) && !physical_valid);
    fetch_valid = 0;
    // PBMTE is part of translation context. NC/IO stay off the speculative
    // cache path, but retain their selector and exact address through WB.
    for (int kind = 1; kind <= 2; kind++) {
      fence();
      access = 1;
      pbmte = 1;
      offer_wb(UINT64_C(0x500008));
      walk_data((((kind)&low_mask(64)) << 61) | (UINT64_C(21) << 10) |
                UINT64_C(0xc7));
      address = UINT64_C(0x500008);
      ex_valid = 1;
      tick_model();
      falling();
      ex_valid = 0;
      eval();
      CHECK(result_valid && outcome == 0 && !resolve_valid && !physical_valid);
      tick_model();
      falling();
      wb_valid = 1;
      eval();
      CHECK(physical_valid && physical_address == UINT64_C(0x15008) &&
            physical_pbmt == ((kind)&low_mask(2)) && !wb_fault);
      physical_ready = 1;
      tick_model();
      falling();
      wb_valid = 0;
      physical_ready = 0;
      return_data(UINT64_C(0x123456), 1);
      for (int operation = 7; operation <= 9; operation++) {
        access = ((operation)&low_mask(4));
        wb_valid = 1;
        eval();
        CHECK(physical_valid && physical_address == UINT64_C(0x15008) &&
              physical_pbmt == ((kind)&low_mask(2)) && !wb_fault);
        wb_valid = 0;
      }
      access = 1;
      hint(UINT64_C(0x50003f), 2, 0);
      hint(UINT64_C(0x50003f), 3, 0);
      // The same atomic RAM faults in MEM under either translated NC or IO.
      check_speculative_atomics(0x500008, 5);
      access = 1;
      // The conservative split path still refuses non-idempotent/noncacheable beats.
      start_split(UINT64_C(0x500007));
      finish_split(0, UINT64_C(0x500007), 0, 1);
      fetch_address = UINT64_C(0x400008);
      fetch_valid = 1;
      walk_at(fetch_address, (((kind)&low_mask(64)) << 61) |
                                 (UINT64_C(20) << 10) | UINT64_C(0xcb));
      CHECK(fetch_resolution.pdisposition == 0 &&
            fetch_physical == UINT64_C(0x14008) &&
            fetch_pbmt == ((kind)&low_mask(2)));
      fetch_valid = 0;
      hint(UINT64_C(0x400008), 1, 0);
      pbmte = 0;
      address = UINT64_C(0x500008);
      ex_valid = 1;
      tick_model();
      falling();
      ex_valid = 0;
      eval();
      CHECK(result_valid && outcome == 0 && !resolve_valid);
      tick_model();
      falling();
      offer_wb(UINT64_C(0x500008));
      walk_data((((kind)&low_mask(64)) << 61) | (UINT64_C(21) << 10) |
                UINT64_C(0xc7));
      data_page_fault(UINT64_C(0x500008));
    }
    // Reserved leaf encodings and PBMT in a nonleaf must fault, not fill.
    pbmte = 1;
    fence();
    offer_wb(UINT64_C(0x500008));
    walk_data((UINT64_C(3) << 61) | (UINT64_C(21) << 10) | UINT64_C(0xc7));
    data_page_fault(UINT64_C(0x500008));
    fence();
    offer_wb(UINT64_C(0x500008));
    reply(UINT64_C(0x10000), (UINT64_C(1) << 61) | (UINT64_C(17) << 10) | 1);
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    data_page_fault(UINT64_C(0x500008));
    // PBMT and Svnapot coexist in a single mapping; permissions remain unchanged.
    fence();
    offer_wb(UINT64_C(0x507008));
    walk_at(UINT64_C(0x507008), UINT64_C(0xa000000000006043));
    address = UINT64_C(0x50f008);
    wb_valid = 1;
    eval();
    CHECK(physical_valid && physical_address == UINT64_C(0x1f008) &&
          physical_pbmt == 1);
    wb_valid = 0;
    data_page_fault(UINT64_C(0x50f008), 2);
    // Bare translation ignores any stale page attributes and returns PMA.
    privilege = 3;
    access = 1;
    address = 8;
    wb_valid = 1;
    eval();
    CHECK(physical_valid && physical_address == 8 && physical_pbmt == 0);
    wb_valid = 0;
    // Guest Bare with G-stage Sv39x4 uses the same TLB/walker, including HLVX X permissions.
    pbmte = 0;
    satp = 0;
    privilege = 1;
    access = 1;
    guest_state = {};
    guest_state.pvirtualized = 1;
    guest_state.phgatp = UINT64_C(0x8000000000000010);
    check_queued_guest_root();
    // Both physical pages have the same low bits as the device above 4 GiB.
    // Only the real device can leave WB; neither translation permits a prefetch.
    constexpr uint64_t mmio = UINT64_C(0x100002000);
    for (bool outside : {false, true}) {
      fence();
      offer_wb(0x16008);
      reply(0x10000, (17u << 10) | 1);
      reply(0x11000, (18u << 10) | 1);
      const auto hpa = outside ? (mmio | (UINT64_C(1) << 54)) : mmio;
      reply(0x120b0, ((hpa >> 12) << 10) | 0xd7);
      for (unsigned i = 0; i < 5; ++i) tick_model();
      wb_valid = 1; eval();
      if (outside) {
        CHECK(wb_fault && !physical_valid && wb_fault_bits.pcause == 5 && wb_fault_bits.pvalue == 0x16008);
      } else {
        CHECK(!wb_fault && physical_valid && physical_address == mmio + 8);
      }
      wb_valid = 0;
      hint(0x16008, 2, false);
    }
    fence();
    offer_wb(UINT64_C(0x16008));
    reply(UINT64_C(0x10000), (UINT64_C(17) << 10) | 1);
    reply(UINT64_C(0x11000), (UINT64_C(18) << 10) | 1);
    reply(UINT64_C(0x120b0), (UINT64_C(23) << 10) | UINT64_C(0xd7));
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    address = UINT64_C(0x16008);
    wb_valid = 1;
    eval();
    CHECK(physical_valid && physical_address == UINT64_C(0x17008) && !wb_fault);
    wb_valid = 0;
    // VS Bare, G Sv39x4: the two resident GPAs differ only in bit 40.
    // They select different 16 KiB root slots and map to different RAM pages.
    constexpr auto gpa40 = (UINT64_C(1) << 40) | 0x16008;
    offer_wb(gpa40);
    reply(0x12000, (17u << 10) | 1);
    reply(0x11000, (18u << 10) | 1);
    reply(0x120b0, (24u << 10) | 0xd7);
    for (unsigned i = 0; i < 5; ++i) tick_model();
    hint(gpa40, 2, true, 0x18000);
    hint(0x16008, 2, true, 0x17000);
    hint(gpa40 | (UINT64_C(1) << 41), 2, false);
    // MEM certification captures the composed G-stage result without owning the window.
    crossing_probe(0x16ff8, false, 23, 0, false); // VS Bare, second G-stage entry cold
    vector_fast_in.prequest = {1, {0x16000, 0x1600f, 0}};
    eval();
    CHECK(vector_fast_out.presponse.pvalid);
    CHECK(vector_fast_out.presponse.pbits.pppn == 23);
    CHECK(vector_fast_out.presponse.pbits.pvirtualized);
    vector_fast_in.pcandidate = vector_fast_out.presponse.pbits;
    vector_fast_in.prequest.pvalid = 0;
    eval();
    CHECK(vector_fast_out.pcandidate_ucurrent && vector_precheck_out.prequest.pready);
    guest_state.phgatp += 1;
    eval();
    CHECK(!vector_fast_out.pcandidate_ucurrent);
    guest_state.phgatp -= 1;

    // Vector fallback certification in VS pins the same G-stage result, not the GPA.
    vector_precheck_in.prequest = {1, {0x16000, 0x1600f, 0}};
    vector_precheck_in.presponse.pready = 0;
    eval();
    CHECK(vector_precheck_out.prequest.pready);
    tick_model();
    vector_precheck_in.prequest.pvalid = 0;
    vector_precheck_in.prequest.pbits = {UINT64_C(0x600000), UINT64_C(0x600007), 1};
    for (unsigned wait = 0; !vector_precheck_out.presponse.pvalid && wait < 40; ++wait)
      tick_model();
    CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits);
    vector_precheck_in.presponse.pready = 1;
    tick_model();
    vector_precheck_in.presponse.pready = 0;
    vector_access = 1;
    data_hit(0x16008, 0x17008);
    vector_access = 0;
    vector_precheck_in.prelease.pvalid = 1;
    tick_model();
    vector_precheck_in.prelease.pvalid = 0;
    guest_state.pvirtualized = 0;
    guest_state.phstatus = UINT64_C(0x100);
    guest_access = 2;
    offer_wb(UINT64_C(0x16008));
    // Cached permissions reject HLVX without repeating the successful data walk.
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    wb_valid = 1;
    eval();
    CHECK(wb_fault && wb_fault_bits.pcause == 21 &&
          wb_fault_bits.pvalue == UINT64_C(0x16008) &&
          (wb_fault_bits.pguest.pguest_uvirtual_uaddress &&
           wb_fault_bits.pguest.pguest_uphysical_uaddress == 90120 &&
           wb_fault_bits.pguest.paccess == 0));
    wb_valid = 0;
    // A resident G-stage denial reaches MEM as PageFault with the same guest provenance.
    ex_valid = 1;
    tick_model();
    falling();
    ex_valid = 0;
    eval();
    CHECK(result_valid && outcome == 4 && !resolve_valid && !physical_valid &&
          lookup_guest.ppage_ufault && lookup_guest.pdetails.pguest_uvirtual_uaddress &&
          lookup_guest.pdetails.pguest_uphysical_uaddress == 90120 &&
          lookup_guest.pdetails.paccess == 0);
    // Implicit VS PTE reads themselves undergo G translation and retain their GPA.
    guest_access = 0;
    guest_state.pvirtualized = 1;
    guest_state.pvsatp = UINT64_C(0x8000000000000020);
    fence();
    offer_wb(UINT64_C(0x500008));
    reply(UINT64_C(0x10000), 0);
    for (unsigned repeat_index = 0; repeat_index < (5); ++repeat_index)
      tick_model();
    falling();
    wb_valid = 1;
    eval();
    CHECK(wb_fault && wb_fault_bits.pcause == 21 &&
          wb_fault_bits.pvalue == UINT64_C(0x500008) &&
          (wb_fault_bits.pguest.pguest_uvirtual_uaddress &&
           wb_fault_bits.pguest.pguest_uphysical_uaddress == 131072 &&
           wb_fault_bits.pguest.paccess == 1));
    wb_valid = 0;
    guest_state = {};
    guest_state.phstatus = UINT64_C(0x100);
    guest_access = 2;
    guest_state.pvirtualized = 1;
    fence();
    check_guest_bare_prefetch([] { CHECK(!physical_valid && !wb_fault && !completed); });
    guest_state.pvirtualized = 0;
    // HLVX also requires executable PMA even with both translation stages Bare.
    fence();
    address = UINT64_C(0x2300);
    wb_valid = 1;
    eval();
    CHECK(wb_fault && !physical_valid && wb_fault_bits.pcause == 5 &&
          wb_fault_bits.pvalue == UINT64_C(0x2300));
    guest_access = 1;
    eval();
    CHECK(physical_valid && !wb_fault);
    wb_valid = 0;
    // The split owner retains HLVX after its live input changes. This RAM is
    // readable and allocatable, so execute permission alone denies the fragment.
    guest_access = 2;
    start_split(0x2503, 1, 2);
    guest_access = 0;
    address = 0x15008;
    finish_split(0, 0x2503, false, true);
    guest_state = {};
    satp = 0;
    guest_state.phstatus = 0x100;
    fence();
    check_committed_hlvx([](unsigned addr, unsigned width, bool permitted) {
      address = addr;
      access = speculative_access::load;
      guest_access = speculative_access::hlvx;
      request_width = width;
      wb_valid = 1;
      for (unsigned ready : {0u, 1u}) {
        physical_ready = ready;
        eval();
        CHECK(physical_valid == permitted && wb_fault == !permitted);
        CHECK(wb_ready == (permitted && ready));
        if (permitted) {
          CHECK(physical_address == addr);
        } else {
          CHECK(wb_fault_bits.pcause == 5 && wb_fault_bits.pvalue == addr);
        }
        if (permitted)
          tick_model();
      }
      wb_valid = 0;
      eval();
      CHECK(!physical_valid && !wb_fault);
      if (permitted)
        return_data(0xabcd, true);
    });
    physical_ready = 0;
    request_width = 3;
    const auto probe = [](unsigned addr, unsigned op, unsigned mode, unsigned expected) {
      address = addr;
      access = op;
      guest_access = mode;
      lookup_outcome = op == speculative_access::store ? speculative_access::store_hit : speculative_access::load_hit;
      ex_valid = 1;
      eval();
      CHECK(index_valid && index_address == (addr & ~7u) && !result_valid);
      tick_model();
      ex_valid = 0;
      eval();
      CHECK(result_valid && outcome == expected && resolve_valid == speculative_access::issues_lookup(expected));
      CHECK(!physical_valid && !lookup_guest.ppage_ufault);
      tick_model();
    };
    check_speculative_data_permissions(probe);
    check_ordered_io_replay(ordered_busy, probe);
    lookup_outcome = 1;
    guest_access = 0;
    guest_state = {};
    // Admission probes two distinct pages through the ordinary DTLB/walker.
    // Once certified, vector attempts use the pinned mappings without another walk.
    satp = UINT64_C(0x8000000000000010);
    constexpr std::uint64_t high_ram_ppn = UINT64_C(1) << 20; // The mapped page at 4 GiB.
    constexpr std::uint64_t alias_ppn = (UINT64_C(1) << 32) | 22; // Same low bits as PA 0x16000.
    for (bool bad_second : {false, true}) {
      fence();
      start_window(0x500ff8, 0x501007);
      walk_at(0x500ff8, ((bad_second ? high_ram_ppn : alias_ppn) << 10) | 0xcf);
      if (bad_second)
        walk_at(0x501007, (alias_ppn << 10) | 0xcf);
      accept_window(false);
      if (bad_second) {
        // First translation is high cacheable RAM; the second PA aliases
        // low RAM only if the checker narrows it before checking PMA.
        crossing_probe(0x500ff8, false, high_ram_ppn, 0, false);
      }
      release_window();
    }
    // A single 2 MiB leaf proves both translations, not both PMAs.
    // The last cacheable byte of low RAM is 0x1ffff.
    for (bool inside : {true, false}) {
      fence();
      const std::uint64_t va = inside ? 0x41eff8 : 0x41fff8;
      start_window(va, va + 15);
      walk_at(va, 0xcf, 1);
      accept_window(inside);
      if (inside) {
        vector_access = 1;
        data_hit(va, 0x1eff8);
        data_hit(va + 8, 0x1f000);
        vector_access = 0;
      }
      release_window();
    }
    // The last page of a 64 KiB NAPOT leaf cannot certify the next VA.
    // WB needs the original upper-half VA for the separate PTE mapping to 4 GiB.
    fence();
    constexpr auto upper = UINT64_C(0xffffffc000000000);
    start_window(upper + 0x50fff8, upper + 0x510007);
    walk_at(upper + 0x50fff8, (UINT64_C(1) << 63) | (UINT64_C(0x18) << 10) | 0xcf);
    walk_at(upper + 0x510007, (high_ram_ppn << 10) | 0xcf);
    accept_window(true);
    crossing_probe(upper + 0x50fff8, false, 0x1f, high_ram_ppn, true);
    vector_access = 1;
    data_hit(upper + 0x50fff8, 0x1fff8);
    data_hit(upper + 0x510000, high_ram_ppn << 12);
    vector_access = 0;
    release_window();

    fence();
    start_window(0x500ff8, 0x501007);
    walk_at(0x500ff8, (UINT64_C(22) << 10) | 0xcf);
    walk_at(0x501007, (high_ram_ppn << 10) | 0xcf);
    accept_window(true);
    crossing_probe(0x500ff8, false, 22, high_ram_ppn, true);
    crossing_probe(0x500ff8, true, 22, high_ram_ppn, true);
    vector_fast_in.prequest = {1, {0x501001, 0x501fff, false}};
    eval(); CHECK(vector_fast_out.presponse.pvalid && !vector_fast_out.pneeds_ulast);
    CHECK(vector_fast_out.presponse.pbits.pppn == high_ram_ppn &&
          vector_fast_out.presponse.pbits.plast_uppn == high_ram_ppn);
    vector_fast_in.prequest.pvalid = 0;
    // Replace all eight DTLB entries while the vector window owns both pages.
    for (unsigned page = 0; page < 8; ++page) {
      const unsigned va = 0x700000 + page * 4096;
      offer_wb(va);
      walk_at(va, (UINT64_C(22) << 10) | 0xcf);
    }
    probe(0x500ff8, speculative_access::load, speculative_access::normal, speculative_access::slow);
    vector_access = 1;
    data_hit(0x500ff8, 0x16ff8);
    data_hit(0x501000, high_ram_ppn << 12);
    vector_access = 0;
    release_window();
    // A rejected page proof is a fallback decision, not a speculative trap.
    fence();
    start_window(0x600000, 0x600007);
    walk_at(0x600000, 0);
    accept_window(false);
    release_window();
    // Exact element translation reuses the failed walk with the same context.
    element_translation_in.prequest = {1,{0x600000,0x600000,0}};
    eval();
    CHECK(element_translation_out.prequest.pready && !element_translation_out.presponse.pvalid);
    tick_model();
    element_translation_in.prequest = {0, {0x700000, 0x700000, 1}};
    eval(); CHECK(element_translation_out.presponse.pvalid && element_translation_out.presponse.pbits.pservice == 3);
    CHECK(element_translation_out.presponse.pbits.pcause == 13 && !physical_valid);
    tick_model();
    eval();
    CHECK(!element_translation_out.presponse.pvalid);
    // Cold speculative certification never allocates a page walk or a fallback window.
    fence();
    vector_fast_in.prequest = {1, {0x500008, 0x50000f, 0}};
    for (unsigned wait = 0; wait < 5; ++wait) {
      eval();
      CHECK(!vector_fast_out.presponse.pvalid && !physical_valid);
      tick_model();
    }
    vector_fast_in.prequest.pvalid = 0;
    offer_wb(0x500008);
    walk_at(0x500008, (UINT64_C(22) << 10) | 0xcf);
    vector_fast_in.prequest.pvalid = 1;
    crossing_probe(0x500ff8, false, 22, 0, false);
    vector_fast_in.prequest = {1, {0x500008, 0x50000f, 0}};
    eval();
    CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.presponse.pbits.pppn == 22);
    // Data hints share only the optional probe and must drop, not use its PPN.
    hint(0x50003f, 2, false);
    eval();
    CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.presponse.pbits.pppn == 22);
    vector_fast_in.pcandidate = vector_fast_out.presponse.pbits;
    vector_fast_in.prequest.pvalid = 0;
    eval();
    CHECK(vector_fast_out.pcandidate_ucurrent && vector_precheck_out.prequest.pready);
    satp += 1;
    eval();
    CHECK(!vector_fast_out.pcandidate_ucurrent);
    satp -= 1;

    // Independent certification survives WB/MEM demand for a different mapping.
    offer_wb(0x600008);
    walk_at(0x600008, (UINT64_C(23) << 10) | 0xcf);
    vector_fast_in.prequest.pvalid = 1;
    address = 0x600008;
    wb_valid = 1;
    eval();
    CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.presponse.pbits.pppn == 22 &&
          physical_valid && physical_address == 0x17008);
    wb_valid = 0;
    ex_valid = 1;
    tick_model();
    ex_valid = 0;
    eval();
    CHECK(vector_fast_out.presponse.pvalid && vector_fast_out.presponse.pbits.pppn == 22 &&
          resolve_valid && resolve_address == 0x17008);
    tick_model();
    eval();
    CHECK(vector_fast_out.presponse.pvalid);
    vector_fast_in.prequest.pvalid = 0;

    // Reproduce ordered WB's feedback topology against the real MMU: a blocked
    // older scalar request must not admit its younger page check. Both may
    // transfer once scalar service is ready, without probing on that same edge.
    ordered_precheck = 1;
    address = 0x600008;
    wb_valid = 1;
    physical_ready = 0;
    vector_precheck_in.prequest = {1, {0x500008, 0x50000f, 0}};
    for (unsigned wait = 0; wait < 3; ++wait) {
      eval();
      CHECK(physical_valid && !wb_ready && !vector_precheck_out.prequest.pready &&
            !vector_precheck_out.presponse.pvalid);
      tick_model();
    }
    physical_ready = 1;
    eval();
    CHECK(wb_ready && vector_precheck_out.prequest.pready);
    tick_model();
    eval();
    CHECK(!vector_precheck_out.presponse.pvalid);
    ordered_precheck = wb_valid = physical_ready = 0;
    vector_precheck_in.prequest = {};
    return_data(0x1234, true);
    eval();
    CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits);
    vector_precheck_in.presponse.pready = 1;
    tick_model();
    vector_precheck_in.presponse.pready = 0;
    vector_precheck_in.prelease.pvalid = 1;
    tick_model();
    vector_precheck_in.prelease.pvalid = 0;

    // Fallback admission captures a warm range before probing. An older WB
    // demand can hold the probe off without changing its captured address/access.
    vector_precheck_in.prequest = {1, {0x500008, 0x50000f, 0}};
    eval();
    CHECK(vector_precheck_out.prequest.pready && !vector_precheck_out.presponse.pvalid);
    tick_model();
    eval();
    CHECK(!vector_precheck_out.presponse.pvalid);
    vector_precheck_in.prequest = {0, {0x600000, 0x600007, 1}};
    address = 0x600008;
    wb_valid = 1;
    for (unsigned wait = 0; wait < 3; ++wait) {
      eval();
      CHECK(physical_valid && physical_address == 0x17008 &&
            !vector_precheck_out.presponse.pvalid);
      tick_model();
    }
    wb_valid = 0;
    tick_model();
    eval();
    CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits);
    for (unsigned wait = 0; wait < 3; ++wait) {
      tick_model();
      CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits);
    }
    vector_precheck_in.presponse.pready = 1;
    tick_model();
    vector_precheck_in.presponse.pready = 0;
    vector_access = 1;
    data_hit(0x500008, 0x16008);
    vector_access = 0;
    vector_precheck_in.prelease.pvalid = 1;
    tick_model();
    vector_precheck_in.prelease.pvalid = 0;

    // A certificate is self-contained: physical retries do not need its old TLB entry.
    fence();
    eval();
    CHECK(!vector_fast_out.pcandidate_ucurrent);
    vector_access = 1;
    vector_fast_in.ppipeline_uphysical = vector_fast_in.prequest_uphysical = 1;
    data_hit(0x16008, 0x16008);
    vector_fast_in.ppipeline_uphysical = vector_fast_in.prequest_uphysical = 0;
    vector_access = 0;

    // A fallback probe owns translation even if the previous MEM owner was physical.
    vector_precheck_in.prequest = {1, {0x500008, 0x50000f, 0}};
    tick_model();
    vector_precheck_in.prequest.pvalid = 0;
    eval();
    CHECK(!vector_precheck_out.presponse.pvalid);
    walk_at(0x500008, (UINT64_C(22) << 10) | 0xcf);
    CHECK(vector_precheck_out.presponse.pvalid && vector_precheck_out.presponse.pbits);
    vector_precheck_in.presponse.pready = 1;
    tick_model();
    vector_precheck_in.presponse.pready = 0;
    vector_precheck_in.prelease.pvalid = 1;
    tick_model();
    vector_precheck_in.prelease.pvalid = 0;
    fence();

    // Current permissions and memory attributes decide certification, not a cached hit alone.
    offer_wb(0x500008);
    walk_at(0x500008, (UINT64_C(22) << 10) | 0xcf);
    offer_wb(0x501008);
    walk_at(0x501008, (UINT64_C(20) << 10) | 0x43); // only page two is read-only
    crossing_probe(0x500ff8, true, 22, 20, false);
    crossing_probe(0x500ff8, false, 22, 20, true, true);
    offer_wb(0x500008);
    walk_at(0x500008, (UINT64_C(22) << 10) | 0x43); // read-only
    vector_fast_in.prequest = {1, {0x500008, 0x50000f, 1}};
    eval();
    CHECK(!vector_fast_out.presponse.pvalid && !physical_valid);
    vector_fast_in.prequest.pbits.pstore = 0;
    eval();
    CHECK(vector_fast_out.presponse.pvalid);
    vector_fast_in.prequest.pvalid = 0;
    fence();
    pbmte = 1;
    offer_wb(0x500008);
    walk_at(0x500008, (UINT64_C(1) << 61) | (UINT64_C(22) << 10) | 0xcf);
    vector_fast_in.prequest = {1, {0x500008, 0x50000f, 0}};
    eval();
    CHECK(!vector_fast_out.presponse.pvalid && !physical_valid);
    vector_fast_in.prequest.pvalid = 0;

    // Retained failures belong to exact requests, independently on both ports.
    // Seed successful NC translations first so stale mapping fields cannot leak.
    fence();
    fetch_address = 0x400008;
    fetch_valid = 1;
    walk_at(fetch_address, (UINT64_C(1) << 61) | (UINT64_C(20) << 10) | 0xcb);
    CHECK(fetch_resolution.pdisposition == 0 && fetch_pbmt == 1);
    fetch_address = 0x401008;
    walk_at(fetch_address, 0);
    fetch_valid = 0;
    offer_wb(0x501038);
    walk_at(0x501038, 0);
    for (unsigned wait = 0; wait < 8; ++wait) {
      tick_model();
      CHECK(!physical_valid);
    }
    fetch_valid = wb_valid = 1;
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && fetch_resolution.pcause == 12 &&
          fetch_resolution.pvalue == 0x401008 && fetch_physical == 0 && fetch_pbmt == 0);
    CHECK(wb_fault && wb_fault_bits.pcause == 13 && wb_fault_bits.pvalue == 0x501038 &&
          !wb_ready && !physical_valid);
    for (unsigned wait = 0; wait < 3; ++wait) {
      tick_model();
      CHECK(fetch_resolution.pdisposition == 1 && wb_fault && !physical_valid);
    }

    // A new byte address, access class, or context cannot reuse a cached fault.
    // Combinational probes leave the original records live for the next replay.
    fetch_address += 2;
    address += 8;
    eval();
    CHECK(fetch_resolution.pdisposition == 2 && !wb_fault);
    fetch_address -= 2;
    address -= 8;
    access = 2;
    eval();
    CHECK(!wb_fault);
    access = 1;
    for (unsigned context = 0; context < 4; ++context) {
      if (context == 0) satp += 1;
      if (context == 1) pbmte = 0;
      if (context == 2) mstatus = UINT64_C(1) << 19;
      if (context == 3) privilege = 0;
      eval();
      CHECK(fetch_resolution.pdisposition == 2 && !wb_fault && !physical_valid);
      if (context == 0) satp -= 1;
      if (context == 1) pbmte = 1;
      if (context == 2) mstatus = 0;
      if (context == 3) privilege = 1;
      eval();
      CHECK(fetch_resolution.pdisposition == 1 && wb_fault && !physical_valid);
    }
    fetch_valid = wb_valid = 0;

    // A cached translation failure cannot certify a vector range, even when
    // its zero placeholder address lies in ordinary physical RAM.
    vector_precheck_in.prequest = {1, {0x501038, 0x50103f, 0}};
    eval();
    CHECK(vector_precheck_out.prequest.pready);
    tick_model();
    vector_precheck_in.prequest.pvalid = 0;
    for (unsigned wait = 0; !vector_precheck_out.presponse.pvalid && wait < 20; ++wait) {
      tick_model();
      CHECK(!physical_valid);
    }
    CHECK(vector_precheck_out.presponse.pvalid && !vector_precheck_out.presponse.pbits);
    vector_precheck_in.presponse.pready = 1;
    tick_model();
    vector_precheck_in.presponse.pready = 0;
    vector_precheck_in.prelease.pvalid = 1;
    tick_model();
    vector_precheck_in.prelease.pvalid = 0;

    // A successful walk replaces only its own port's fault. The other port
    // still replays its retained failure without another PTE read.
    offer_wb(0x502008);
    walk_at(0x502008, (UINT64_C(23) << 10) | 0xc7);
    data_hit(0x502008, 0x17008);
    address = 0x501038;
    fetch_valid = wb_valid = 1;
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && !wb_fault && !physical_valid);
    fetch_valid = wb_valid = 0;
    fence();
    fetch_valid = wb_valid = 1;
    eval();
    CHECK(fetch_resolution.pdisposition == 2 && !wb_fault && !physical_valid);
    fetch_valid = wb_valid = 0;

    // Failed implicit guest PTE reads retain independent fetch/data provenance.
    pbmte = 0;
    satp = 0;
    guest_state.pvirtualized = 1;
    guest_state.phgatp = UINT64_C(0x8000000000000010);
    guest_state.pvsatp = UINT64_C(0x8000000000000020);
    fetch_address = 0x400008;
    fetch_valid = 1;
    reply(0x10000, 0);
    for (unsigned wait = 0; wait < 5; ++wait) tick_model();
    fetch_valid = 0;
    offer_wb(0x500038);
    reply(0x10000, 0);
    for (unsigned wait = 0; wait < 8; ++wait) tick_model();
    fetch_valid = wb_valid = 1;
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && fetch_resolution.pcause == 20 &&
          fetch_resolution.pvalue == 0x400008 && fetch_pbmt == 0 && fetch_physical == 0);
    CHECK(fetch_resolution.pguest.pguest_uvirtual_uaddress &&
          fetch_resolution.pguest.pguest_uphysical_uaddress == 0x20000 &&
          fetch_resolution.pguest.paccess == 1);
    CHECK(wb_fault && wb_fault_bits.pcause == 21 && wb_fault_bits.pvalue == 0x500038 &&
          wb_fault_bits.pguest.pguest_uvirtual_uaddress &&
          wb_fault_bits.pguest.pguest_uphysical_uaddress == 0x20000 &&
          wb_fault_bits.pguest.paccess == 1 && !physical_valid);
    wb_valid=fetch_valid=0;
    element_translation_in.prequest={1,{0x500038,0x50003b,0}};
    eval(); CHECK(element_translation_out.prequest.pready); tick_model(); element_translation_in.prequest.pvalid=0;
    eval(); auto mapping=element_translation_out.presponse.pbits;
    CHECK(element_translation_out.presponse.pvalid && mapping.pservice==3 && mapping.pcause==21);
    CHECK(mapping.pguest.pguest_uvirtual_uaddress && mapping.pguest.pguest_uphysical_uaddress==0x20000 && mapping.pguest.paccess==1);
    tick_model(); fetch_valid=wb_valid=1;
    guest_state.phgatp += 4;
    eval();
    CHECK(fetch_resolution.pdisposition == 2 && !wb_fault);
    guest_state.phgatp -= 4;
    eval();
    CHECK(fetch_resolution.pdisposition == 1 && wb_fault);
    fetch_valid = wb_valid = 0;

    // A valid G leaf can map the VS root into readable RAM but mark the PTE read NC or IO.
    // The walker must reject the implicit read locally and retain the original guest load VA.
    pbmte = 1;
    for (std::uint64_t pbmt : {1u, 2u}) {
      fence();
      offer_wb(0x500038);
      walk_at(0x20000, (pbmt << 61) | (UINT64_C(23) << 10) | 0xd7);
      wb_valid = 1;
      eval();
      CHECK(wb_fault && wb_fault_bits.pcause == 5 && wb_fault_bits.pvalue == 0x500038 &&
            wb_fault_bits.pguest.pguest_uvirtual_uaddress && !physical_valid);
      wb_valid = 0;
    }
  });
}
