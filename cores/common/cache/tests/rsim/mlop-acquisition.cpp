// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"
#include "test-sites.h"
#include "../../../../../rheg/runtime/rheg.h"

int main() {
  rheg::graph().bind_manifest(rheg_generated::manifest());
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    quiesce_prefetch = 0;
    node_id = 3;
    chi_in.prequester_uresponses.pready = 1;
    Line data{}, speculative{};
    data[0].words[0] = 0x1234; speculative[1].words[1] = 0xcafe;
    // Two consecutive lines per fresh region. +1 earns 128/256 votes;
    // the predicted line maps to set 2, which demand has never touched.
    for (unsigned n = 0; n < 255; ++n) {
      const unsigned address = (n / 2) * 4096 + (n % 2) * 64;
      request(address, load); refill(address, 2, data); response(data[0]);
    }
    constexpr unsigned trigger = 127 * 4096 + 64, candidate = trigger + 64;
    quiesce_prefetch = 1;
    // A store miss completes the epoch; the resulting prefetch must still be ReadClean.
    request(trigger, store, data[0]);
    const auto demand = accept_request(trigger, 7);
    for (unsigned i = 0; i < 18; ++i) {
      eval(); CHECK(!core_out.pdrained && !core_out.presponse.pvalid && !chi_out.prequests.pvalid);
      tick_model();
    }
    unsigned offers = 0;
    const auto &graph = rheg::graph();
    for (const auto &[ref, node] : graph.nodes) {
      CHECK(ref.site != AcquireSite);
      if (ref.site != OfferSite) continue;
      CHECK(graph.field(ref, "address").unsigned_value() == candidate);
      ++offers;
    }
    CHECK(offers >= 2); // Reoffered before demand could possibly have finished.
    // Allow a probe but veto its allocation on the result edge.
    quiesce_prefetch = 0;
    until([&] {
      for (const auto &[ref, node] : graph.nodes)
        if (ref.site == ProbeSite && graph.field(ref, "address").unsigned_value() == candidate) return true;
      return false;
    });
    quiesce_prefetch = 1;
    for (unsigned i = 0; i < 4; ++i) {
      eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
    }
    quiesce_prefetch = 0;
    // The older demand has not received a single byte. Its distinct-set
    // prefetch can both acquire and fill with the third slot left for demand.
    const auto background = accept_request(candidate, 2); // ReadClean, granted UniqueClean.
    for (unsigned i = 0; i < 4; ++i) refill_packet(background, i, 2, speculative[i]);
    eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
    for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 2, data[i]);
    response({});
    until([] { return core_out.pdrained; });
    hit(candidate + 16, store, speculative[1], 0xffff, true, false);
    for (unsigned i = 0; i < 5; ++i) tick_model();
    for (const auto &[ref, node] : graph.nodes)
      CHECK(ref.site != OfferSite || graph.field(ref, "address").unsigned_value() != candidate + 64);
    hit(candidate + 16, store, speculative[1]);
    eval(); CHECK(!chi_out.prequests.pvalid);
    unsigned acquisitions = 0;
    for (const auto &[ref, node] : graph.nodes) {
      if (ref.site != AcquireSite) continue;
      CHECK(graph.field(ref, "address").unsigned_value() == candidate);
      ++acquisitions;
    }
    CHECK(acquisitions == 1);

    // The next +1 offer proves first use trained the low candidate as seen.
    // Its history must not suppress a +1 at the same offset in high RAM.
    until([&] {
      for (const auto &[ref, node] : graph.nodes)
        if (ref.site == OfferSite && graph.field(ref, "address").unsigned_value() == candidate + 64) return true;
      return false;
    });
    constexpr auto high = UINT64_C(1) << 32;
    request(high + trigger, load);
    const auto high_demand = accept_request(high + trigger, 2);
    Line high_data = speculative;
    high_data[1].words[1] = 0xbeef;
    refill(high + candidate, 2, high_data);
    for (unsigned i = 0; i < 4; ++i) refill_packet(high_demand, i, 1, data[i]);
    response(data[0]);
    until([] { return core_out.pdrained; });
    hit(high + candidate + 16, load, high_data[1]);
    hit(candidate + 16, load, speculative[1]);
  });
}
