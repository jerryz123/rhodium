// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"
#include "test-sites.h"
#include "../../../../../rheg/runtime/rheg.h"

std::vector<std::uint64_t> training_addresses() {
  std::vector<std::uint64_t> samples;
  const auto &graph = rheg::graph();
  for (const auto &[ref, node] : graph.nodes)
    if (ref.site == TrainSite) samples.push_back(graph.field(ref, "address").unsigned_value());
  return samples;
}

void cleaner_contention() {
  constexpr unsigned sibling = base + 4 * 64;
  Line dirty{}, other{};
  dirty[0].words[0] = 0xa1;
  other[0].words[0] = 0xb2;
  for (auto [delay, last] : {std::pair{1u, false}, {2u, false}, {3u, false}, {2u, true}, {3u, true}}) {
    reset = 1; tick_model(); reset = 0;
    quiesce_prefetch = 1;
    // Start the race with rotation pointing at either slot zero or the
    // cleaner's slot. Hold the probe until the disjoint demand is in flight.
    if (!last) {
      request(base + 128, load); refill(base + 128, 2, other); response(other[0]);
    }
    request(base, store, dirty[0]); refill(base, 7, dirty); store_response(dut);
    request(sibling, load); refill(sibling, 2, other); response(other[0]);
    until([] { return core_out.pdrained; });
    hit(sibling, load, other[0]);
    auto expected = training_addresses();
    expected.push_back(base + 64);
    request(base + 64, load);
    for (unsigned i = 0; i < delay; ++i) tick_model();
    quiesce_prefetch = 0;

    // Hold CHI REQ until both candidates have reached allocation.
    for (unsigned i = 0; i < 6; ++i) tick_model();
    const auto demand = accept_request(base + 64, 2);
    CHECK(demand == (last ? 4 : 0));
    CHECK(training_addresses() == expected);
    if (last) {
      // The cleaner either loses arbitration or returns one cycle after
      // demand took its slot. Keep that slot busy while slot zero accepts.
      request(base + 128, load);
      const auto next = accept_request(base + 128, 2);
      CHECK(next == 0);
      expected.push_back(base + 128);
      CHECK(training_addresses() == expected);
      for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 1, other[i]);
      response(other[0]);
      for (unsigned i = 0; i < 4; ++i) refill_packet(next, i, 1, other[i]);
      response(other[0]);
      until([] { return core_out.pdrained; });
      continue;
    }
    if (delay == 2) {
      // Same-edge loss drops the hint, not the dirty line. A new hit
      // nominates it again while demand still owns its slot.
      for (unsigned i = 0; i < 4; ++i) {
        eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
      }
      hit(sibling, load, other[0]);
    }
    const auto clean = accept_request(base, 0x17);
    CHECK(clean == 6); // Last slot's copyback ID.
    CHECK(training_addresses() == expected); // Only demand trains, never WriteCleanFull.
    for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 1, other[i]);
    response(other[0]);
    auto &rsp = chi_in.presponses;
    rsp.pbits = {}; rsp.pbits.popcode = 5; rsp.pbits.psrc_uid = 1;
    rsp.pbits.ptgt_uid = node_id; rsp.pbits.ptxn_uid = clean; rsp.pbits.pdbid_uor_ugroup_uid = 0x56;
    rsp.pvalid = 1; until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
    for (unsigned i = 0; i < 4; ++i) {
      until([] { return chi_out.prequest_udata.pvalid; });
      const auto &dat = chi_out.prequest_udata.pbits;
      CHECK(dat.pdata_uid == i && dat.pdata == dirty[i]);
      chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
    }
    until([] { return core_out.pdrained; });
    hit(base, load, dirty[0]);
    hit(sibling, load, other[0]);
    hit(base + 64, load, other[0]);
  }
}

constexpr unsigned trigger = 127 * 4096 + 64, candidate = trigger + 64;

void train_stride(const Line &data) {
  reset = 1; tick_model(); reset = 0;
  quiesce_prefetch = 0;
  node_id = 3;
  chi_in.prequester_uresponses.pready = 1;
  // Two consecutive lines per fresh region. +1 earns 128/256 votes;
  // the predicted line maps to set 2, which demand has never touched.
  for (unsigned n = 0; n < 255; ++n) {
    const unsigned address = (n / 2) * 4096 + (n % 2) * 64;
    request(address, load); refill(address, 2, data); response(data[0]);
  }
  quiesce_prefetch = 1;
}

void check_probe_capacity(const Line &data, bool delay_completion) {
  train_stride(data);
  constexpr unsigned other = 0x780c0;
  chi_in.prequester_uresponses.pready = 0;
  request(trigger, store, data[0]);
  const auto first = accept_request(trigger, 7);
  request(trigger + 16, store, data[1]);
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 2, data[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });

  // Two free slots. The disjoint store takes one; the prediction can
  // probe on that edge only if the first store also publishes its line.
  request(other, store, data[0]);
  chi_in.prequester_uresponses.pready = !delay_completion;
  tick_model();
  quiesce_prefetch = 0;
  // If stalled, let both prediction lanes take a turn before publication.
  tick_model();
  chi_in.prequester_uresponses.pready = 1;
  const auto second = accept_request(other, 7);
  const auto prediction = accept_request(candidate, 2);

  const auto &graph = rheg::graph();
  std::uint64_t allocation = 0, publication = 0, probe = 0;
  std::vector<std::uint64_t> offers;
  for (const auto &[ref, node] : graph.nodes) {
    if (ref.site == OfferSite && graph.field(ref, "address").unsigned_value() == candidate)
      offers.push_back(node.cycle);
    if (ref.site == TrainSite && graph.field(ref, "address").unsigned_value() == other)
      allocation = node.cycle;
    if (ref.site == InstallSite && graph.field(ref, "index").unsigned_value() == 1)
      publication = node.cycle;
    if (ref.site == ProbeSite && graph.field(ref, "address").unsigned_value() == candidate && !probe)
      probe = node.cycle;
  }
  CHECK(allocation && publication == allocation + (delay_completion ? 2 : 0));
  CHECK(std::find(offers.begin(), offers.end(), allocation) != offers.end());
  CHECK(probe == publication);
  for (unsigned i = 0; i < 4; ++i) refill_packet(second, i, 2, data[i]);
  for (unsigned i = 0; i < 4; ++i) refill_packet(prediction, i, 1, data[i]);
  store_response(dut); store_response(dut); store_response(dut);
  until([] { return core_out.pdrained; });
}

int main() {
  rheg::graph().bind_manifest(rheg_generated::manifest());
  return run_test([] {
    Line data{}, speculative{};
    data[0].words[0] = 0x1234; speculative[1].words[1] = 0xcafe;
    for (bool delay : {false, true}) check_probe_capacity(data, delay);
    train_stride(data);
    // A store miss completes the epoch; the resulting prefetch must still be ReadClean.
    request(trigger, store, data[0]);
    const auto demand = accept_request(trigger, 7);
    for (unsigned i = 0; i < 18; ++i) {
      eval(); CHECK(!core_out.pdrained && !store_ack_out.pvalid && !core_out.presponse.pvalid && !chi_out.prequests.pvalid);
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
    store_response(dut);
    // Arrange for an unrelated demand to allocate on the candidate's tag
    // return. Its training changes the live prediction base on that same edge.
    constexpr unsigned competitor = 0x780c0;
    request(competitor, load);
    tick_model(); tick_model();
    quiesce_prefetch = 0;
    const auto older = accept_request(competitor, 2);
    const auto background = accept_request(candidate, 2); // ReadClean, granted UniqueClean.
    std::uint64_t training = 0, acquire = 0;
    std::vector<std::uint64_t> probe, selected, other;
    for (const auto &[ref, node] : graph.nodes) {
      if (ref.site != TrainSite && ref.site != ProbeSite && ref.site != AcquireSite && ref.site != OfferSite) continue;
      auto address = graph.field(ref, "address").unsigned_value();
      if (ref.site == TrainSite && address == competitor) training = node.cycle;
      if (ref.site == OfferSite)
        (address == candidate ? selected : other).push_back(node.cycle);
      if (address != candidate) continue;
      if (ref.site == ProbeSite) probe.push_back(node.cycle);
      if (ref.site == AcquireSite) acquire = node.cycle;
    }
    CHECK(training && acquire > training);
    CHECK(std::find(probe.begin(), probe.end(), training-1) != probe.end());
    CHECK(std::find(probe.begin(), probe.end(), acquire-1) != probe.end());
    // Each grant holds its lane through the result. Between attempts the
    // competing region can use the port without displacing the lost offer.
    for (auto cycle : {training-1, training, acquire-1, acquire})
      CHECK(std::find(selected.begin(), selected.end(), cycle) != selected.end());
    CHECK(std::any_of(other.begin(), other.end(), [&](auto cycle) {
      return training < cycle && cycle < acquire-1;
    }));
    for (unsigned i = 0; i < 4; ++i) refill_packet(background, i, 2, speculative[i]);
    eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid && !core_out.pdrained);
    for (unsigned i = 0; i < 4; ++i) refill_packet(older, i, 2, data[i]);
    response(data[0]);
    until([] { return core_out.pdrained; });
    // A successful acquisition, not just an offer or a lost allocation,
    // lets the +1 stream advance before demand touches this line.
    bool ran_ahead = false;
    for (const auto &[ref, node] : graph.nodes) {
      if (ref.site != OfferSite || graph.field(ref, "address").unsigned_value() != candidate+64) continue;
      CHECK(node.cycle > acquire);
      ran_ahead = true;
    }
    CHECK(ran_ahead);
    auto expected = training_addresses();
    CHECK(std::find(expected.begin(), expected.end(), candidate) == expected.end());
    hit(candidate + 16, store, speculative[1], 0xffff, true, false);
    for (unsigned i = 0; i < 5; ++i) tick_model();
    CHECK(training_addresses() == expected);
    hit(candidate + 16, store, speculative[1]);
    eval(); CHECK(!chi_out.prequests.pvalid);
    unsigned acquisitions = 0;
    for (const auto &[ref, node] : graph.nodes) {
      if (ref.site != AcquireSite) continue;
      CHECK(graph.field(ref, "address").unsigned_value() == candidate);
      ++acquisitions;
    }
    CHECK(acquisitions == 1);

    // First use still trains once. Its history must not suppress a +1 at
    // the same offset in high RAM.
    expected.push_back(candidate);
    until([&] { return training_addresses() == expected; });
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
    cleaner_contention();
  });
}
