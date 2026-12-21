// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "test.hpp"
#include "fetch-fault.hpp"
#include <initializer_list>

template<class Stage>
void check_fetch_fault_group(std::initializer_list<const Stage *> stages) {
  enum class Older { Nop, Jump, LoadFault, LoadReplay };
  constexpr std::uint64_t fetch_pc = 0xffffffff80001ffe;
  constexpr std::uint64_t fetch_gpa = 0x8000000000001000;
  constexpr std::uint64_t data_gpa = 0x8080000000002abc;
  const unsigned width = stages.size();

  auto read_csr = [](unsigned csr) {
    instructions_in = {};
    instructions_in.pvalid = instructions_in.pbits.pcount = 1;
    auto &entry = instructions_in.pbits.pentries[0];
    entry.ppc = 0x400;
    entry.psequential_upc = 0x404;
    entry.pinstruction = entry.praw_uinstruction = (csr << 20) | 0x2573; // csrr x10
    for (unsigned wait = 0;; ++wait) {
      CHECK(wait < 40);
      eval();
      CHECK(!redirect_out.pvalid);
      const bool accepted = instructions_in.pvalid && instructions_out.pready;
      const auto result = retired_0_out;
      tick_model();
      if (accepted) instructions_in.pvalid = 0;
      if (result.pvalid) {
        CHECK(result.pbits.pwrite && result.pbits.prd == 10);
        return result.pbits.pdata;
      }
    }
  };

  auto check_group = [&](Older older, bool delay) {
    for (unsigned owner = older == Older::Nop ? 0 : 1; owner < width; ++owner) {
      dut.inputs = {};
      reset = 1;
      memory_in.pdrained = 1;
      eval(); tick_model(); tick_model();
      reset = 0;
      const auto first_pc = fetch_pc - 4 * owner;
      const bool load = older == Older::LoadFault || older == Older::LoadReplay;
      const bool implicit = owner != 0;
      instructions_in.pvalid = 1;
      instructions_in.pbits.pcount = width;
      for (unsigned i = 0; i < width; ++i) {
        auto &entry = instructions_in.pbits.pentries[i];
        entry.ppc = first_pc + 4 * i;
        entry.psequential_upc = entry.ppc + 4;
        entry.pinstruction = entry.praw_uinstruction = 0x13;
        if (!i && load) entry.pinstruction = entry.praw_uinstruction = 0x10003583; // ld x11,256(x0)
        if (!i && older == Older::Jump) entry.pinstruction = entry.praw_uinstruction = 0x0400006f;
        // Stale store bits must not select the older ALU's store-data bypass over the GPA.
        if (delay && older == Older::Nop && owner == 1) {
          if (!i) entry.pinstruction = entry.praw_uinstruction = 0x00004633; // xor x12,x0,x0
          if (i == owner) entry.pinstruction = entry.praw_uinstruction = 0x00c03023; // sd x12,0(x0)
        }
        if (i >= owner) {
          // A younger fault can become RR's next candidate while the first is in EX.
          entry.pfault.pvalid = 1;
          entry.pfault.pcause = 20;
          entry.pfault.pcontinuation = i == owner;
          set_fetch_guest(entry.pfault, true, i == owner ? fetch_gpa : 0x4000, implicit);
        }
      }

      bool saw_group = false, redirected = false;
      unsigned retired_prefix = 0, blocked = 0;
      for (unsigned cycle = 0; cycle < 20; ++cycle) {
        // Force WB to retain the winning trap after its pipeline lane is gone.
        const bool stalling = delay && saw_group && blocked < 5;
        memory_in.pdrained = !stalling;
        if (stalling) ++blocked;
        eval();
        if (stalling) CHECK(!redirect_out.pvalid);
        CHECK(!pipeline_out.pcommit && !memory_out.prequest.pvalid);
        const bool accepted = instructions_in.pvalid && instructions_out.pready;
        const bool lookup = pipeline_out.prequest.pvalid;
        if (!saw_group && memory_stage_0_out.pvalid) {
          CHECK(memory_stage_0_out.pbits.ppc == first_pc);
          unsigned lane = 0;
          for (const auto *stage : stages) {
            CHECK(bool(stage->pvalid) == (lane <= owner));
            const auto &fault = stage->pbits.pfault;
            if (lane == owner) {
              CHECK(stage->pbits.ppc == fetch_pc && fault.pvalid && fault.pcontinuation && fault.pcause == 20);
              CHECK(fetch_guest_is(fault, true, fetch_gpa, implicit));
            } else if (lane < owner) {
              CHECK(!fault.pvalid && fetch_guest_is(fault, false, 0, 0));
            }
            ++lane;
          }
          CHECK(bool(pipeline_in.presponse.pvalid) == load);
          saw_group = true;
        }
        retired_prefix += retired_count;
        if (redirect_out.pvalid) {
          CHECK(!redirected && saw_group);
          redirected = true;
          const auto &r = redirect_out.pbits;
          CHECK(r.ppc == (older == Older::Nop ? fetch_pc : first_pc));
          if (older == Older::Jump) {
            CHECK(r.presolution.pdisposition == 0 && r.ptarget == first_pc + 64);
          } else if (older == Older::LoadReplay) {
            CHECK(r.presolution.pdisposition == 2 && r.ptarget == first_pc);
          } else {
            CHECK(r.presolution.pdisposition == 1 && r.ptrap_ucause == (load ? 21 : 20));
            CHECK(r.presolution.pvalue == (load ? 0x100 : fetch_pc + 2));
          }
        }
        tick_model();
        if (accepted) instructions_in = {};
        pipeline_in.presponse = {};
        pipeline_in.presponse.pbits.pguest.pdetails.pguest_uphysical_uaddress = 0xdead0000;
        if (lookup) {
          CHECK(load);
          pipeline_in.presponse.pvalid = 1;
          pipeline_in.presponse.pbits.poutcome = older == Older::LoadReplay ? 3 : 4;
          pipeline_in.presponse.pbits.pguest = {1, {1, data_gpa, 0}};
        }
      }
      // A lane-zero jump kills the middle instruction as well as the fault.
      const unsigned expected_prefix = older == Older::Jump ? 1 : load ? 0 : owner;
      CHECK(redirected && retired_prefix == expected_prefix);
      CHECK(blocked == (delay ? 5u : 0u));
      const auto gpa = older == Older::Nop ? fetch_gpa : older == Older::LoadFault ? data_gpa : 0;
      CHECK(read_csr(0x34b) == (gpa >> 2)); // mtval2
      CHECK(read_csr(0x34a) == (older == Older::Nop && implicit ? 0x3000 : 0)); // mtinst
    }
  };
  for (bool delay : {false, true}) {
    check_group(Older::Nop, delay);
    check_group(Older::LoadFault, delay);
  }
  check_group(Older::Jump, false);
  check_group(Older::LoadReplay, false);

  // Stall an entire packet on a slow load. Its return frees the dependent
  // prefix but reserves the final lane, moving the fault to lane zero.
  dut.inputs = {};
  reset = 1;
  memory_in.pdrained = memory_in.prequest.pready = 1;
  eval(); tick_model(); tick_model();
  reset = 0;
  instructions_in.pvalid = instructions_in.pbits.pcount = 1;
  auto &load = instructions_in.pbits.pentries[0];
  load.ppc = 0x600;
  load.psequential_upc = 0x604;
  load.pinstruction = load.praw_uinstruction = 0x10003583; // ld x11,256(x0)
  for (unsigned wait = 0;; ++wait) {
    eval();
    CHECK(wait < 20 && !redirect_out.pvalid);
    const bool accepted = instructions_in.pvalid && instructions_out.pready;
    const bool lookup = pipeline_out.prequest.pvalid;
    const bool sent = memory_out.prequest.pvalid;
    if (sent) memory_in.presponse.pbits.pcontext = memory_out.prequest.pbits.pmemory.pcontext;
    tick_model();
    if (accepted) instructions_in = {};
    pipeline_in.presponse.pvalid = lookup; // Slow
    if (sent) break;
  }
  memory_in.pdrained = 0;
  instructions_in.pvalid = 1;
  instructions_in.pbits.pcount = width;
  for (unsigned i = 0; i < width; ++i) {
    auto &entry = instructions_in.pbits.pentries[i];
    entry.ppc = fetch_pc - 4 * (width - 1 - i);
    entry.psequential_upc = entry.ppc + 4;
    entry.pinstruction = entry.praw_uinstruction = i ? 0x13 : 0x40b00633; // sub x12,x0,x11
    if (i == width - 1) {
      entry.pinstruction = entry.praw_uinstruction = 0x00c03023; // stale sd x12,0(x0)
      entry.pfault.pvalid = entry.pfault.pcontinuation = 1;
      entry.pfault.pcause = 20;
      set_fetch_guest(entry.pfault, true, fetch_gpa, 1);
    }
  }
  eval();
  CHECK(instructions_out.pready);
  tick_model();
  instructions_in = {};
  for (unsigned i = 0; i < 4; ++i) {
    eval();
    CHECK(!issued && !redirect_out.pvalid);
    tick_model();
  }
  constexpr std::uint64_t returned = 0x123456789abcdef0;
  memory_in.presponse.pvalid = 1;
  memory_in.presponse.pbits.pdata = returned;
  eval();
  CHECK(memory_out.presponse.pready && issued == width - 1);
  tick_model();
  memory_in.presponse = {};
  memory_in.pdrained = 1;
  bool saw_fault = false, saw_return = false, saw_sub = false;
  for (unsigned wait = 0;; ++wait) {
    eval();
    CHECK(wait < 20 && !pipeline_out.prequest.pvalid && !memory_out.prequest.pvalid);
    if (!wait) CHECK(issued == 1);
    if (memory_stage_0_out.pvalid && memory_stage_0_out.pbits.pfault.pvalid) {
      CHECK(!saw_fault && memory_stage_0_out.pbits.ppc == fetch_pc);
      CHECK(fetch_guest_is(memory_stage_0_out.pbits.pfault, true, fetch_gpa, 1));
      saw_fault = true;
    }
    if (completed_out.pvalid) {
      CHECK(!saw_return && completed_out.pbits.prd == 11 && completed_out.pbits.pdata == returned);
      saw_return = true;
    }
    if (retired_0_out.pvalid) {
      CHECK(!saw_sub && retired_0_out.pbits.prd == 12 && retired_0_out.pbits.pdata == -returned);
      saw_sub = true;
    }
    if (redirect_out.pvalid) {
      CHECK(saw_fault && saw_return && saw_sub);
      CHECK(redirect_out.pbits.ppc == fetch_pc && redirect_out.pbits.ptrap_ucause == 20);
      CHECK(redirect_out.pbits.presolution.pvalue == fetch_pc + 2);
      tick_model();
      break;
    }
    tick_model();
  }
  CHECK(read_csr(0x34b) == (fetch_gpa >> 2));
  CHECK(read_csr(0x34a) == 0x3000);

  // The youngest lane carries a VA through WB, then acquires a different
  // faulting VA and GPA from the retained split service, not the MEM lookup.
  dut.inputs = {};
  reset = 1;
  memory_in.pdrained = 1;
  eval(); tick_model(); tick_model();
  reset = 0;
  instructions_in.pvalid = 1;
  instructions_in.pbits.pcount = width;
  for (unsigned i = 0; i < width; ++i) {
    auto &entry = instructions_in.pbits.pentries[i];
    entry.ppc = 0x800 + 4 * i;
    entry.psequential_upc = entry.ppc + 4;
    // ld x11,-3(x0) crosses the XLEN wrap boundary.
    entry.pinstruction = entry.praw_uinstruction = i + 1 == width ? 0xffd03583 : 0x13;
  }
  unsigned stalled = 0, retired = 0;
  for (unsigned cycle = 0;; ++cycle) {
    CHECK(cycle < 30);
    split_in.prequest.pready = stalled == 4;
    eval();
    CHECK(!redirect_out.pvalid && !memory_out.prequest.pvalid);
    const bool accepted = instructions_in.pvalid && instructions_out.pready;
    const bool offered = split_out.prequest.pvalid;
    if (offered) CHECK(split_out.prequest.pbits.paddress == UINT64_MAX - 2);
    retired += retired_count;
    tick_model();
    if (accepted) instructions_in = {};
    if (offered && ++stalled == 5) break;
  }
  CHECK(retired == width - 1);
  split_in.presponse.pvalid = 1;
  split_in.presponse.pbits.pfault_uaddress = 0;
  split_in.presponse.pbits.pguest = {1, {1, data_gpa, 1}};
  eval();
  CHECK(!retired_count);
  tick_model();
  split_in = {};
  for (unsigned wait = 0;; ++wait) {
    eval();
    CHECK(wait < 10 && !retired_count);
    if (redirect_out.pvalid) {
      CHECK(redirect_out.pbits.ppc == 0x800 + 4 * (width - 1));
      CHECK(redirect_out.pbits.ptrap_ucause == 21 && redirect_out.pbits.presolution.pvalue == 0);
      tick_model();
      break;
    }
    tick_model();
  }
  CHECK(read_csr(0x34b) == (data_gpa >> 2));
  CHECK(read_csr(0x34a) == 0x3000);
  dut.inputs = {};
  reset = 1;
  eval(); tick_model();
}
