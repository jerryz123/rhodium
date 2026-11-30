// Checks retained guest faults and fetch, prefetch, speculative MEM, and HLVX permissions in the RV5Stage MMU.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include "../../../common/cache/tests/rsim/committed-hlvx.hpp"
#include "../../../common/cache/tests/rsim/speculative-access.hpp"
#include "../../../common/mmu/tests/rsim/guest-bare-prefetch.hpp"

static void check_transient_guest_faults() {
  constexpr auto paged = UINT64_C(8) << 60;
  constexpr auto explicit_gpa = (UINT64_C(1) << 63) | 0x3218;
  constexpr auto va = (UINT64_C(13) << 30) | 0x678;
  constexpr auto root_ppn = UINT64_C(0x4a0) << 18;
  auto &req = data_in.prequest;
  req.pbits.pmemory.paccess = speculative_access::load;
  req.pbits.pmemory.pbyte_umask = 1;
  state.pguest.phgatp = paged;
  walker_memory_in.prequest.pready = 0;

  // Do not retry the owner on a clock edge until the end of the stall.
  // A competing VA is allowed to miss, but cannot replace the held walk.
  const auto check_held = [&](std::uint64_t owner, std::uint64_t gpa, bool implicit, bool access_fault) {
    req.pvalid = 1;
    for (unsigned i = 0; i < 5; ++i) {
      req.pbits.pmemory.paddress = owner;
      eval();
      CHECK(data_out.prequest_ufault == !access_fault && data_out.prequest_uaccess_ufault == access_fault);
      CHECK(request_fault_address == owner && request_guest_fault.ppage_ufault == !access_fault);
      const auto &details = request_guest_fault.pdetails;
      CHECK(details.pguest_uvirtual_uaddress && details.pguest_uphysical_uaddress == gpa && details.paccess == implicit);
      req.pbits.pmemory.paddress = 0x8000 + 8 * i;
      walker_memory_in.presponse.pbits.pdata = UINT64_C(0xfedcba98000000ff) ^ i;
      eval();
      CHECK(!data_out.prequest_ufault && !data_out.prequest_uaccess_ufault);
      CHECK(!walker_memory_out.prequest.pvalid && !core_memory_out.prequest.pvalid);
      tick_model();
    }
    req.pvalid = 0;
  };
  const auto admit = [&](std::uint64_t owner) {
    req.pbits.pmemory.paddress = owner;
    req.pvalid = 1;
    eval();
    CHECK(!data_out.prequest_ufault && !data_out.prequest_uaccess_ufault && !core_memory_out.prequest.pvalid);
    tick_model();
    req.pvalid = 0;
  };

  admit(explicit_gpa); // VS Bare, malformed G-only GPA; no PTE is read.
  for (unsigned i = 0; i < 6; ++i) {
    tick_model();
    CHECK(!walker_memory_out.prequest.pvalid);
  }
  check_held(explicit_gpa, explicit_gpa, false, false);
  req.pbits.pmemory.paddress = explicit_gpa;
  req.pvalid = 1;
  tick_model(); // Consume rather than invalidate.
  req.pvalid = 0;

  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    const auto root = root_ppn + attempt;
    state.pguest.pvsatp = paged | root;
    admit(va);
    for (unsigned i = 0; i < 16 && !walker_memory_out.prequest.pvalid; ++i)
      tick_model();
    CHECK(walker_memory_out.prequest.pvalid && walker_memory_out.prequest.pbits.pmemory.paddress == 0x2500);
    if (!attempt) {
      walker_memory_in.prequest.pready = 1;
      tick_model();
      walker_memory_in.prequest.pready = 0;
      walker_memory_in.presponse.pvalid = 1;
      walker_memory_in.presponse.pbits.pdata = 0; // Invalid G PTE.
      tick_model();
      walker_memory_in.presponse.pvalid = 0;
    } else {
      walker_memory_in.prequest_uaccess_ufault = 1; // PTE access fault, not a guest page fault.
      tick_model();
      walker_memory_in.prequest_uaccess_ufault = 0;
    }
    tick_model(); // Transfer completion; the walker returns to Idle.
    check_held(va, (root << 12) + 13 * 8, true, attempt != 0);
    invalidate_all = 1;
    tick_model();
    invalidate_all = 0;
    tick_model(); // Release the registered walker cancellation.
  }
  state.pguest.pvsatp = 0;
  state.pguest.phgatp = 0;
}

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    state.pprivilege = 1;
    state.pguest.pvirtualized = 1;
    tick_model();
    check_transient_guest_faults();
    check_guest_bare_prefetch([] {
      CHECK(!walker_memory_out.prequest.pvalid && !core_memory_out.prequest.pvalid &&
            !data_out.prequest_ufault && !data_out.prequest_uaccess_ufault);
    });
    // With VS Bare and an Sv39x4 root at zero, GPA bit 40 selects the
    // upper root slot at 0x2500. Only that GPA has a resident translation.
    constexpr auto gpa = (UINT64_C(0x4a0) << 30) | 0x2508;
    state.pguest.phgatp = UINT64_C(8) << 60;
    auto &demand = data_in.prequest;
    demand.pbits.pmemory.paccess = speculative_access::load;
    demand.pbits.pmemory.paddress = gpa;
    demand.pbits.pmemory.pbyte_umask = 1;
    demand.pvalid = 1;
    tick_model();
    demand.pvalid = 0;
    for (unsigned cycle = 0; cycle < 8 && !walker_memory_out.prequest.pvalid; ++cycle)
      tick_model();
    CHECK(walker_memory_out.prequest.pvalid && walker_memory_out.prequest.pbits.pmemory.paddress == 0x2500);
    walker_memory_in.prequest.pready = 1;
    tick_model();
    walker_memory_in.presponse.pvalid = 1;
    walker_memory_in.presponse.pbits.pdata = 0xd7; // G-stage RW, U, A/D, base PPN zero.
    tick_model();
    walker_memory_in.presponse.pvalid = 0;
    tick_model();
    for (auto address : {gpa, gpa ^ (UINT64_C(1) << 40), gpa | (UINT64_C(1) << 41)}) {
      prefetch_in = {1, {address, 2}};
      tick_model();
      prefetch_in = {};
      tick_model();
      CHECK(physical_prefetch_out.pvalid == (address == gpa));
      if (physical_prefetch_out.pvalid)
        CHECK(physical_prefetch_out.pbits.paddress == 0x2500 && physical_prefetch_out.pbits.poperation == 2);
      CHECK(!walker_memory_out.prequest.pvalid && !core_memory_out.prequest.pvalid);
    }
    state.pguest.phgatp = 0;
    state.pguest.pvirtualized = 0;
    // One executable word at 0x2a00; only two bytes are mapped at 0x2900.
    instruction_lookup_in.pready = 1;
    for (unsigned address : {0x2a00u, 0x2900u}) {
      const bool permitted = address == 0x2a00;
      instruction_in.prequest.pvalid = 1;
      instruction_in.prequest.pbits.paddress = address;
      eval();
      CHECK(instruction_out.prequest.pready);
      tick_model();
      instruction_in.prequest.pvalid = 0;
      eval();
      CHECK(instruction_memory_out.prequest.pvalid == permitted);
      if (permitted)
        CHECK(instruction_memory_out.prequest.pbits.paddress == address &&
              !instruction_memory_out.prequest.pbits.pcacheable && !instruction_memory_out.prequest.pbits.pdevice);
      tick_model();
      instruction_memory_in.presponse.pvalid = permitted;
      eval();
      CHECK(instruction_out.presponse.pvalid && !instruction_out.presponse.pbits.preplay &&
            !instruction_out.presponse.pbits.presponse.ppage_ufault &&
            instruction_out.presponse.pbits.presponse.paccess_ufault == !permitted);
      tick_model();
      instruction_memory_in.presponse.pvalid = 0;
    }
    state.pguest.phstatus = 0x100;
    check_committed_hlvx([](unsigned addr, unsigned width, bool permitted) {
      auto &req = data_in.prequest;
      req.pbits.ptranslation = speculative_access::hlvx;
      req.pbits.pmemory.paccess = speculative_access::load;
      req.pbits.pmemory.pwidth = width;
      req.pbits.pmemory.punsigned = 1;
      req.pbits.pmemory.pbyte_umask = (1u << (1u << width)) - 1;
      req.pbits.pmemory.paddress = addr;
      req.pvalid = 1;
      for (unsigned ready : {0u, 1u}) {
        core_memory_in.prequest.pready = ready;
        eval();
        CHECK(!data_out.prequest_ufault && data_out.prequest_uaccess_ufault == !permitted);
        CHECK(core_memory_out.prequest.pvalid == permitted && !walker_memory_out.prequest.pvalid);
        if (permitted) {
          CHECK(core_memory_out.prequest.pbits.pmemory.paddress == addr && data_out.prequest.pready == ready);
        } else {
          CHECK(request_fault_address == addr);
        }
        if (permitted)
          tick_model();
      }
      req.pvalid = 0;
      eval();
      CHECK(!data_out.prequest_uaccess_ufault && !core_memory_out.prequest.pvalid);
    });
    const auto probe = [](unsigned addr, unsigned op, unsigned mode, unsigned expected) {
      auto &req = pipeline_in.prequest;
      req.pbits.pmemory.paddress = addr;
      req.pbits.pmemory.paccess = op;
      req.pbits.pmemory.pwidth = 3;
      req.pbits.pmemory.pbyte_umask = 0xff;
      req.pbits.ptranslation = mode;
      req.pvalid = 1;
      eval();
      CHECK(pipeline_lookup_out.pvalid && pipeline_lookup_out.pbits.paddress == addr &&
            !pipeline_out.presponse.pvalid);
      tick_model();
      req.pvalid = 0;
      eval();
      CHECK(pipeline_memory_out.prequest.pvalid == speculative_access::issues_lookup(expected));
      pipeline_memory_in.presponse.pvalid = pipeline_memory_out.prequest.pvalid;
      pipeline_memory_in.presponse.pbits.poutcome = op == speculative_access::store ? speculative_access::store_hit : speculative_access::load_hit;
      eval();
      CHECK(pipeline_out.presponse.pvalid && pipeline_out.presponse.pbits.poutcome == expected);
      CHECK(!core_memory_out.prequest.pvalid && !walker_memory_out.prequest.pvalid &&
            !pipeline_guest_fault.ppage_ufault);
      tick_model();
      pipeline_memory_in.presponse.pvalid = 0;
    };
    check_speculative_data_permissions(probe);
    check_ordered_io_replay(ordered_busy, probe);
  });
}
