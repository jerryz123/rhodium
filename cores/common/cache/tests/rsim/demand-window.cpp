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
      select_discovery = lookup_discovery = 1;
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

      // C, D, E remain in their original slots. Return a lookup from either
      // cursor while switching issue independently, including coincident ranks.
      const unsigned frontier = classified_count;
      for (bool from_discovery : {false, true}) {
        lookup_discovery = select_discovery = from_discovery;
        eval();
        const auto returning = issue_out.pbits;
        const unsigned returned_rank = from_discovery ? frontier : 0;
        CHECK(issue_out.pvalid && issue_request.pcontext == 3 + returned_rank);
        for (bool discover : {false, true}) {
          select_discovery = discover;
          const unsigned rank = discover ? frontier : 0;
          for (bool stale : {false, true}) {
            lookup_id = stale ? id : returning;
            lookup_in_flight = 1; eval();
            const unsigned expected = rank + (!stale && rank == returned_rank);
            CHECK(lookup_current == !stale);
            CHECK(issue_out.pvalid && issue_offset == expected);
            CHECK(issue_request.pcontext == 3 + expected);
            // Read the issued ID back through the independent return port.
            lookup_id = issue_out.pbits;
            lookup_in_flight = 0; eval();
            CHECK(lookup_request.pcontext == 3 + expected);
          }
        }
      }
      for (unsigned tag : {3u, 4u, 5u}) {
        eval(); CHECK(egress_out.pvalid && egress_out.pbits.pcontext == tag);
        egress_in.pready = 1; tick_model();
      }
      egress_in.pready = 0; eval(); CHECK(!count && !classified_count);
    }
    push(1, false); push(2, false);
    classified = 1; tick_model(); classified = 0;
    select_discovery = 1; lookup_discovery = 1; eval();
    lookup_id = issue_out.pbits; // The discovery return names the second descriptor.
    lookup_in_flight = 1; eval();
    CHECK(lookup_current && !issue_out.pvalid && issue_offset == count);
    select_discovery = 0; eval();
    CHECK(lookup_current && issue_request.pcontext == 1 && lookup_request.pcontext == 2);
    // A live ID from the wrong rank cannot advance either cursor.
    lookup_id = issue_out.pbits; eval();
    CHECK(!lookup_current && issue_offset == 0 && issue_request.pcontext == 1);
    select_discovery = 1; eval();
    CHECK(!lookup_current && issue_offset == 1 && issue_request.pcontext == 2);
    lookup_discovery = 0; eval();
    CHECK(lookup_current && issue_request.pcontext == 2 && lookup_request.pcontext == 1);
    lookup_in_flight = 0; lookup_discovery = 1; eval();
    lookup_id = issue_out.pbits; discovered_way_in.pvalid = 1;
    discovered_way_in.pbits = 1; classified = 1; tick_model();
    discovered_way_in.pvalid = classified = 0;
    egress_in.pready = 1; tick_model(); egress_in.pready = 0;
    select_discovery = lookup_discovery = 0; eval();
    CHECK(issue_request.pcontext == 2 && issue_known && lookup_known && lookup_way == 1);
    revoke_set_in.pvalid = 1; revoke_set_in.pbits = 1; tick_model();
    CHECK(issue_known);
    revoke_set_in.pbits = 2; tick_model(); eval();
    CHECK(!issue_known && !lookup_known);
  });
}
