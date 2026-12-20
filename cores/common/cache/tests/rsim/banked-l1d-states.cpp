// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    constexpr unsigned sets = 16, ways = 4;
    constexpr unsigned shared_clean = 1, unique_clean = 2, shared_dirty = 3, unique_dirty = 4;
    std::array<std::array<unsigned, ways>, sets> expected{};
    reset = 1;
    tick_model();
    reset = 0;

    auto cycle = [&](bool service, unsigned s, bool demand, unsigned d,
                     unsigned mark_set, unsigned marks, unsigned replace = 0,
                     int probe = -1, int prefetch = -1, unsigned clears = 0) {
      auto &sr = states_in.prequest;
      auto &dr = demand_states_in.prequest;
      auto &pr = probe_states_in.prequest;
      auto &pf = prefetch_states_in.prequest;
      sr = {}; dr = {};
      sr.pvalid = service; sr.pbits.paddress = s;
      dr.pvalid = demand; dr.pbits.paddress = d;
      // A denied reader still presents an address matching the dirty mark.
      pr.pvalid = probe >= 0; pr.pbits.paddress = pr.pvalid ? probe : mark_set;
      pf.pvalid = prefetch >= 0; pf.pbits.paddress = pf.pvalid ? prefetch : mark_set;
      sr.pbits.pwrite = replace != 0;
      sr.pbits.pmask = replace;
      dirty_set = mark_set;
      dirty_ways = marks;
      clean_set = mark_set ^ 1;
      clean_ways = clears;
      for (unsigned w = 0; w < ways; ++w) {
        const auto clean = ((s ^ w) & 1) ? shared_clean : unique_clean;
        sr.pbits.pdata[w] = clean;
        if (service && (replace & (1u << w))) expected[s][w] = clean;
        if (marks & (1u << w)) {
          auto &state = expected[mark_set][w];
          state = (state == shared_clean || state == shared_dirty) ? shared_dirty : unique_dirty;
        }
        if (clears & (1u << w)) {
          auto &state = expected[clean_set][w];
          state = (state == shared_clean || state == shared_dirty) ? shared_clean : unique_clean;
        }
      }
      tick_model();
      dirty_ways = clean_ways = 0;
      sr = {}; dr = {}; pr = {}; pf = {};
      eval();
      auto check = [&](const auto &response, bool read, unsigned set) {
        CHECK(bool(response.pvalid) == read);
        if (read) for (unsigned w = 0; w < ways; ++w)
          CHECK(response.pbits[w] == expected[set][w]);
      };
      check(states_out.presponse, service && !replace, s);
      check(demand_states_out.presponse, demand, d);
      check(probe_states_out.presponse, probe >= 0, probe);
      check(prefetch_states_out.presponse, prefetch >= 0, prefetch);
    };

    for (unsigned s = 0; s < sets; ++s) cycle(true, s, false, s, 0, 0, 15);
    // Clear an owned way while another bank receives a dirty mark. Verify
    // the immediate collision, a same-bank nonalias, and both retained bits.
    cycle(false, 0, false, 0, 1, 10);
    cycle(true, 0, true, 1, 0, 1, 0, -1, -1, 2);
    cycle(true, 0, true, 5, 0, 4, 0, -1, -1, 8);
    cycle(true, 1, true, 0, 0, 0);
    // All four readers rotate banks. Forward partial marks to a different
    // client each cycle, then observe the bits retained by the dirty RAM.
    for (unsigned i = 0; i < 4; ++i) {
      cycle(true, i, true, i ^ 1, 0, 1u << i, 0, i ^ 2, i ^ 3);
    }
    cycle(true, 3, true, 2, 0, 0, 0, 1, 0);
    // The prefetch grant is denied while a snoop uses another set in
    // the same bank. Next cycle the prefetch reads that clean sibling.
    cycle(false, 1, false, 1, 1, 5, 0, 5);
    cycle(false, 1, false, 1, 1, 10, 0, -1, 5);
    cycle(false, 1, false, 1, 1, 0, 0, -1, 1);
    for (unsigned s = 0; s < 4; ++s) cycle(true, s, false, s, 0, 0, 15);
    for (unsigned s = 0; s < sets; ++s) {
      const unsigned other_bank = s ^ 1, same_bank = s ^ 4;
      // Either reader may collide while the other bank returns its own row.
      cycle(true, s, true, other_bank, s, 1);
      cycle(true, other_bank, true, s, s, 2);
      // The ungranted address still matches the mark. The winning read in the
      // same bank is a different set and must not receive a forwarded dirty bit.
      cycle(false, s, true, same_bank, s, 4);
      cycle(true, same_bank, false, s, s, 8);
      // Kill both candidates with matching bits still on the ports.
      cycle(false, s, false, s, s, 1);
      // Replacement owns a different bank; only the actual demand read forwards.
      cycle(true, other_bank, true, s, s, 8, 15);
      cycle(true, s, false, s, s, 0, 15);
      cycle(false, s, true, s, s, 0);
    }
  });
}
