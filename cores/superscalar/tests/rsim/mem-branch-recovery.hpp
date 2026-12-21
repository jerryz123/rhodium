// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "test.hpp"
#include <initializer_list>
#include <tuple>

inline void check_recovery_dependencies() {
  constexpr bool late_alu = std::tuple_size_v<decltype(instructions_in.pbits.pentries)> == 3;
  enum class Recovery { None, MemJump, WbReplay };
  for (auto recovery : {Recovery::None, Recovery::MemJump, Recovery::WbReplay}) {
    for (bool load : {false, true}) {
      dut.inputs = {};
      reset = 1;
      memory_in.pdrained = 1;
      eval(); tick_model(); tick_model();
      reset = 0;

      auto offer = [](unsigned pc, std::initializer_list<unsigned> words) {
        instructions_in = {};
        instructions_in.pvalid = 1;
        instructions_in.pbits.pcount = words.size();
        unsigned lane = 0;
        for (auto word : words) {
          auto &entry = instructions_in.pbits.pentries[lane++];
          entry.ppc = pc;
          entry.psequential_upc = pc + 4;
          entry.pinstruction = entry.praw_uinstruction = word;
          pc += 4;
        }
        eval();
        CHECK(instructions_out.pready);
      };
      const bool replay = recovery == Recovery::WbReplay;
      const bool kill = recovery != Recovery::None;
      const unsigned restart = replay ? 0x908 : 0x94c;
      constexpr unsigned add = 0x00c586b3; // add x13,x11,x12

      // Initialize the architectural values so a post-recovery read can
      // distinguish both killed writers from the forwarded result.
      offer(0x900, {0x00100593, 0x00200613}); // x11=1, x12=2
      tick_model();
      instructions_in = {};
      for (unsigned wait = 0;; ++wait) {
        eval();
        CHECK(wait < 20);
        const auto retired = retired_count;
        tick_model();
        if (retired) { CHECK(retired == 2); break; }
      }

      // An older WB replay must override the simultaneous MEM jump.
      offer(0x908, {replay ? add : 0x13u});
      tick_model();
      offer(0x90c, {kill ? 0x0400006fu : 0x13u, 0x00b00593}); // jal x0,+64 or nop; x11=11
      CHECK(issued == 1);
      tick_model();
      offer(0x914, {load ? 0x00003603u : 0x01600613u}); // ld x12,0(x0) or x12=22
      CHECK(issued == 2);
      tick_model();
      resolution_0_in.pvalid = replay;
      resolution_0_in.pbits.pdisposition = 2;
      offer(0x918, {add});
      CHECK(memory_stage_0_out.pvalid && memory_stage_0_out.pbits.ppc == 0x908);
      CHECK(issued == 1);
      tick_model();

      // The RR add sees x11 in MEM lane 1 and x12 in EX lane 0.
      instructions_in = {};
      resolution_0_in = {};
      eval();
      CHECK(memory_stage_1_out.pvalid && memory_stage_1_out.pbits.ppc == 0x910);
      CHECK(bool(redirect_out.pvalid) == kill);
      CHECK(bool(fetch_flush_out.pvalid) == kill);
      CHECK(issued == (!kill && (!load || late_alu)));
      CHECK(bool(pipeline_out.prequest.pvalid) == (!kill && load));
      if (kill) CHECK(redirect_out.pbits.ptarget == restart);
      if (replay) CHECK(!retired_count);
      tick_model();

      pipeline_in.presponse.pvalid = !kill && load;
      pipeline_in.presponse.pbits.poutcome = 1; // LoadHit
      pipeline_in.presponse.pbits.pdata = 22;
      eval();
      CHECK(issued == (!kill && load && !late_alu));
      CHECK(retired_count == (replay ? 0 : kill ? 1 : 2));
      tick_model();
      pipeline_in.presponse = {};
      if (kill) offer(restart, {add});
      unsigned sums = 0;
      for (int i = 0; i < 10; ++i) {
        eval();
        CHECK(!redirect_out.pvalid && !memory_out.prequest.pvalid);
        if (retired_0_out.pvalid) {
          const auto &result = retired_0_out.pbits;
          if (result.prd == 13) {
            CHECK(result.pwrite && result.pdata == (kill ? 3 : 33));
            CHECK(result.pfetched.ppc == (kill ? restart : 0x918));
            ++sums;
          } else CHECK(!kill && result.prd == 12);
        }
        tick_model();
        instructions_in = {};
      }
      CHECK(sums == 1);
    }
  }
}

template<class Stage, class Resolution>
void check_mem_branch_recovery(const Stage &last_stage, Resolution &last_resolution) {
  check_recovery_dependencies();
  constexpr unsigned width = std::tuple_size_v<decltype(instructions_in.pbits.pentries)>;
  constexpr unsigned pc = 0x800;

  for (bool stale_prediction_on_load : {false, true}) {
    dut.inputs = {};
    reset = 1;
    memory_in.pdrained = 1;
    eval(); tick_model(); tick_model();
    reset = 0;
    instructions_in.pvalid = 1;
    instructions_in.pbits.pcount = width;
    const unsigned second_pc = pc + (stale_prediction_on_load ? 8 : 4);
    const unsigned jump_pc = second_pc + 4 * (width - 2);
    for (unsigned i = 0; i < width; ++i) {
      auto &entry = instructions_in.pbits.pentries[i];
      entry.ppc = i == 0 ? pc : second_pc + 4 * (i - 1);
      // ld x11,0(x0); optional nop; jal x17,+64
      entry.pinstruction = entry.praw_uinstruction =
          i == 0 ? 0x00003583 : i == width - 1 ? 0x040008ef : 0x13;
      entry.psequential_upc = entry.ppc + 4;
    }
    if (stale_prediction_on_load)
      instructions_in.pbits.pentries[0].pprediction = {1, pc, second_pc, 0, 0};
    for (unsigned cycles = 0;; ++cycles) {
      eval(); CHECK(cycles < 40);
      if (memory_stage_0_out.pvalid && last_stage.pvalid) break;
      const bool accepted = instructions_in.pvalid && instructions_out.pready;
      tick_model();
      if (accepted) instructions_in.pvalid = 0;
    }
    CHECK(memory_stage_0_out.pbits.ppc == pc && last_stage.pbits.ppc == jump_pc);

    // No clock edge: a late response may veto the winner, never replace it.
    for (auto [valid, outcome, permits] : std::initializer_list<std::tuple<bool, unsigned, bool>>{
             {true, 0, true}, {true, 1, true},     // Slow, LoadHit
             {true, 3, false}, {true, 4, false},   // Replay, PageFault
             {true, 5, false}, {false, 0, false},  // AccessFault, absent response
             {true, 0, true}}) {
      pipeline_in.presponse.pvalid = valid;
      pipeline_in.presponse.pbits.poutcome = outcome;
      // A fault/replay on the youngest lane must not veto an older mismatch.
      for (unsigned disposition : {0u, 1u, 2u}) {
        last_resolution.pvalid = disposition != 0;
        last_resolution.pbits.pdisposition = disposition;
        eval();
        const bool correct = permits && (stale_prediction_on_load || disposition == 0);
        CHECK(bool(redirect_out.pvalid) == correct);
        CHECK(bool(fetch_flush_out.pvalid) == correct);
        if (correct) {
          CHECK(redirect_out.pbits.ppc == (stale_prediction_on_load ? pc : jump_pc));
          CHECK(redirect_out.pbits.ptarget == (stale_prediction_on_load ? pc + 4 : jump_pc + 64));
        }
      }
    }
    if constexpr (width == 3) {
      // The middle slot is younger than a stale load, but older than the JAL.
      last_resolution.pvalid = 0;
      for (unsigned disposition : {1u, 2u}) {
        resolution_1_in.pvalid = 1;
        resolution_1_in.pbits.pdisposition = disposition;
        eval();
        CHECK(bool(redirect_out.pvalid) == stale_prediction_on_load);
        CHECK(bool(fetch_flush_out.pvalid) == stale_prediction_on_load);
        if (stale_prediction_on_load)
          CHECK(redirect_out.pbits.ppc == pc && redirect_out.pbits.ptarget == pc + 4);
      }
    }
  }
  dut.inputs = {};
  reset = 1;
  eval(); tick_model();
}
