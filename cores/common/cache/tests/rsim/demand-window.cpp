// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    auto offer = [](unsigned tag, bool store) {
      ingress_in.pvalid = 1;
      ingress_in.pbits.pcontext = tag;
      ingress_in.pbits.paddress = 0x1000 + 64 * tag;
      ingress_in.pbits.paccess = store ? 2 : 1;
      eval(); CHECK(ingress_out.pready);
    };
    auto push = [&](unsigned tag, bool store) {
      offer(tag, store); tick_model(); ingress_in.pvalid = 0;
    };
    // Reclaim B on the same edge as A retires and E enters. Cover B
    // before, at, and beyond the original classification frontier.
    for (unsigned prefix : {0u, 1u, 2u, 3u}) {
      push(1, true); push(2, false); push(3, true); push(4, false);
      classifying = 1;
      for (unsigned i = 0; i < prefix; ++i) {
        classified = 1; tick_model();
      }
      classified = 0; eval();
      CHECK(row_candidate_out.pvalid && bypass_load.pcontext == 2);
      const auto id = row_candidate_out.pbits;
      bypass_return_in.pvalid = 1; bypass_return_in.pbits = id;
      egress_in.pready = 1; bypass_complete = 1;
      classified = prefix == 1; // B is classified and removed together.
      offer(5, false);
      CHECK(egress_out.pbits.pcontext == 1 && returned_load.pcontext == 2);
      tick_model();
      ingress_in.pvalid = bypass_return_in.pvalid = bypass_complete = classified = egress_in.pready = 0;
      eval(); CHECK(count == 3 && classified_count == (prefix == 3));
      lookup_id = id; eval();
      CHECK(!lookup_current && !returned_live);
      for (unsigned tag : {3u, 4u, 5u}) {
        eval(); CHECK(egress_out.pvalid && egress_out.pbits.pcontext == tag);
        egress_in.pready = 1; tick_model();
      }
      egress_in.pready = 0; eval(); CHECK(!count && !classified_count);
    }
  });
}
