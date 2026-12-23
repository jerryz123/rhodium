// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    set_eligible = 1;
    allocate_in.pready = 1;
    probe_allowed = 1;
    probe_in.pready = 0;
    hint_in.pvalid = 1;
    for (unsigned set : {1u, 6u, 3u, 4u}) {
      hint_in.pbits = set;
      tick_model();
      CHECK(probe_out.pvalid && probe_out.pbits == 1);
      CHECK(!awaiting_result && !reserving && !allocate_out.pvalid);
    }
    hint_in.pvalid = 0;

    // Closing the clean slot also denies the probe, even with a free bank.
    probe_in.pready = 1;
    probe_allowed = 0;
    eval(); CHECK(!probe_out.pvalid);
    tick_model();
    probe_allowed = 1;
    eval(); CHECK(!awaiting_result && probe_out.pvalid && probe_out.pbits == 1);
    tick_model();

    auto reply = [](unsigned set, unsigned tag) {
      CHECK(awaiting_result && checked_set == set);
      result_in.pvalid = 1;
      result_in.pbits.ptags[0] = result_in.pbits.ptags[1] = tag;
      result_in.pbits.punique_udirty = 3;
      eval();
      CHECK(reserving);
      if (allocate_out.pvalid) {
        const auto line = (tag * 8 + set) * 64;
        CHECK(allocate_out.pbits.ptarget.paddress == line);
        CHECK(allocate_out.pbits.pvictim.paddress == line);
      }
    };

    // The return belongs to the preceding grant, not the next FIFO head.
    mutation_busy = 1;
    reply(1, 0x11);
    CHECK(!allocate_out.pvalid && probe_out.pvalid && probe_out.pbits == 6);
    tick_model();
    mutation_busy = 0;
    reply(6, 0x22);
    CHECK(allocate_out.pvalid && probe_out.pvalid && probe_out.pbits == 3);
    tick_model();

    // Set 6 took the slot. Drop the in-flight return for 3, but retain 4.
    probe_allowed = 0;
    reply(3, 0x33);
    CHECK(!allocate_out.pvalid && !probe_out.pvalid);
    tick_model();
    result_in.pvalid = 0;
    probe_allowed = 1;
    eval(); CHECK(!awaiting_result && !reserving && !allocate_out.pvalid);
    CHECK(probe_out.pvalid && probe_out.pbits == 4);
    tick_model();
    reply(4, 0x44);
    CHECK(allocate_out.pvalid && !probe_out.pvalid);
    tick_model();
    result_in.pvalid = 0;
    eval(); CHECK(!awaiting_result && !reserving && !allocate_out.pvalid);
  });
}
