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
    CHECK(offers >= 2);
    for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 2, data[i]);
    response({});
    // Arrange for an unrelated demand to allocate on the candidate's tag
    // return. Its training changes the live prediction base on that same edge.
    constexpr unsigned competitor = 0x780c0;
    request(competitor, load);
    tick_model(); tick_model();
    quiesce_prefetch = 0;
    const auto older = accept_request(competitor, 2);
    const auto background = accept_request(candidate, 2); // ReadClean, granted UniqueClean.
    std::uint64_t training = 0, acquire = 0;
    std::vector<std::uint64_t> probe, held;
    for (const auto &[ref, node] : graph.nodes) {
      if (ref.site != TrainSite && ref.site != ProbeSite && ref.site != AcquireSite && ref.site != OfferSite) continue;
      auto address = graph.field(ref, "address").unsigned_value();
      if (ref.site == TrainSite && address == competitor) training = node.cycle;
      if (address != candidate) continue;
      if (ref.site == OfferSite) held.push_back(node.cycle);
      if (ref.site == ProbeSite) probe.push_back(node.cycle);
      if (ref.site == AcquireSite) acquire = node.cycle;
    }
    CHECK(training && acquire > training);
    CHECK(std::find(probe.begin(), probe.end(), training-1) != probe.end());
    CHECK(std::find(probe.begin(), probe.end(), acquire-1) != probe.end());
    for (auto cycle=training-1; cycle<=acquire; ++cycle)
      CHECK(std::find(held.begin(), held.end(), cycle) != held.end());
    for (unsigned i = 0; i < 4; ++i) refill_packet(background, i, 2, speculative[i]);
    eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
    for (unsigned i = 0; i < 4; ++i) refill_packet(older, i, 2, data[i]);
    response(data[0]);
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
