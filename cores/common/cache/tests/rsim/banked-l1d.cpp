// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"
#include "test-sites.h"
#include "../../../../../rheg/runtime/rheg.h"

constexpr unsigned replay_slots = 24;
constexpr unsigned write_slots = 16;

void check_scalar_forwarding(const Line &line) {
  request(base, store, line[0]); refill(base, 7, line); response({});
  until([] { return core_out.pdrained; });
  Row expected = line[0];
  auto &lookup = pipeline_lookup_in;
  auto &physical = pipeline_in.prequest;
  enum Mode { Squash, Enqueue, Queued, PartialEnqueue, PartialQueued };
  for (auto mode : {Squash, Enqueue, Queued, PartialEnqueue, PartialQueued}) {
    const bool commit = mode != Squash;
    const bool queued = mode == Queued || mode == PartialQueued;
    const bool partial = mode == PartialEnqueue || mode == PartialQueued;
    lookup.pbits = {};
    lookup.pbits.paddress = base + 8;
    lookup.pbits.paccess = store;
    lookup.pbits.pwidth = partial ? word : doubleword;
    lookup.pbits.pbyte_umask = partial ? 0x0f00 : 0xff00;
    lookup.pbits.pdata = Row{{0x76543210u + mode, 0x89abcdefu + mode, 0, 0}};
    lookup.pvalid = 1; tick_model();
    physical = lookup;
    lookup.pbits.paccess = load;
    lookup.pbits.pdata = {};
    lookup.pbits.pwidth = doubleword;
    lookup.pbits.pbyte_umask = 0xff00;
    if (mode == Queued) {
      // Signed word extraction from the upper end of the queued SD.
      lookup.pbits.paddress = base + 12;
      lookup.pbits.pwidth = word;
      lookup.pbits.pbyte_umask = 0xf000;
    }
    lookup.pvalid = !queued;
    eval(); CHECK(pipeline_out.presponse.pvalid && pipeline_out.presponse.pbits.poutcome == 2);
    tick_model();
    pipeline_in.pcommit = commit;
    if (queued) {
      physical.pvalid = 0; lookup.pvalid = 1;
      eval(); CHECK(pipeline_out.pcommit_uready);
      tick_model(); pipeline_in.pcommit = 0;
    }
    physical = lookup;
    // Offer a load of the other half of the same row as the first load resolves.
    lookup.pvalid = queued;
    lookup.pbits.paddress = base;
    lookup.pbits.pwidth = doubleword;
    lookup.pbits.pbyte_umask = 0x00ff;
    eval();
    CHECK(queued || pipeline_out.pcommit_uready);
    CHECK(pipeline_out.presponse.pvalid);
    const auto &result = pipeline_out.presponse.pbits;
    if (commit) {
      expected.words[2] = 0x76543210u + mode;
      if (!partial) expected.words[3] = 0x89abcdefu + mode;
    }
    if (partial) {
      CHECK(result.poutcome == 3 && result.preason == 2); // Replay: StoreDependency
    } else {
      CHECK(result.poutcome == 1 && result.preason == 0);
      const Row value = queued ? Row{{expected.words[3], 0xffffffff, 0, 0}}
                               : Row{{expected.words[2], expected.words[3], 0, 0}};
      CHECK(result.pdata == value);
    }
    tick_model(); physical.pvalid = 0; pipeline_in.pcommit = 0;
    if (queued) {
      // Partial overlap must force a drain even with another lookup offered.
      // A forwarded load instead leaves the read port for its successor.
      physical = lookup; physical.pvalid = !partial; lookup.pvalid = 0;
      eval();
      CHECK(core_out.pdrained == partial);
      if (!partial) {
        const Row low{{expected.words[0], expected.words[1], 0, 0}};
        CHECK(pipeline_out.presponse.pvalid && result.poutcome == 1 && result.pdata == low);
      }
      tick_model(); physical.pvalid = 0;
    }
    until([] { return core_out.pdrained; });
    hit(base, load, expected);
  }
}

std::vector<std::uint64_t> samples(unsigned site, const char* field) {
  std::vector<std::uint64_t> values;
  const auto &graph = rheg::graph();
  for (const auto &[ref, node] : graph.nodes)
    if (ref.site == site) values.push_back(graph.field(ref, field).unsigned_value());
  return values;
}

void check_candidate_priority(const Line &a) {
  constexpr unsigned addr = base + 3*64; // Same line as the always-offered candidate.
  const auto before = samples(ProbeSite, "address").size();
  for (unsigned i = 0; i < 6; ++i) {
    tick_model(); eval();
    CHECK(core_out.pdrained && !core_out.presponse.pvalid && !chi_out.prequests.pvalid);
  }
  const auto tags = samples(ProbeSite, "address");
  CHECK(tags.size() == before); // The platform policy consumes this address before probing.
  CHECK(samples(ReadSite, "index").empty() && samples(TrainSite, "line").empty());
  // The platform denies this line to the predictor. Only the demand misses.
  request(addr, load); refill(addr, 2, a); response(a[0]);
  until([] { return core_out.pdrained; });
  tick_model();
  const auto idle = samples(TagSite, "index").size();
  hit(addr+32, load, a[2]);
  CHECK(samples(TagSite, "index").size()==idle); // No service tag grant on either demand edge.
  // A software hint contributes nothing; an ordinary store miss contributes one line.
  prefetch_in.pbits.poperation = 2; // software prefetch.read
  prefetch_in.pbits.paddress = base+64;
  prefetch_in.pvalid = 1; tick_model(); prefetch_in.pvalid = 0;
  refill(base+64, 2, a);
  until([] { return core_out.pdrained; });
  request(base, store, a[0]);
  const auto txn = accept_request(base, 7);
  request(base + 16, store, a[1]);
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 2, a[i]);
  response({}); response({});
  CHECK((samples(TrainSite, "line")==std::vector<std::uint64_t>{addr/64,base/64}));
}

enum class PrefetchUse { Waiters, Discard, LateHit, Store };

void invalidate_clean(std::uint64_t address, unsigned txn) {
  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = address >> 3; snp.pbits.popcode = 9;
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = txn; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  const auto &rsp = chi_out.prequester_uresponses.pbits;
  CHECK(rsp.ptxn_uid == txn && rsp.popcode == 1);
  tick_model();
}

void check_high_resident_tag(const Line &line) {
  reset = 1; tick_model(); reset = 0;
  constexpr std::uint64_t ram = 0x1000010c0, alias = 0x3000010c0;
  auto no_acquisition = [] {
    for (unsigned i = 0; i < 12; ++i) {
      eval(); CHECK(!chi_out.prequests.pvalid && core_out.pdrained); tick_model();
    }
  };

  // A vacant way cannot hide an erroneous admission. The platform permits
  // both candidates, but only the lower one is in cacheable physical memory.
  prefetch_in.pbits.poperation = 2; prefetch_in.pbits.paddress = alias;
  prefetch_in.pvalid = 1; tick_model(); prefetch_in.pvalid = 0;
  no_acquisition();
  request(0x1c80, load); refill(0x1c80, 2, line); response(line[0]);
  refill(ram, 2, line);
  until([] { return core_out.pdrained; });
  // The installed line is tracked but still unused. Its high alias must
  // reach the tag bank (not be suppressed as resident) and fail admission.
  request(0x1c40, load); refill(0x1c40, 2, line); response(line[0]);
  until([&] {
    const auto probes = samples(ProbeSite, "address");
    return std::find(probes.begin(), probes.end(), alias) != probes.end();
  });
  no_acquisition();
  // The aliased write hint must not upgrade the cached SharedClean line.
  prefetch_in.pbits.poperation = 3; prefetch_in.pbits.paddress = alias;
  prefetch_in.pvalid = 1; tick_model(); prefetch_in.pvalid = 0;
  no_acquisition();

  // Same VIPT index and stored tag; only the upper address bits differ.
  // Within CHI it is a miss; outside CHI it is an access fault.
  for (auto addr : {alias, ram | (UINT64_C(1) << 63)}) {
    auto &lookup = pipeline_lookup_in;
    lookup.pbits = {}; lookup.pbits.paddress = ram+16; lookup.pbits.paccess = load;
    lookup.pbits.pwidth = doubleword; lookup.pbits.praw_ubeat = 1;
    lookup.pbits.pbyte_umask = 0xffff; lookup.pvalid = 1; tick_model(); lookup.pvalid = 0;
    pipeline_in.prequest = lookup; pipeline_in.prequest.pvalid = 1;
    pipeline_in.prequest.pbits.paddress = addr+16;
    eval(); CHECK(pipeline_out.presponse.pvalid);
    CHECK(pipeline_out.presponse.pbits.poutcome == (addr == alias ? 0 : 5));
    tick_model(); pipeline_in.prequest.pvalid = 0;
  }
  invalidate_clean(alias, 0x71);
  auto &rejected = core_in.prequest;
  rejected.pbits = {}; rejected.pbits.paddress = alias; rejected.pbits.paccess = load;
  rejected.pvalid = 1;
  eval(); CHECK(core_out.prequest_uaccess_ufault && !core_out.prequest.pready);
  tick_model(); rejected.pvalid = 0;
  // Present first use one edge before an unrelated demand miss takes the
  // train port. The pending sample must wait and retain PA bit 32.
  constexpr unsigned miss = 0x1240;
  std::vector<std::uint64_t> expected{0x1c80/64, 0x1c40/64};
  CHECK(samples(TrainSite, "line") == expected);
  request(miss, load);
  tick_model(); // First probe misses and hands the request to replay.
  tick_model();
  request(ram+16, load);
  CHECK(samples(TrainSite, "line") == expected);
  tick_model(); expected.push_back(miss/64);
  CHECK(samples(TrainSite, "line") == expected);
  tick_model(); expected.push_back(ram/64);
  CHECK(samples(TrainSite, "line") == expected);
  refill(miss, 2, line); response(line[0]); response(line[1]);
  hit(ram+32, load, line[2]);
  tick_model(); CHECK(samples(TrainSite, "line") == expected);
  invalidate_clean(ram, 0x71); request(ram+32, load); refill(ram, 2, line); response(line[2]);
  expected.push_back(ram/64); // Exact invalidation makes reacquisition a new training miss.
  CHECK(samples(TrainSite, "line") == expected);
}

void check_last_slot_reserved(const Line &data) {
  // A miss trains the scripted predictor. Hold DAT past its one-shot offer:
  // the one remaining MSHR is for demand, so don't spend a tag read either.
  request(0x1c00, load);
  const auto demand = accept_request(0x1c00, 2);
  for (unsigned i = 0; i < 40; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
  }
  const auto probes = samples(ProbeSite, "address");
  CHECK(std::find(probes.begin(), probes.end(), 0x11c0) == probes.end());
  for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 1, data[i]);
  response(data[0]);
}

std::vector<std::uint64_t> cycles(unsigned site, const char *field, std::uint64_t value) {
  std::vector<std::uint64_t> result;
  const auto &graph = rheg::graph();
  for (const auto &[ref, node] : graph.nodes)
    if (ref.site == site && graph.field(ref, field).unsigned_value() == value)
      result.push_back(node.cycle);
  return result;
}

void check_hint_handoff(const Line &a, const Line &b) {
  constexpr unsigned hint = base + 64, demand = base + 16;
  request(base, load); refill(base, 2, a); response(a[0]);
  request(hint, load); refill(hint, 2, b); response(b[0]);
  until([] { return core_out.pdrained; });

  // Issue a resident software hint, then route a non-default-locality
  // load through the demand window while the hint result is returning.
  const auto before = cycles(TagSite, "index", 1).size();
  prefetch_in.pbits.poperation = 2;
  prefetch_in.pbits.paddress = hint;
  prefetch_in.pvalid = 1;
  tick_model();
  CHECK(cycles(TagSite, "index", 1).size() == before + 1);
  request(demand, load, {}, 0xffff, true, 0x39, doubleword, atomic_swap, 1);

  // A fresh hint every cycle must not steal the last demand's turn.
  // The very next cycle sees an empty window and may use the hint address.
  until([] { return !cycles(LookupSite, "address", demand).empty(); });
  CHECK(cycles(TagSite, "index", 1).size() == before + 1);
  tick_model();
  prefetch_in.pvalid = 0;
  const auto hints = cycles(TagSite, "index", 1);
  CHECK(hints.size() == before + 2);
  CHECK(hints.back() == cycles(LookupSite, "address", demand).front() + 1);
  response(a[1], 0x39);
  until([] { return core_out.pdrained; });
  CHECK(cycles(LookupSite, "prefetch", 1).size() == 2);
  CHECK(!core_out.presponse.pvalid);
}

void check_prefetch_probe_filters(const Line &a, const Line &b) {
  constexpr std::uint64_t trigger = 0x1cc0, first = 0x1000010c0, next = 0x1180;
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  const auto first_txn = accept_request(first, 2);
  refill_packet(first_txn, 0, 1, a[0]);
  // With only two slots, B must wait for A to preserve demand headroom.
  // A snoop differing only above the resident tag must not discard A.
  invalidate_clean(first | (UINT64_C(1) << 33), 0x73);
  CHECK(cycles(ProbeSite, "address", next).empty()); // Includes first's allocation edge.
  for (unsigned i = 1; i < 4; ++i) refill_packet(first_txn, i, 1, a[i]);
  const auto next_txn = accept_request(next, 2);
  const auto installs = cycles(InstallSite, "index", (first/64)%4);
  CHECK(installs.size() == 2); // Trigger, then first prefetch.
  CHECK(cycles(ProbeSite, "address", next) == std::vector<std::uint64_t>{installs.back()});
  CHECK(cycles(AcquireSite, "address", next) == std::vector<std::uint64_t>{installs.back()+1});

  for (unsigned i = 0; i < 4; ++i) refill_packet(next_txn, i, 1, b[i]);
  until([] { return core_out.pdrained; });
  hit(first+16, load, a[1]); // A was installed at its original high address.
  hit(next, load, b[0]); // First use must not erase the residency proof.
  request(0x1200, load); refill(0x1200, 2, a); response(a[0]); // Unrelated set changes.
  for (unsigned i = 0; i < 8; ++i) tick_model();
  CHECK(cycles(ProbeSite, "address", next).size() == 1);

  auto &snp = chi_in.psnoops;
  chi_in.prequester_uresponses.pready = 0;
  snp.pbits = {}; snp.pbits.paddress = next >> 3; snp.pbits.popcode = 9;
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x72; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x72);
  for (unsigned i = 0; i < 4; ++i) tick_model();
  CHECK(cycles(ProbeSite, "address", next).size() == 1);
  chi_in.prequester_uresponses.pready = 1; tick_model();
  CHECK(cycles(ProbeSite, "address", next).size() == 2); // Reprobe on invalidation itself.
  refill(next, 2, a);
  until([] { return core_out.pdrained; });
  hit(next, load, a[0]);
}

void check_queued_prefetch_use(const Line& a, const Line& b, bool row_bypass) {
  constexpr unsigned trigger = 0x1d00, first = 0x11c0, next = 0x12c0, dst = 0x1040;
  request(trigger, load);
  const auto trigger_txn = accept_request(trigger, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(trigger_txn, i, 2, a[i]); // UniqueClean: the LR below hits.
  response(a[0]);
  // Occupy the slow reply FIFO, not the independent admission-hit storage.
  for (unsigned i = 0; i < 4; ++i) request(trigger, lr, {}, 0xff, false, i);
  // Hold discovery until the one-shot prefetch owns the line. This case
  // tests first use by an already-queued waiter, not demand acquisition.
  request(trigger, lr, {}, 0xff, false, 0xcf);
  if (row_bypass) request(dst, store, a[0], 0xffff, true, 0xd0);
  request(first+16, load, {}, 0xffff, true, 0xd1);
  request(first+32, load, {}, 0xffff, true, 0xd2);
  CHECK(samples(AcquireSite, "address").empty());
  refill(first, 2, b);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  const auto probes = samples(ProbeSite, "address");
  CHECK(std::count(probes.begin(), probes.end(), next) > 0);
  CHECK(samples(TrainSite, "line") == std::vector<std::uint64_t>{trigger/64});
  CHECK(samples(AcquireSite, "address") == std::vector<std::uint64_t>{first});
  for (unsigned i = 0; i < 4; ++i) response(Row{{a[0].words[0], a[0].words[1], 0, 0}}, i);
  response(Row{{a[0].words[0], a[0].words[1], 0, 0}}, 0xcf);
  // No new demand. Both queued loads use the line, but train it only once,
  // even though the receiver is still holding the first reply.
  const auto store_txn = row_bypass ? accept_request(dst, 7) : 0;
  for (unsigned i = 0; i < 16; ++i) tick_model();
  std::vector<std::uint64_t> expected{trigger/64};
  if (row_bypass) expected.push_back(dst/64);
  expected.push_back(first/64);
  CHECK(samples(TrainSite, "line") == expected);
  eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0xd1);
  // With DAT withheld on the older store, only a bypass hit could have
  // supplied the reply. Free its MSHR before asking for another prefetch.
  if (row_bypass) {
    for (unsigned i = 0; i < 4; ++i) refill_packet(store_txn, i, 2, a[i]);
    until([] { return core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0xd0; });
    response({}, 0xd0);
  }
  response(b[1], 0xd1); response(b[2], 0xd2);
  refill(next, 2, a);
  until([] { return core_out.pdrained; });
  CHECK(samples(TrainSite, "line") == expected);
  CHECK((samples(AcquireSite, "address") == std::vector<std::uint64_t>{first, next}));
}

void check_prefetch_disposition(const Line &a, bool full_set) {
  constexpr unsigned trigger = 0x1c00, demand = 0x12c0;
  if (full_set) {
    for (auto addr : {0x10c0u, 0x12c0u}) {
      request(addr, store, a[0]); refill(addr, 7, a); response({});
    }
  }
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  until([] { return !samples(CandidateSite, "line").empty(); });
  if (!full_set) {
    // Authorized same-set demand arrives on the candidate's tag-return edge.
    request(demand, load); refill(demand, 2, a); response(a[0]);
    // Its transient set reservation delays the prefetch instead of dropping it.
    refill(0x11c0, 2, a);
    until([] { return core_out.pdrained; });
    hit(demand, load, a[0]); hit(0x11c0, load, a[0]);
  }
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid); tick_model();
  }
  if (full_set) {
    const auto probes = samples(ProbeSite, "address");
    CHECK(std::find(probes.begin(), probes.end(), 0x11c0) != probes.end());
    hit(0x10c0, load, a[0]); hit(0x12c0, load, a[0]);
  }
}

enum class VictimRace { None, Commit, Drain };

void replace_dirty_sibling(unsigned demand, unsigned dirty, const Line &fill, const Line &victim);
void grant_copyback(unsigned txn, unsigned dbid);
void drain_copyback(unsigned dbid, const Line &line, bool valid, unsigned first);

void check_cleaner_probe_capacity(const Line &a, const Line &b) {
  constexpr unsigned dirty = 0x1040, sibling = 0x1140, trigger = 0x1c00, prediction = 0x11c0;
  quiesce_prefetch = 1;
  request(dirty, store, a[0]); refill(dirty, 7, a); response({});
  request(sibling, load); refill(sibling, 2, b); response(b[0]);
  hit(sibling, load, b[0]);
  request(trigger, load); refill(trigger, 2, b); response(b[0]);

  // Release the queued hint one cycle before the candidate. The cleaner
  // takes the second slot on its return, leaving only the demand reserve.
  until([] { return !samples(BeforeCandidateSite, "line").empty(); });
  tick_model();
  quiesce_prefetch = 0;
  const auto clean = accept_request(dirty, 0x17);
  CHECK(samples(CandidateSite, "line") == std::vector<std::uint64_t>{prediction / 64});
  CHECK(samples(ProbeSite, "address").empty());
  grant_copyback(clean, 0x52);
  drain_copyback(0x52, a, true, 0);
  refill(prediction, 2, b);
  until([] { return core_out.pdrained; });
  CHECK(samples(ProbeSite, "address") == std::vector<std::uint64_t>{prediction});
  hit(dirty, load, a[0]);
  hit(prediction, load, b[0]);
}

void check_resident_handoff(const Line &a, const Line &b, bool second) {
  const unsigned trigger = second ? 0x1dc0 : 0x1d40;
  const unsigned accepted = second ? Accepted1Site : Accepted0Site;
  constexpr unsigned resident = 0x1180, dirty = 0x1280, disjoint = 0x1400;
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  refill(resident, 2, a);
  until([] { return core_out.pdrained; });
  quiesce_prefetch = 1;
  hit(resident, load, a[0]);

  // The allocation that trains a same-set miss must veto the residency
  // shortcut on that edge, even before the new MSHR reserves the set.
  request(dirty, store, b[0]); refill(dirty, 7, b); response({});
  auto trains = cycles(TrainSite, "line", dirty / 64);
  CHECK(trains.size() == 1);
  auto receipts = cycles(accepted, "address", resident);
  auto consumed = [&](auto cycle) {
    return std::find(receipts.begin(), receipts.end(), cycle) != receipts.end();
  };
  CHECK(consumed(trains.front() - 1) && !consumed(trains.front()));

  // Make the dirty sibling cold. Its clean loses to an unrelated demand
  // on the probe return: the losing offer must not suppress the shortcut.
  hit(resident, load, a[0]);
  request(disjoint, load);
  tick_model(); tick_model();
  quiesce_prefetch = 0;
  refill(disjoint, 2, b); response(b[0]);
  until([] { return core_out.pdrained; });
  trains = cycles(TrainSite, "line", disjoint / 64);
  receipts = cycles(accepted, "address", resident);
  CHECK(trains.size() == 1 && consumed(trains.front()));

  // A fresh nomination gets the same port, then a non-installing clean
  // allocation. Only the allocation edge blocks the resident receipt.
  hit(resident, load, a[0]);
  const auto before = cycles(accepted, "address", resident).size();
  tick_model();
  CHECK(cycles(accepted, "address", resident).size() == before + 1);
  tick_model();
  CHECK(cycles(accepted, "address", resident).size() == before + 1);
  grant_copyback(accept_request(dirty, 0x17), 0x52);
  drain_copyback(0x52, b, true, 0);
  until([] { return core_out.pdrained; });
  hit(resident, load, a[0]);
  hit(dirty, load, b[0]);
  CHECK(cycles(AcquireSite, "address", resident).size() == 1);
}

void check_clean_victim(const Line &a, const Line &b, VictimRace race) {
  constexpr unsigned dirty = 0x10c0, clean = 0x12c0, prediction = 0x11c0, trigger = 0x1c00;
  request(dirty, store, b[0]); refill(dirty, 7, a); response({});
  request(clean, load);
  auto txn = accept_request(clean, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 2, a[i]); // UniqueClean
  response(a[0]);
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  if (race != VictimRace::None) {
    // Put either WB commit or the subsequent FIFO drain on the tag-return
    // edge. In both cases the sampled state still says the victim is clean.
    until([] { return !samples(BeforeCandidateSite, "line").empty(); });
    if (race == VictimRace::Commit) tick_model();
    hit(clean, store, b[0], 0xffff, true, false);
    pipeline_in.pcommit = 1; eval(); CHECK(pipeline_out.pcommit_uready);
    tick_model(); pipeline_in.pcommit = 0;
    const auto probes = samples(ProbeSite, "address");
    CHECK(std::find(probes.begin(), probes.end(), prediction) != probes.end());
    // A rejected prediction leaves the metadata port available to the eager
    // cleaner. It may clean the older sibling, never evict the racing store.
    bool cleaned = false, replaced = false;
    for (unsigned i = 0; i < 12; ++i) {
      eval();
      if (chi_out.prequests.pvalid && chi_out.prequests.pbits.popcode == 0x17) {
        CHECK(!cleaned);
        Line expected = a; expected[0] = b[0];
        grant_copyback(accept_request(dirty, 0x17), 0x51);
        drain_copyback(0x51, expected, true, 0);
        cleaned = true;
      } else if (chi_out.prequests.pvalid) {
        CHECK(cleaned && !replaced);
        refill(prediction, 2, a); replaced = true;
      }
      tick_model();
    }
    hit(clean, load, b[0]);
    if (replaced) hit(prediction, load, a[0]);
    else hit(dirty, load, b[0]);
  } else {
    // PLRU prefers the dirty line. Select the *other* way with no copyback.
    txn = accept_request(prediction, 2);
    refill_packet(txn, 1, 1, b[1]);
    request(clean+16, load);
    for (unsigned i = 0; i < 5; ++i) {
      eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid); tick_model();
    }
    for (unsigned i : {0u, 2u, 3u}) refill_packet(txn, i, 1, b[i]);
    // The pending demand misses the evicted tag. Its refill must retain the
    // newly installed prediction and write back the older dirty sibling.
    Line victim = a;
    victim[0] = b[0];
    replace_dirty_sibling(clean, dirty, a, victim);
    response(a[1]);
    hit(prediction, load, b[0]);
  }
}

void check_reserved_victim(const Line &a, const Line &b) {
  // Fill the set with two clean lines. PLRU points at the live reservation;
  // the prefetch must replace the SharedClean sibling without disturbing SC.
  constexpr unsigned reserved = 0x10c0, sibling = 0x12c0, trigger = 0x1c00, predicted = 0x11c0;
  request(reserved, lr, {}, 0xff, false); refill(reserved, 7, a);
  response(Row{{a[0].words[0], a[0].words[1], 0, 0}});
  request(sibling, load); refill(sibling, 2, a); response(a[0]);
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  refill(predicted, 2, b);
  until([] { return core_out.pdrained; });
  hit(predicted+32, load, b[2]);
  CHECK(core_out.preservation_uvalid);
  request(reserved, sc, b[0], 0xff, false); response({});
  hit(reserved, load, Row{{b[0].words[0], b[0].words[1], a[0].words[2], a[0].words[3]}});
}

enum class LoadVictimRace { Selected, NoVictim, Returning };

void check_captured_rows_survive_eviction(const Line &a, const Line &b) {
  constexpr unsigned source = 0x10c0, reserved = 0x12c0, older = 0x1c00, replacement = 0x11c0;
  quiesce_prefetch = 1;
  request(source, load); refill(source, 2, a); response(a[0]);
  request(reserved, lr, {}, 0xff, false); refill(reserved, 7, b);
  response(Row{{b[0].words[0], b[0].words[1], 0, 0}});
  request(older, load, {}, 0xffff, true, 1);
  const auto miss = accept_request(older, 2);
  for (unsigned i = 0; i < 4; ++i) {
    request(source+16*i, load, {}, 0xffff, true, 2+i);
    eval(); CHECK(!core_out.presponse.pvalid);
  }
  tick_model();
  for (unsigned i = 0; i < 4; ++i)
    CHECK(cycles(RowHitSite, "address", source+16*i).size() == 1);
  for (unsigned i = 0; i < 4; ++i) refill_packet(miss, i, 1, b[i]);
  const auto set = (replacement / 64) % 4;
  const auto previous_installs = cycles(InstallSite, "index", set).size();
  quiesce_prefetch = 0;
  refill(replacement, 2, b); // The LR sibling cannot be replaced.
  until([&] {
    CHECK(!core_in.presponse.pready && !chi_out.prequests.pvalid);
    return cycles(InstallSite, "index", set).size() == previous_installs + 1;
  });
  CHECK(cycles(AcquireSite, "address", replacement).size() == 1);
  CHECK(core_out.preservation_uvalid);
  quiesce_prefetch = 1;
  response(b[0], 1);
  for (unsigned i = 0; i < 4; ++i) response(a[i], 2+i);
  // A later request, unlike the saved replies, really does miss.
  request(source, load); refill(source, 2, a); response(a[0]);
}

void check_queued_load_victim(const Line &a, const Line &b, LoadVictimRace race) {
  constexpr unsigned source = 0x10c0, sibling = 0x12c0, trigger = 0x1c00, predicted = 0x11c0;
  constexpr unsigned dst = 0x1040;
  const bool returning = race == LoadVictimRace::Returning;
  const bool pinned = race == LoadVictimRace::NoVictim;
  quiesce_prefetch = pinned;
  if (returning) {
    request(dst, store, b[0]); refill(dst, 7, b); response({});
  }
  request(source, load); refill(source, 2, a); response(a[0]);
  if (race == LoadVictimRace::NoVictim) {
    request(sibling, lr, {}, 0xff, false); refill(sibling, 7, b);
    response(Row{{b[0].words[0], b[0].words[1], 0, 0}});
  } else {
    request(sibling, load); refill(sibling, 2, b); response(b[0]);
  }
  request(trigger, load);
  refill(trigger, 2, b);
  response(b[0]);
  if (returning) {
    // Hold older disjoint stores at the head with ACKs backpressured.
    // Time the admission retry to return on the prediction's tag grant.
    for (unsigned i = 0; i < 5; ++i) request(dst, store, b[0], 0xffff, true, 0x10+i);
    pipeline_lookup_in.pbits.paddress = trigger;
    pipeline_lookup_in.pbits.paccess = load;
    pipeline_lookup_in.pvalid = 1;
    until([] { return !samples(BeforeCandidateSite, "line").empty(); });
    tick_model();
  } else if (pinned) {
    // Hold an ordered LR behind the full slow-reply FIFO. Unlike captured
    // hits, this leaves the younger source row dependent on its cache way.
    for (unsigned i = 0; i < 5; ++i)
      request(sibling, lr, {}, 0xff, false, 0x20+i);
  } else {
    request(trigger, load, {}, 0xffff, true, 1);
    request(trigger+16, load, {}, 0xffff, true, 2);
  }
  request(source+32, load, {}, 0xffff, true, 3);
  if (pinned) {
    for (unsigned i = 0; i < 3; ++i)
      response(Row{{b[0].words[0], b[0].words[1], 0, 0}}, 0x20+i);
    for (unsigned i = 0; i < 8; ++i) tick_model();
    quiesce_prefetch = 0;
  }
  if (returning) pipeline_lookup_in.pvalid = 0;
  if (race == LoadVictimRace::NoVictim) {
    until([&] { return !cycles(ProbeSite, "address", predicted).empty(); });
    for (unsigned i = 0; i < 8; ++i) {
      eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
    }
    CHECK(cycles(AcquireSite, "address", predicted).empty());
  } else {
    refill(predicted, 2, b);
  }
  if (returning) {
    const auto probes = cycles(ProbeSite, "address", predicted);
    const auto hits = cycles(RowHitSite, "address", source+32);
    const auto grants = cycles(AcquireSite, "address", predicted);
    CHECK(!probes.empty() && hits.size() == 1 && grants.size() == 1);
    CHECK(probes.front() == hits.front() && hits.front() < grants.front());
    unsigned acks = 0;
    bool received_load = false;
    core_in.presponse.pready = 1;
    while (acks < 5 || !received_load) {
      until([] { return core_out.presponse.pvalid; });
      const auto &r = core_out.presponse.pbits;
      CHECK(!r.paccess_ufault);
      if (r.pcontext == 3) {
        CHECK(!received_load && r.pdata == a[2]); received_load = true;
      } else {
        CHECK(acks < 5 && r.pcontext == 0x10+acks); ++acks;
      }
      tick_model();
    }
    core_in.presponse.pready = 0;
  } else {
    if (pinned) {
      for (unsigned i = 3; i < 5; ++i)
        response(Row{{b[0].words[0], b[0].words[1], 0, 0}}, 0x20+i);
    } else {
      response(b[0], 1); response(b[1], 2);
    }
    until([] {
      CHECK(!chi_out.prequests.pvalid); // The stalled source must not need a second ReadClean.
      return core_out.presponse.pvalid;
    });
    response(a[2], 3);
  }
  hit(source+48, load, a[3]);
  hit(race == LoadVictimRace::NoVictim ? sibling : predicted, load, b[0]);
}

void check_background_acquisition(const Line &a, const Line &b, PrefetchUse use) {
  constexpr unsigned resident = 0x10c0, other = 0x1040;
  const std::uint64_t predicted = use == PrefetchUse::Discard ? UINT64_C(0x1000010c0) : 0x11c0;
  const unsigned trigger = use == PrefetchUse::Discard ? 0x1c80 : 0x1c00;
  request(resident, load); refill(resident, 2, a); response(a[0]);
  request(trigger, load); refill(trigger, 2, a); response(a[0]);
  const auto bg = accept_request(predicted, 2);

  // No prefetch DAT at all. Even a hit in the other way of its set can retire.
  request(resident+16, load, {}, 0xffff, true, 1); response(a[1], 1);
  request(other+32, load, {}, 0xffff, true, 2);
  const auto demand = accept_request(other, 2);
  CHECK(demand != bg);
  for (unsigned i = 0; i < 4; ++i) refill_packet(demand, i, 1, b[i]);
  response(b[2], 2);
  // A later read of a different row proves the demand installed, rather than
  // merely forwarding its critical word while blocked behind the prefetch.
  request(other+48, load, {}, 0xffff, true, 5); response(b[3], 5);
  eval(); CHECK(!core_out.pdrained && !chi_out.prequests.pvalid);

  const auto training = [&] {
    const auto lines = samples(TrainSite, "line");
    return std::count(lines.begin(), lines.end(), predicted/64);
  };
  CHECK(training() == 0);
  if (use == PrefetchUse::LateHit || use == PrefetchUse::Store) {
    if (use == PrefetchUse::Store) request(predicted, store, b[0]);
    else {
      request(other, load, {}, 0xffff, true, 6);
      request(other+16, load, {}, 0xffff, true, 7);
      for (unsigned i = 0; i < 8; ++i) tick_model();
      eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 6);
    }
    for (unsigned i = 0; i < 4; ++i) refill_packet(bg, i, 1, a[i]); // SharedClean
    if (use == PrefetchUse::Store) {
      refill(predicted, 7, a); // The read acquisition is not write permission.
      response({}); hit(predicted, load, b[0]);
      CHECK(training() == 1); // Store use, not a second sample for the permission upgrade.
    } else {
      until([] { return chi_out.prequester_uresponses.pvalid; });
      CHECK(chi_out.prequester_uresponses.pbits.popcode == 2); // CompAck with core reply blocked.
      tick_model();
      response(b[0], 6); response(b[1], 7);
      until([] { return core_out.pdrained; });
      CHECK(training() == 0);
      hit(predicted, load, a[0]); hit(predicted+16, load, a[1]);
      CHECK(training() == 1);
    }
    return;
  }
  request(predicted+16, load, {}, 0xffff, true, 3);
  request(predicted+48, load, {}, 0xffff, true, 4);
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid); tick_model();
  }
  refill_packet(bg, 1, 1, a[1]);
  CHECK(training() == 1);
  if (use == PrefetchUse::Discard) {
    invalidate_clean(predicted, 0x53);
  }
  for (unsigned i : {0u, 3u, 2u}) refill_packet(bg, i, 1, a[i]);
  if (use == PrefetchUse::Discard) refill(predicted, 2, b); // Must reacquire, never publish stale DAT.
  const auto &expected = use == PrefetchUse::Discard ? b : a;
  response(expected[1], 3); response(expected[3], 4);
  until([] { return core_out.pdrained; });
  CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid && training() == 1);
}

void retry_response(unsigned opcode, unsigned txn, unsigned credit) {
  auto &r = chi_in.presponses;
  r.pbits = {}; r.pbits.popcode = opcode; r.pbits.ptxn_uid = txn;
  r.pbits.psrc_uid = 1; r.pbits.ptgt_uid = 3; r.pbits.ppcrd_utype = credit;
  r.pvalid = 1;
  until([] { return chi_out.presponses.pready; });
  tick_model(); r.pvalid = 0;
}

void check_overlapping_loads(const Line &a, const Line &b, bool reverse) {
  // Same bank parity but distinct sets. Four A waiters and two B waiters
  // must consume just two CHI requests, each retaining its own byte offset.
  constexpr unsigned other = base + 128;
  request(base, load, {}, 0xffff, true, 0x10);
  const auto ta = accept_request(base, 2);
  for (unsigned i = 1; i < 4; ++i)
    request(base + 16*i, load, {}, 0xffff, true, 0x10+i);
  request(other + 16, load, {}, 0xffff, true, 0x20);
  const auto tb = accept_request(other, 2);
  CHECK(ta != tb);
  request(other + 48, load, {}, 0xffff, true, 0x21);
  if (reverse) {
    // Untagged grants in the opposite order to tagged RetryAcks.
    retry_response(7, 0, 5); retry_response(7, 0, 6);
    retry_response(3, ta, 6); retry_response(3, tb, 5);
    until([] { return chi_out.prequests.pvalid; });
    CHECK(!chi_out.prequests.pbits.pallow_uretry && chi_out.prequests.pbits.ppcrd_utype == 6);
    CHECK(accept_request(base, 2) == ta);
    until([] { return chi_out.prequests.pvalid; });
    CHECK(!chi_out.prequests.pbits.pallow_uretry && chi_out.prequests.pbits.ppcrd_utype == 5);
    CHECK(accept_request(other, 2) == tb);
  }
  for (unsigned i : {2u, 0u, 3u, 1u})
    refill_packet(reverse ? tb : ta, i, 1, (reverse ? b : a)[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.popcode == 2); // CompAck before the other line returns
  if (!reverse) refill_packet(tb, 1, 1, b[1]);
  for (unsigned i = 0; i < 8; ++i) {
    eval();
    CHECK(!core_out.pdrained && !chi_out.prequests.pvalid);
    if (reverse) CHECK(!core_out.presponse.pvalid);
    tick_model();
  }
  if (!reverse) {
    // B's first row (set 2, row 1) writes on the edge A publishes. B's
    // partial line stays invisible while A's waiting loads replay in order.
    const auto installed = cycles(InstallSite, "index", 0);
    CHECK(installed.size() == 1 && installed == cycles(FillSite, "index", 9));
    CHECK(cycles(InstallSite, "index", 2).empty());
    for (unsigned i = 0; i < 4; ++i) response(a[i], 0x10+i);
    eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
  }
  for (unsigned i : {1u, 3u, 0u, 2u})
    if (reverse || i != 1) refill_packet(reverse ? ta : tb, i, 1, (reverse ? a : b)[i]);
  if (reverse) for (unsigned i = 0; i < 4; ++i) response(a[i], 0x10+i);
  response(b[1], 0x20); response(b[3], 0x21);
  eval(); CHECK(core_out.pdrained && !chi_out.prequests.pvalid);
  const auto &graph = rheg::graph();
  std::set<unsigned> rows;
  for (const auto &[parent, child] : graph.edges) {
    if (child.site != FillSite) continue;
    const auto row = graph.field(child, "index").unsigned_value();
    CHECK(row < 4 || (row >= 8 && row < 12));
    CHECK(rows.insert(row).second);
    CHECK(graph.field(parent, "address").unsigned_value() == (row < 4 ? base : other));
  }
  CHECK(rows.size() == 8);
  // Four A rows and two B rows, even with CHI retries, are only two acquisitions.
  const std::vector<std::uint64_t> expected_lines{base/64, other/64};
  CHECK(samples(TrainSite, "line")==expected_lines);
}

void check_demand_window(const Line &a, Line b) {
  constexpr unsigned dst = base + 64;
  request(dst, lr, {}, 0xff, false);
  refill(dst, 7, b);
  response(Row{{b[0].words[0], b[0].words[1], 0, 0}});

  // Retain the leader outside the FIFO. A same-line waiter at its head
  // prevents any following request from retiring until DAT is released.
  request(base, load, {}, 0xffff, true, 0);
  const auto txn = accept_request(base, 2);
  request(base + 16, load, {}, 0xffff, true, 1);
  constexpr unsigned first_load_tag = 2 + write_slots;
  for (unsigned i = 0; i < write_slots; ++i) {
    Row value{};
    const auto row = i % 4, lane = i / 4;
    b[row].words[lane] = value.words[lane] = 0xa5000000u + i;
    request(dst + 16*row, store, value, 0xf << (4*lane), true, 2+i);
  }
  auto check_full = [&](unsigned op) {
    auto &req = core_in.prequest;
    req.pbits.praw_ubeat = op == load || op == store;
    req.pbits.paccess = op; req.pvalid = virtual_lookup_in.pvalid = 1;
    virtual_lookup_in.pbits = req.pbits.paddress;
    for (unsigned stall = 0; stall < 3; ++stall) {
      eval(); CHECK(!core_out.prequest.pready && !core_out.presponse.pvalid);
      tick_model();
    }
    req.pvalid = virtual_lookup_in.pvalid = 0;
  };
  // One waiter already occupies a replay slot. The ingress register can
  // still own one final lookup even when its same-line spill must wait.
  constexpr unsigned remaining = replay_slots - write_slots;
  check_full(store);
  check_full(amo);
  check_full(sc);
  eval(); CHECK(!cached_load_blocked && cached_store_blocked);
  for (unsigned i = 0; i < remaining; ++i)
    request(dst + 16*(i%4), load, {}, 0xffff, true, first_load_tag+i);
  check_full(load);
  eval(); CHECK(cached_load_blocked && cached_store_blocked);
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 1, a[i]);
  // The two forwarded rows and the following stores have separate reply
  // queues. Check the accepted transfer, not a stalled arbitration winner.
  unsigned loads = 0, acks = 0;
  for (unsigned n = 0; n < 256 && (loads < 2 || acks < write_slots); ++n) {
    core_in.presponse.pready = n % 3 == 2;
    eval();
    if (core_in.presponse.pready && core_out.presponse.pvalid) {
      const auto &r = core_out.presponse.pbits;
      CHECK(!r.paccess_ufault);
      if (r.pcontext < 2) {
        CHECK(loads < 2 && r.pcontext == loads && r.pdata == a[loads]); ++loads;
      } else {
        CHECK(acks < write_slots && r.pcontext == 2+acks && r.pdata == Row{}); ++acks;
      }
    }
    tick_model();
  }
  CHECK(loads == 2 && acks == write_slots);
  core_in.presponse.pready = 0;
  // Refill released physical slots while older loads still occupy the ring.
  request(dst, load, {}, 0xffff, true, 0x40);
  request(dst+16, load, {}, 0xffff, true, 0x41);
  for (unsigned i = 0; i < remaining; ++i) response(b[i%4], first_load_tag+i);
  response(b[0], 0x40); response(b[1], 0x41);
  until([] { return core_out.pdrained; });
  request(dst, store, a[0], 0xffff, true, 17); response({}, 17);
  request(dst, load, {}, 0xffff, true, 18); response(a[0], 18);
}

void check_invalidated_head(const Line &a, const Line &b) {
  constexpr unsigned cached = base+64, other = base+128;
  request(cached, load); refill(cached, 2, a); response(a[0]);
  request(base, load, {}, 0xffff, true, 1);
  const auto first = accept_request(base, 2);
  request(cached+16, load, {}, 0xffff, true, 2);
  request(other, load, {}, 0xffff, true, 3);
  const auto last = accept_request(other, 2);
  CHECK(cycles(RowHitSite, "address", cached+16).size() == 1);
  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = cached >> 3; snp.pbits.popcode = 9; // SnpCleanInvalid
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x53; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x53);
  tick_model();
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 1, a[i]);
  response(a[0], 1);
  // Invalidation cannot revoke bytes already observed by a completed read.
  response(a[1], 2);
  for (unsigned i = 0; i < 8; ++i) { eval(); CHECK(!core_out.presponse.pvalid); tick_model(); }
  for (unsigned i = 0; i < 4; ++i) refill_packet(last, i, 1, a[i]);
  response(a[0], 3);
  request(cached+16, load); refill(cached, 2, b); response(b[1]);
}

enum class ReplayRace { None, Reuse, Downgrade };

void check_certified_read_overlap(const Line &a, const Line &b, bool different_row) {
  constexpr unsigned src = base + 64;
  const unsigned row = different_row ? 2 : 1;
  request(base, store, a[0], 0xffff, true, 1);
  const auto held = accept_request(base, 7);
  request(src+16, load, {}, 0xffff, true, 2);
  const auto fill = accept_request(src, 2);
  request(src+16*row, load, {}, 0xffff, true, 3);
  for (unsigned i = 0; i < 4; ++i) refill_packet(fill, i, 1, b[i]);
  until([] { return !samples(InstallSite, "index").empty(); });
  // The last arrival needs its own tag lookup. The held store lets the
  // classifier inspect it while the first certified read returns.
  request(src+16*row, load, {}, 0xffff, true, 4);
  response(b[1], 2); response(b[row], 3); response(b[row], 4);
  const auto &g = rheg::graph();
  bool overlapped = false;
  for (const auto &[hit, reply] : g.edges) {
    if (hit.site != RowHitSite || reply.site != ReplySite ||
        g.field(reply, "context").unsigned_value() != 2) continue;
    const auto &h = g.nodes.at(hit);
    for (const auto &[lookup, l] : g.nodes) {
      if (lookup.site != LookupSite || h.cycle != l.cycle) continue;
      const auto accessed = g.field(lookup, "address").unsigned_value();
      const auto returned = g.field(hit, "address").unsigned_value();
      if (accessed == src+16*row && returned == src+16)
        overlapped = true;
    }
  }
  CHECK(overlapped);
  for (unsigned i = 0; i < 4; ++i) refill_packet(held, i, 2, a[i]);
  response({}, 1);
  until([] { return core_out.pdrained; });
}

void check_installed_store(const Line &a, const Line &b) {
  constexpr unsigned line = base + 64;
  request(base, load, {}, 0xffff, true, 1);
  const auto leader = accept_request(base, 2);
  request(line, store, b[2], 0xffff, true, 2);
  refill(line, 7, a);
  until([] { return !samples(InstallSite, "index").empty(); });
  const auto before = samples(TagSite, "index");
  for (unsigned i = 0; i < 4; ++i) refill_packet(leader, i, 1, a[i]);
  bool data = false, ack = false;
  core_in.presponse.pready = 1;
  while (!data || !ack) {
    until([] { return core_out.presponse.pvalid; });
    const auto &r = core_out.presponse.pbits;
    if (r.pcontext == 1) { CHECK(!data && r.pdata == a[0]); data = true; }
    else { CHECK(r.pcontext == 2 && !ack && r.pdata == Row{}); ack = true; }
    tick_model();
  }
  core_in.presponse.pready = 0;
  const auto after = samples(TagSite, "index");
  CHECK(std::count(before.begin(), before.end(), 1) == std::count(after.begin(), after.end(), 1));
  hit(line, load, b[2]);
}

void check_installed_way(const Line &a, const Line &b, ReplayRace race) {
  constexpr unsigned line = base + 64, replacement = line + 256;
  // A keeps all younger loads in the window while B publishes and its
  // acquisition slot is released. No waiter can consume an installing row.
  request(base, load, {}, 0xffff, true, 1);
  const auto first = accept_request(base, 2);
  request(line, load, {}, 0xffff, true, 2);
  const auto second = accept_request(line, 2);
  request(line+16, race == ReplayRace::Downgrade ? store : load, b[3], 0xffff, true, 3);
  if (race == ReplayRace::None) request(line+32, load, {}, 0xffff, true, 4);
  for (unsigned i = 0; i < 4; ++i) refill_packet(second, i, 2, b[i]);
  until([] { return !samples(InstallSite, "index").empty(); });
  if (race == ReplayRace::Reuse) {
    invalidate_clean(line, 0x51);
    // Both publications select the first invalid way in this otherwise
    // empty set. The old descriptor must never read the replacement bytes.
    request(replacement, load, {}, 0xffff, true, 4);
    refill(replacement, 2, a);
    until([] { return samples(InstallSite, "index").size() == 2; });
  } else if (race == ReplayRace::Downgrade) {
    auto &snp = chi_in.psnoops;
    snp.pbits = {}; snp.pbits.paddress = line >> 3; snp.pbits.popcode = 2; // SnpClean
    snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x52; snp.pvalid = 1;
    until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x52);
    tick_model();
  }
  const auto reads = [] {
    const auto tags = samples(TagSite, "index");
    const auto demand = samples(DemandTagSite, "index");
    return std::count(tags.begin(), tags.end(), 1) + std::count(demand.begin(), demand.end(), 1);
  };
  const auto before = reads();
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 1, a[i]);
  for (unsigned i = 0; i < 10; ++i) {
    eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 1);
    tick_model();
  }
  response(a[0], 1);
  if (race == ReplayRace::Reuse) {
    refill(line, 2, b);
    response(b[0], 2); response(b[1], 3); response(a[0], 4);
  } else if (race == ReplayRace::Downgrade) {
    response(b[0], 2);
    const auto upgrade = accept_request(line, 7);
    for (unsigned i = 0; i < 5; ++i) { eval(); CHECK(!core_out.presponse.pvalid); tick_model(); }
    for (unsigned i = 0; i < 4; ++i) refill_packet(upgrade, i, 2, b[i]);
    response({}, 3); hit(line+16, load, b[3]);
  } else {
    response(b[0], 2); response(b[1], 3); response(b[2], 4);
    CHECK(reads() == before);
  }
  until([] { return core_out.pdrained; });
}

void check_refill_forwarding(Line a, bool probe) {
  a[1].words[1] = 0x800000ab;
  request(base, load, {}, 0xffff, true, 1);
  const auto ta = accept_request(base, 2);
  request(base + 20, load, {}, 0xf0, false, 2, word);
  request(base + 32, load, {}, 0xffff, true, 3);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  // An out-of-order waiter beat cannot pass the demand. It must be replayed.
  refill_packet(ta, 2, 1, a[2]);
  for (unsigned i = 0; i < 4; ++i) { eval(); CHECK(!core_out.presponse.pvalid); tick_model(); }
  refill_packet(ta, 0, 1, a[0]);
  response(a[0], 1); // No last DAT or CompAck yet.
  if (probe) {
    auto &snp = chi_in.psnoops;
    snp.pbits = {}; snp.pbits.paddress = base >> 3; snp.pbits.popcode = 3; // SnpOnce
    snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x56; snp.pvalid = 1;
    until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x56);
    CHECK(chi_out.prequester_uresponses.pbits.presp == 0); // Invalid, not SharedClean.
    tick_model();
  }
  refill_packet(ta, 1, 1, a[1]);
  const Row scalar{{0x800000ab, 0xffffffff, 0, 0}};
  if (!probe) response(scalar, 2);
  for (unsigned i = 0; i < 5; ++i) {
    eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained && !chi_out.prequester_uresponses.pvalid);
    tick_model();
  }
  refill_packet(ta, 3, 1, a[3]);
  if (probe) response(scalar, 2);
  response(a[2], 3);
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);
  const auto &graph = rheg::graph();
  unsigned replies = 0;
  for (const auto &[ref, node] : graph.nodes) {
    if (ref.site != ReplySite) continue;
    const auto ctx = graph.field(ref, "context").unsigned_value();
    CHECK(ctx == ++replies);
    const bool forwarded = ctx == 1 || (ctx == 2 && !probe);
    unsigned parents = 0;
    for (const auto &[parent, child] : graph.edges) {
      if (child.site != ref.site || child.sequence != ref.sequence) continue;
      ++parents;
      CHECK(forwarded ? parent.site == FillSite : (parent.site == ResolveSite || parent.site == ReplaySite));
      if (forwarded) CHECK(graph.field(parent, "index").unsigned_value() == ctx - 1);
      else CHECK(graph.field(parent, "address").unsigned_value() == base + (ctx == 2 ? 20 : 32));
    }
    CHECK(parents == 1);
  }
  CHECK(replies == 3);
}

void check_replay_load_credits(const Line &a, const Line &b, bool block) {
  constexpr unsigned cached = base+64, other = base+128;
  request(cached, load); refill(cached, 2, b); response(b[0]);
  request(base+48, load, {}, 0xffff, true, 3);
  const auto leader = accept_request(base, 2);
  // Capture four hits behind the ordered miss; keep a second MSHR busy
  // throughout delivery, exactly as for rows 4..7 in vec-memcpy.
  for (unsigned i = 0; i < 4; ++i)
    request(cached+16*i, load, {}, 0xffff, true, 4+i);
  request(other, load, {}, 0xffff, true, 8);
  const auto outstanding = accept_request(other, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(leader, i, 1, a[i]);
  core_in.presponse.pready = 1;
  until([] { return core_out.presponse.pvalid; });
  CHECK(core_out.presponse.pbits.pcontext == 3 && core_out.presponse.pbits.pdata == a[3]);
  tick_model();
  until([] { return core_out.presponse.pvalid; });
  const auto row6_reads = [] {
    const auto &graph = rheg::graph();
    unsigned reads = 0;
    for (const auto &[ref, node] : graph.nodes)
      if ((ref.site == DemandReadSite || ref.site == ReadSite) && !graph.field(ref, "write").unsigned_value()
          && graph.field(ref, "index").unsigned_value() == 6) ++reads;
    return reads;
  };
  for (unsigned i = 0; i < 4; ++i) {
    if (block && i == 0) {
      core_in.presponse.pready = 0;
      const auto first_read = row6_reads();
      for (unsigned n = 0; n < 8; ++n) {
        eval();
        CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 4);
        CHECK(core_out.presponse.pbits.pdata == b[0]);
        tick_model();
      }
      // With the older reply stalled, row 6 must not poll SRAM.
      CHECK(row6_reads() == first_read);
      core_in.presponse.pready = 1;
    }
    if (block) until([] { return core_out.presponse.pvalid; });
    eval();
    // Without backpressure there must not be a bubble before row 6.
    CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 4+i);
    CHECK(!core_out.presponse.pbits.paccess_ufault && core_out.presponse.pbits.pdata == b[i]);
    tick_model();
  }
  core_in.presponse.pready = 0;
  eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
  CHECK(row6_reads() == 1);
  CHECK(cycles(RowHitSite, "address", cached+32).size() == 1);
  for (unsigned i = 0; i < 4; ++i) refill_packet(outstanding, i, 1, a[i]);
  response(a[0], 8);
  until([] { return core_out.pdrained; });
}

void check_hit_after_forwarded_leader(const Line &a, const Line &b) {
  constexpr unsigned cached = base + 64;
  request(cached, load); refill(cached, 2, b); response(b[0]);
  request(base, load, {}, 0xffff, true, 1);
  const auto acquiring = accept_request(base, 2);
  request(cached + 16, load, {}, 0xffff, true, 2);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  refill_packet(acquiring, 0, 1, a[0]);
  response(a[0], 1);
  response(b[1], 2);
  eval(); CHECK(!core_out.pdrained);
  for (unsigned i = 1; i < 4; ++i) refill_packet(acquiring, i, 1, a[i]);
  until([] { return core_out.pdrained; });
}

void check_same_set_replay(const Line &a, const Line &b) {
  constexpr unsigned sibling = base+256, missing = base+512;
  request(sibling, load); refill(sibling, 2, b); response(b[0]);
  request(base, load, {}, 0xffff, true, 1);
  const auto owner = accept_request(base, 2);
  refill_packet(owner, 0, 1, a[0]);
  response(a[0], 1);

  // Force a resident load into the window with an unrelated pending snoop.
  // Once the snoop clears, the service lookup must finish before the fill.
  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = (base+64) >> 3; snp.pbits.popcode = 9;
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x55; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  request(sibling+16, load, {}, 0xffff, true, 2);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x55);
  tick_model();
  response(b[1], 2);
  CHECK(cycles(ReplaySite, "address", sibling+16).size() == 1);

  // A different tag with no hit may try once, not poll or allocate a
  // second way while the first replacement is still in progress.
  const auto before = cycles(TagSite, "index", 0).size();
  request(missing, load, {}, 0xffff, true, 3);
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid);
    tick_model();
  }
  CHECK(cycles(TagSite, "index", 0).size() == before+1);
  for (unsigned i = 1; i < 4; ++i) refill_packet(owner, i, 1, a[i]);
  refill(missing, 2, b); response(b[0], 3);
}

void check_prefetch_publication_credit(const Line &a, const Line &b) {
  auto publish_delay = [&](unsigned address) {
    reset = 1; tick_model(); reset = 0;
    constexpr unsigned trigger = 0x1c00, predicted = 0x11c0;
    request(trigger, load); refill(trigger, 2, a);
    // Keep the demand response in the slow FIFO through publication.
    until([] { return core_out.presponse.pvalid; });
    refill(predicted, 2, b);
    auto &lookup = pipeline_lookup_in;
    lookup.pbits = {}; lookup.pbits.paccess = load; lookup.pbits.paddress = address;
    lookup.pvalid = 1;
    until([] { return !cycles(InstallSite, "index", 3).empty(); });
    lookup.pvalid = 0;
    const auto installed = cycles(InstallSite, "index", 3);
    const auto last_row = cycles(FillSite, "index", 14);
    CHECK(installed.size() == 1 && last_row.size() == 1);
    const auto set = (address / 64) % 4;
    const auto reads = cycles(DemandTagSite, "index", set);
    CHECK(std::find(reads.begin(), reads.end(), installed.front() - 1) != reads.end());
    CHECK((std::find(reads.begin(), reads.end(), installed.front()) != reads.end()) == (set != 3));
    response(a[0]);
    until([] { return core_out.pdrained; });
    CHECK(!core_out.presponse.pvalid);
    hit(predicted, load, b[0]);
    return installed.front() - last_row.front();
  };
  // Refill sends row 2 last. Only a matching tag bank can delay the
  // install, and even sustained speculative demand may borrow just once.
  const auto disjoint = publish_delay(0x1040);
  CHECK(publish_delay(0x10c0) == disjoint + 1);
}

void check_ordered_refill_credit(const Line &a, const Line &b) {
  // LR cannot forward a critical row or use admission-hit storage. Stall
  // the first reply so the second install takes the last slow FIFO slot.
  request(base, lr, {}, 0xff, false, 1);
  refill(base, 7, a);
  until([] { return core_out.presponse.pvalid; });
  request(base + 64, lr, {}, 0xff, false, 2);
  const auto txn = accept_request(base + 64, 7);
  request(base + 32, load, {}, 0xffff, true, 3);
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 2, b[i]);
  until([] { return !cycles(InstallSite, "index", 1).empty(); });

  // The queued row must wait for a dequeue. A disjoint fresh hit can
  // still capture its bytes on return, but cannot pass any older reply.
  const auto reads = [] {
    return cycles(ReadSite, "index", 2).size() + cycles(DemandReadSite, "index", 2).size();
  };
  const auto before = reads();
  constexpr unsigned fresh = base + 64 + 16;
  request(fresh, load, {}, 0xffff, true, 4);
  tick_model();
  CHECK(cycles(RowHitSite, "address", fresh).size() == 1);
  for (unsigned i = 0; i < 6; ++i) {
    eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 1);
    tick_model();
  }
  CHECK(reads() == before);
  response(Row{{a[0].words[0], a[0].words[1], 0, 0}}, 1);
  eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 2);
  response(Row{{b[0].words[0], b[0].words[1], 0, 0}}, 2);
  response(a[2], 3);
  response(b[1], 4);
  CHECK(reads() == before + 1);
  CHECK(cycles(RowHitSite, "address", fresh).size() == 1);
  until([] { return core_out.pdrained; });
  CHECK(!core_out.presponse.pvalid);
}

void check_full_forward_responses(const Line &a, const Line &b) {
  request(base, load, {}, 0xffff, true, 1);
  const auto ta = accept_request(base, 2);
  request(base + 16, load, {}, 0xffff, true, 2);
  request(base + 32, load, {}, 0xffff, true, 3);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
  // With both response slots occupied, CHI can still acknowledge and install.
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.popcode == 2);
  tick_model();
  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = base >> 3; snp.pbits.popcode = 9;
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x57; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x57); tick_model();
  response(a[0], 1); response(a[1], 2);
  // The third waiter never received a row. Its lookup sees the invalidation.
  refill(base, 2, b); response(b[2], 3);
  until([] { return core_out.pdrained; });
  CHECK(!core_out.presponse.pvalid);
}

void check_mshr_reuse(const Line &a, const Line &b, bool b_first) {
  constexpr unsigned addr_b = base + 128, addr_c = base + 64;
  request(base + 16, load, {}, 0xffff, true, 0xa1);
  const auto ta = accept_request(base, 2);
  request(addr_b + 32, load, {}, 0xffff, true, 0xb2);
  const auto tb = accept_request(addr_b, 2);
  CHECK(ta != tb);
  request(addr_b + 16, load, {}, 0xffff, true, 0xb1);
  request(addr_c + 48, load, {}, 0xffff, true, 0xc3);
  const auto c_tag_reads = [&] {
    unsigned reads = 0;
    const auto &graph = rheg::graph();
    for (const auto &[ref, node] : graph.nodes)
      if (ref.site == TagSite && graph.field(ref, "index").unsigned_value() == (addr_c / 64) % 4)
        ++reads;
    return reads;
  };
  until([&] { return c_tag_reads() == 1; });
  const std::vector<std::uint64_t> full_lines{base/64, addr_b/64};
  for (unsigned i = 0; i < 20; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid);
    tick_model();
    CHECK(c_tag_reads() == 1);
    CHECK(samples(TrainSite, "line")==full_lines);
  }
  for (unsigned i : {1u, 0u, 3u, 2u})
    refill_packet(b_first ? tb : ta, i, 1, (b_first ? b : a)[i]);
  const auto tc = accept_request(addr_c, 2);
  CHECK(tc == (b_first ? tb : ta));
  CHECK(c_tag_reads() == 2);
  const std::vector<std::uint64_t> released_lines{base/64, addr_b/64, addr_c/64};
  CHECK(samples(TrainSite, "line")==released_lines);
  for (unsigned i : {2u, 3u, 0u, 1u})
    refill_packet(tc, i, 1, a[3-i]);
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.pdrained);
    if (b_first) CHECK(!core_out.presponse.pvalid);
    tick_model();
  }
  for (unsigned i = 0; i < 4; ++i)
    refill_packet(b_first ? ta : tb, i, 1, (b_first ? a : b)[i]);
  response(a[1], 0xa1); response(b[2], 0xb2);
  response(b[1], 0xb1); response(a[0], 0xc3);
  eval(); CHECK(core_out.pdrained && !chi_out.prequests.pvalid);
  if (b_first) {
    // B led an acquisition, B+16 joined it, and C reused B's physical MSHR
    // before either B demand could retire. A warm repeat did not wait on B.
    request(addr_b + 32, load); response(b[2]);
    const auto &graph = rheg::graph();
    std::set<rheg::Ref> acquisitions;
    for (const auto &[parent, child] : graph.edges)
      if (child.site == FillSite) acquisitions.insert(parent);
    std::multiset<unsigned> waited;
    for (const auto &[parent, lookup] : graph.edges) {
      if (!acquisitions.count(parent) || lookup.site != LookupSite) continue;
      const auto addr = graph.field(lookup, "address").unsigned_value();
      CHECK(graph.field(parent, "address").unsigned_value() == (addr & ~63ULL));
      bool resolved = false;
      for (const auto &[src, dst] : graph.edges)
        if (src.site == lookup.site && src.sequence == lookup.sequence && (dst.site == ResolveSite || dst.site == ReplaySite))
          resolved |= graph.field(dst, "hit").unsigned_value() != 0;
      CHECK(resolved);
      waited.insert(addr);
    }
    const std::multiset<unsigned> expected{addr_b + 16, addr_b + 32, addr_c + 48};
    CHECK(waited == expected);
  }
  CHECK(samples(TrainSite, "line")==released_lines);
}

void check_miss_barrier(const Line &a, const Line &b, bool reservation_barrier) {
  const unsigned middle = base + (reservation_barrier ? 64 : 256);
  constexpr unsigned last = base + 128;
  request(base, load, {}, 0xffff, true, 1);
  const auto ta = accept_request(base, 2);
  request(middle, reservation_barrier ? lr : load, {}, reservation_barrier ? 0xff : 0xffff, !reservation_barrier, 2);
  request(last + 32, load, {}, 0xffff, true, 3);
  // An LR is a barrier; with only one spare MSHR, discovery cannot take
  // the last slot while the middle demand waits for A's set either.
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid);
    tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
  response(a[0], 1);
  until([] { return chi_out.prequests.pvalid; });
  const bool last_first = chi_out.prequests.pbits.paddress == last;
  if (last_first) {
    CHECK(!reservation_barrier);
    refill(last, 2, a);
    eval(); CHECK(!core_out.presponse.pvalid);
  }
  refill(middle, reservation_barrier ? 7 : 2, b);
  response(reservation_barrier ? Row{{b[0].words[0], b[0].words[1], 0, 0}} : b[0], 2);
  if (!last_first) refill(last, 2, a);
  response(a[2], 3);
}

void check_store_miss_admission(Line a, Line b, bool invalidate) {
  constexpr unsigned addr_b = base+64, addr_c = base+128;
  const Row patch{{0x11112222, 0x33334444, 0x55556666, 0x77778888}};
  request(base, store, patch, 0x000f, true, 1);
  const auto ta = accept_request(base, 7);
  request(base, store, patch, 0x00f0, true, 2);
  request(base+16, store, patch, 0x0f00, true, 3);
  request(addr_b, store, patch, 0xf000, true, 4);
  const auto tb = accept_request(addr_b, 7);
  CHECK(ta != tb);
  request(addr_c, load, {}, 0xffff, true, 5);
  for (unsigned i : {1u, 3u, 2u, 0u}) refill_packet(tb, i, 2, b[i]);
  const auto tc = accept_request(addr_c, 2);
  CHECK(tc == tb && !core_out.presponse.pvalid);
  for (unsigned i = 0; i < 4; ++i) refill_packet(tc, i, 1, a[i]);
  for (unsigned i = 0; i < 10; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid && !core_out.pdrained);
    tick_model();
  }
  if (invalidate) {
    // SnpOnce proves B is resident and clean; SnpCleanInvalid then removes it.
    for (unsigned opcode : {3u, 9u}) {
      auto &snp = chi_in.psnoops;
      snp.pbits = {}; snp.pbits.paddress = addr_b >> 3; snp.pbits.popcode = opcode;
      snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x53; snp.pvalid = 1;
      until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
      until([] { return chi_out.prequester_uresponses.pvalid; });
      const auto &rsp = chi_out.prequester_uresponses.pbits;
      CHECK(rsp.ptxn_uid == 0x53 && rsp.presp == (opcode == 3 ? 2 : 0));
      CHECK(!chi_out.prequest_udata.pvalid && !core_out.presponse.pvalid);
      tick_model();
    }
    b[0] = a[2]; // Reacquire different bytes supplied by the new owner.
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 2, a[i]);
  response({}, 1); response({}, 2); response({}, 3);
  if (invalidate) refill(addr_b, 7, b);
  response({}, 4); response(a[0], 5);
  a[0].words[0] = patch.words[0]; a[0].words[1] = patch.words[1];
  a[1].words[2] = patch.words[2]; b[0].words[3] = patch.words[3];
  snoop_dirty_line(base, a, 0x54);
  snoop_dirty_line(addr_b, b, 0x55);
  eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid && core_out.pdrained);
}

void check_head_load_during_compack(const Line &a, const Line &b, bool same_set) {
  const unsigned filling = base + (same_set ? 256 : 64);
  request(base, load); refill(base, 2, a); response(a[0]);
  until([] { return core_out.pdrained; });
  chi_in.prequester_uresponses.pready = 0;
  request(filling, load, {}, 0xffff, true, 1);
  refill(filling, 2, b);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  response(b[0], 1);

  // Deny the admission bank for one cycle. A retry can still use the
  // resident sibling while the other way waits for CompAck.
  const auto tags_before = cycles(DemandTagSite, "index", (base / 64) % 4).size();
  const auto service_before = cycles(TagSite, "index", (base / 64) % 4).size();
  pipeline_lookup_in.pbits = {};
  pipeline_lookup_in.pbits.paddress = base + 128 + 16; // Same data bank as base+16.
  pipeline_lookup_in.pbits.paccess = load;
  pipeline_lookup_in.pvalid = 1;
  request(base+16, load, {}, 0xffff, true, 2);
  eval(); CHECK(cached_load_blocked);
  tick_model(); pipeline_lookup_in.pvalid = 0;
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(chi_out.prequester_uresponses.pvalid);
    CHECK(chi_out.prequester_uresponses.pbits.popcode == 2);
    tick_model();
  }
  CHECK(cycles(DemandTagSite, "index", (base / 64) % 4).size() == tags_before + 1);
  CHECK(cycles(TagSite, "index", (base / 64) % 4).size() == service_before);
  CHECK(cycles(RowHitSite, "address", base+16).size() == 1);
  response(a[1], 2);
  chi_in.prequester_uresponses.pready = 1; tick_model();
  until([] { return core_out.pdrained; });
  CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid);
}

void check_store_head_under_refill(Line a, const Line &b, unsigned packet_delay) {
  constexpr unsigned other = base + 128;
  request(base, store, b[0], 0xffff, true, 1);
  const auto ta = accept_request(base, 7);
  request(base+16, store, b[1], 0x00f0, true, 2);
  request(base+16, load, {}, 0xffff, true, 3);
  request(other, load, {}, 0xffff, true, 4);
  const auto tb = accept_request(other, 2);
  CHECK(ta != tb);
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 2, a[i]);
  for (unsigned i = 0; i < packet_delay; ++i) tick_model();
  refill_packet(tb, 1, 1, b[1]); // Compete for the SRAM; leave B incomplete.

  response({}, 1); response({}, 2);
  a[0] = b[0]; a[1].words[1] = b[1].words[1];
  response(a[1], 3);
  eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
  for (unsigned i : {0u, 2u, 3u}) refill_packet(tb, i, 1, b[i]);
  response(b[0], 4);
  request(other+16, load); response(b[1]);
  snoop_dirty_line(base, a, 0x58);
}

void check_store_during_publication(const Line &a, const Line &b) {
  constexpr unsigned trigger = 0x1c00, predicted = 0x11c0;
  request(trigger, load);
  const auto warm = accept_request(trigger, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(warm, i, 2, a[i]);
  response(a[0]);
  const auto bg = accept_request(predicted, 2);
  chi_in.prequester_uresponses.pready = 0;
  for (unsigned i = 0; i < 4; ++i) refill_packet(bg, i, 1, b[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });

  // Release CompAck at store lookup. The next edge has both a clean-to-dirty
  // transition and an unrelated tag install, with the response sink stalled.
  request(trigger+16, store, b[1], 0xffff, true, 0x45);
  chi_in.prequester_uresponses.pready = 1;
  response({}, 0x45);
  const auto installs = cycles(InstallSite, "index", (predicted/64)%4);
  CHECK(installs.size() == 1 && cycles(ResolveSite, "address", trigger+16) == installs);
  hit(predicted, load, b[0]);
  hit(trigger+16, load, b[1]);
  Line dirty = a;
  dirty[1] = b[1];
  snoop_dirty_line(trigger, dirty, 0x5a);
}

void check_refill_ack_credit(const Line &a, const Line &b, bool pop_on_install) {
  constexpr unsigned other = base + 64, younger = base + 16;
  // Keep one ACK queued, then stall the second store at CompAck.
  request(base, store, a[0], 0xffff, true, 1);
  refill(base, 7, a);
  until([] { return core_out.presponse.pvalid; });
  chi_in.prequester_uresponses.pready = 0;
  request(other, store, b[0], 0xffff, true, 2);
  refill(other, 7, a);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  request(younger, store, b[1], 0xffff, true, 3);
  for (unsigned i = 0; i < 4; ++i) {
    eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 1);
    tick_model();
  }
  CHECK(cycles(InstallSite, "index", 1).empty());
  chi_in.prequester_uresponses.pready = 1;
  tick_model();

  // A speculative lookup cannot defer an ordered install. A simultaneous
  // dequeue is the only way the younger hit can still have ACK space.
  pipeline_lookup_in.pbits = {};
  pipeline_lookup_in.pbits.paddress = other;
  pipeline_lookup_in.pbits.paccess = load;
  pipeline_lookup_in.pvalid = 1;
  core_in.presponse.pready = pop_on_install;
  eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 1);
  tick_model();
  core_in.presponse.pready = 0;
  pipeline_lookup_in.pvalid = 0;
  CHECK(cycles(InstallSite, "index", 1).size() == 1);
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == (pop_on_install ? 2 : 1));
    tick_model();
  }
  CHECK(cycles(ResolveSite, "address", younger).size() == (pop_on_install ? 1u : 0u));
  if (!pop_on_install) response({}, 1);
  response({}, 2);
  response({}, 3);
  until([] { return core_out.pdrained; });
  CHECK(!core_out.presponse.pvalid && cycles(ResolveSite, "address", younger).size() == 1);
  hit(other, load, b[0]);
  hit(younger, load, b[1]);
}

void check_store_ack_credits(const Line &a, const Line &b) {
  request(base, load);
  const auto warm = accept_request(base, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(warm, i, 2, a[i]);
  response(a[0]);
  until([] { return core_out.pdrained; });
  constexpr unsigned stores = 10;
  const auto before = samples(ResolveSite, "address").size();
  for (unsigned i = 0; i < stores; ++i)
    request(base+16*(i%4), store, b[i%4], 0xffff, true, 0x40+i);
  // A full ACK queue suppresses the next ordered offer. The nonempty
  // window still owns service; changing software hints cannot use a bubble.
  prefetch_in.pbits.poperation = 2;
  prefetch_in.pvalid = 1;
  for (unsigned i = 0; i < 6; ++i) {
    prefetch_in.pbits.paddress = base + (1 + i % 2) * 64;
    eval();
    CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0x40);
    CHECK(samples(ResolveSite, "address").size() == before+2);
    tick_model();
  }
  prefetch_in.pvalid = 0;
  CHECK(cycles(TagSite, "index", 1).empty() && cycles(TagSite, "index", 2).empty());
  // Two ACKs are buffered and one store is held in resolution. Allow one
  // lookup cycle to restart the window, then require one ACK per cycle.
  core_in.presponse.pready = 1;
  for (unsigned i = 0; i < stores; ++i) {
    eval();
    if (i == 3 && !core_out.presponse.pvalid) { tick_model(); eval(); }
    CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0x40+i);
    tick_model();
  }
  core_in.presponse.pready = 0;
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);
  CHECK(cycles(LookupSite, "prefetch", 1).empty());
  CHECK(samples(ResolveSite, "address").size() == before+stores);
  for (unsigned i = 0; i < 4; ++i) hit(base+16*i, load, b[i]);
}

void check_publication_with_disjoint_store_miss(const Line &a, const Line &b) {
  constexpr unsigned other = base + 64;
  chi_in.prequester_uresponses.pready = 0;
  request(base, store, b[0], 0xffff, true, 1);
  const auto first = accept_request(base, 7);
  request(base+16, store, b[1], 0xffff, true, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 2, a[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });

  // Issue the disjoint lookup as CompAck transfers. Its miss allocates on
  // the edge that publishes the first store's completed refill.
  const auto prior_installs = cycles(InstallSite, "index", (base/64)%4).size();
  request(other, store, b[2], 0xffff, true, 3);
  chi_in.prequester_uresponses.pready = 1;
  const auto second = accept_request(other, 7);
  const auto installs = cycles(InstallSite, "index", (base/64)%4);
  const auto lookups = cycles(LookupSite, "address", other);
  CHECK(installs.size() == prior_installs + 1 && !lookups.empty() &&
        installs.back() == lookups.back());

  response({}, 1);
  until([] {
    CHECK(!chi_out.prequests.pvalid); // The second store to A must not reacquire it.
    return core_out.presponse.pvalid;
  });
  response({}, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(second, i, 2, a[i]);
  response({}, 3);
  hit(base, load, b[0]); hit(base+16, load, b[1]); hit(other, load, b[2]);
}

void check_store_replay_permission(Line a, const Line &b, bool invalidate) {
  request(base, load);
  const auto warm = accept_request(base, 2);
  for (unsigned i = 0; i < 4; ++i) refill_packet(warm, i, 2, a[i]); // UniqueClean
  response(a[0]);
  request(base+64, load, {}, 0xffff, true, 1);
  const auto first = accept_request(base+64, 2);
  request(base, store, b[0], 0x000f, true, 2);
  request(base+128, load, {}, 0xffff, true, 3);
  const auto last = accept_request(base+128, 2); // Store has been classified.
  if (invalidate) {
    auto &snp = chi_in.psnoops;
    snp.pbits = {}; snp.pbits.paddress = base >> 3; snp.pbits.popcode = 9;
    snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x59; snp.pvalid = 1;
    until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x59); tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 1, a[i]);
  response(a[0], 1);
  if (!invalidate) response({}, 2); // Mark the clean line dirty before last fills.
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!core_out.presponse.pvalid); tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(last, i, 1, b[i]);
  if (invalidate) {
    a = b;
    const auto reacquire = accept_request(base, 7);
    response(b[0], 3); // A disjoint hit does not wait for store reacquisition.
    for (unsigned i = 0; i < 4; ++i) refill_packet(reacquire, i, 2, a[i]);
    response({}, 2);
  } else {
    response(b[0], 3);
  }
  a[0].words[0] = b[0].words[0];
  snoop_dirty_line(base, a, 0x5a);
}

void check_store_behind_load(const Line &a, Line b, bool same_line) {
  const unsigned addr_b = same_line ? base : base+64;
  request(base, load, {}, 0xffff, true, 1);
  const auto ta = accept_request(base, 2);
  request(addr_b, store, a[1], 0x000f, true, 2);
  if (same_line) {
    for (unsigned i = 0; i < 10; ++i) {
      eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
    }
  } else {
    refill(addr_b, 7, b);
    eval(); CHECK(!core_out.presponse.pvalid);
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
  response(a[0], 1);
  if (same_line) refill(addr_b, 7, b);
  response({}, 2);
  b[0].words[0] = a[1].words[0];
  request(addr_b, load); response(b[0]);
}

void check_shared_upgrade_barrier(const Line &a, const Line &b) {
  constexpr unsigned addr_b = base+64, addr_c = base+128;
  request(base, load); const auto ta = accept_request(base, 2);
  request(addr_b, load, {}, 0xffff, true, 1);
  const auto tb = accept_request(addr_b, 2);
  request(addr_b, store, a[0], 0xffff, true, 2);
  request(addr_c, load, {}, 0xffff, true, 3);
  // The clean acquisition for B does not cover B's store. Even after
  // B installs SharedClean, issue cannot pass the blocked upgrade.
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 1, b[i]);
  const auto before_upgrade_wait = samples(TagSite, "index");
  for (unsigned i = 0; i < 16; ++i) {
    eval(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid); tick_model();
  }
  const auto after_upgrade_wait = samples(TagSite, "index");
  const auto set = (addr_b / 64) % 4;
  CHECK(std::count(after_upgrade_wait.begin(), after_upgrade_wait.end(), set) -
        std::count(before_upgrade_wait.begin(), before_upgrade_wait.end(), set) <= 1);
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
  response(a[0]); response(b[0], 1);
  refill(addr_b, 7, b);
  refill(addr_c, 2, b);
  response({}, 2); response(b[0], 3);
  request(addr_b, load); response(a[0]);
}

unsigned prepare_dirty_pair(const Line &a, const Line &b, unsigned mask = 0xffff) {
  reset = 1; tick_model(); reset = 0;
  for (auto off : {0u, 64u, 256u, 320u}) {
    const Line &line = off % 256 == 0 ? a : b;
    request(base+off, store, line[0]); refill(base+off, 7, line); response({});
  }
  request(base+512, store, b[1], mask, true, 1);
  return accept_request(base, 0x1b);
}

void grant_copyback(unsigned txn, unsigned dbid) {
  auto &rsp = chi_in.presponses;
  rsp.pbits = {}; rsp.pbits.popcode = 5; rsp.pbits.psrc_uid = 1;
  rsp.pbits.ptgt_uid = 3; rsp.pbits.ptxn_uid = txn; rsp.pbits.pdbid_uor_ugroup_uid = dbid;
  rsp.pvalid = 1; until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
}

void drain_copyback(unsigned dbid, const Line &line, bool valid, unsigned first = 0) {
  for (unsigned i = first; i < 4; ++i) {
    auto &d = chi_out.prequest_udata;
    until([&] { return d.pvalid; });
    CHECK(d.pbits.popcode == 2 && d.pbits.ptxn_uid == dbid && d.pbits.pdata_uid == i);
    CHECK(d.pbits.pbyte_uenable == (valid ? 0xffff : 0));
    if (valid) CHECK(d.pbits.pdata == line[i]);
    chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
  }
}

void check_way_under_miss(const Line &a, const Line &b, bool store_miss) {
  constexpr unsigned victim = base, sibling = base+256, target = base+512;
  request(victim, store, a[0]); refill(victim, 7, a); response({});
  request(sibling, load); refill(sibling, 2, b); response(b[0]);
  request(target, store_miss ? store : load, a[0], 0xffff, true, 1);
  const auto wb = accept_request(victim, 0x1b);

  // The old victim tag is still valid for snoops until copyback releases
  // it. Only the sibling may hit through the speculative pipeline.
  hit(sibling+16, load, b[1]);
  for (auto address : {victim, target}) {
    auto &probe = pipeline_lookup_in;
    probe.pbits.paddress = address; probe.pvalid = 1;
    tick_model(); probe.pvalid = 0;
    pipeline_in.prequest = probe; pipeline_in.prequest.pvalid = 1;
    eval(); CHECK(pipeline_out.presponse.pvalid);
    CHECK(pipeline_out.presponse.pbits.poutcome == (address == victim ? 3 : 0));
    tick_model(); pipeline_in.prequest.pvalid = 0;
  }
  // Capture the sibling hit before the grant. It can pass an older
  // disjoint store, but must not return ahead of an older load.
  request(sibling+32, load, {}, 0xffff, true, 2);
  if (store_miss) {
    response(b[2], 2);
  } else {
    tick_model(); eval();
    CHECK(!core_out.presponse.pvalid);
  }
  CHECK(cycles(RowHitSite, "address", sibling+32).size() == 1);
  request(target+48, load, {}, 0xffff, true, 3);
  grant_copyback(wb, 0x51);
  const auto read = accept_request(target, store_miss ? 7 : 2);
  drain_copyback(0x51, a, true);
  CHECK(!core_out.presponse.pvalid && cycles(RowHitSite, "address", target+48).empty());
  if (store_miss) {
    for (unsigned i = 0; i < 4; ++i) refill_packet(read, i, 2, a[i]);
    response({}, 1);
  } else {
    refill_packet(read, 0, 1, a[0]);
    // The incoming row writes the victim way. Read the sibling on the
    // very same edge and check both the returned bytes and actual grants.
    hit(sibling, load, b[0]);
    const auto fills = cycles(FillSite, "index", 0);
    const auto reads = cycles(DemandReadSite, "index", 0);
    CHECK(!fills.empty() && !reads.empty());
    CHECK(*std::max_element(fills.begin(), fills.end()) == *std::max_element(reads.begin(), reads.end()));
    response(a[0], 1); response(b[2], 2);
    for (unsigned i = 1; i < 4; ++i) refill_packet(read, i, 1, a[i]);
  }
  response(a[3], 3);
  until([] { return core_out.pdrained; });
  hit(target+16, load, a[1]);
  hit(sibling+16, load, b[1]);
}

void replace_dirty_sibling(unsigned demand, unsigned dirty, const Line &fill, const Line &victim) {
  until([] { return chi_out.prequests.pvalid; });
  const bool read_first = chi_out.prequests.pbits.popcode == 2;
  auto read = read_first ? accept_request(demand, 2) : 0;
  grant_copyback(accept_request(dirty, 0x1b), 0x51);
  if (!read_first) read = accept_request(demand, 2);
  drain_copyback(0x51, victim, true);
  for (unsigned i = 0; i < 4; ++i) refill_packet(read, i, 1, fill[i]);
}

std::pair<unsigned, unsigned> accept_buffered_pair() {
  bool saw_read = false, saw_write = false;
  unsigned refill_id = 0, wb_id = 0;
  for (int i = 0; i < 2; ++i) {
    until([] { return chi_out.prequests.pvalid; });
    if (chi_out.prequests.pbits.popcode == 2) {
      refill_id = accept_request(base+576, 2); saw_read = true;
    } else {
      wb_id = accept_request(base+64, 0x1b); saw_write = true;
    }
  }
  CHECK(saw_read && saw_write && refill_id != wb_id);
  return {refill_id, wb_id};
}

void check_buffered_head_turn(const Line &a, const Line &b, bool buffered_head) {
  const auto wa = prepare_dirty_pair(a, b);
  // A itself is already in the service register. Put a waiter for A before B
  // when the direct line should own the demand-window head.
  if (!buffered_head) request(base+512+16, load, {}, 0xffff, true, 4);
  request(base+576, load, {}, 0xffff, true, 2);
  const auto [tb, wb] = accept_buffered_pair();
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 1, b[i]);
  grant_copyback(wa, 0x51);
  const auto ta = accept_request(base+512, 7);
  drain_copyback(0x51, a, true);
  auto direct = ta;
  if (buffered_head) {
    // Retire A, leaving staged B at the head with a younger direct refill C.
    for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 2, a[i]);
    response({}, 1);
    request(base+128, load, {}, 0xffff, true, 3);
    direct = accept_request(base+128, 2);
  }
  grant_copyback(wb, 0x52);
  drain_copyback(0x52, b, true);
  unsigned stalled = 0;
  for (unsigned i = 0; i < 4; ++i) {
    offer_packet(direct, i, buffered_head ? 1 : 2, a[i]);
    eval();
    if (!chi_out.presponse_udata.pready) {
      ++stalled;
      tick_model(); eval(); // The displaced DAT remains valid and must win next.
      CHECK(chi_out.presponse_udata.pready);
    }
    tick_model();
    chi_in.presponse_udata.pvalid = 0;
  }
  CHECK(buffered_head ? stalled > 0 : stalled == 0);
  if (buffered_head) {
    response(b[0], 2); response(a[0], 3);
  } else {
    bool acked = false, read_a = false;
    for (unsigned i = 0; i < 3; ++i) {
      until([] { return core_out.presponse.pvalid; });
      switch (core_out.presponse.pbits.pcontext) {
      case 1: CHECK(!acked); acked = true; response({}, 1); break;
      case 4: CHECK(!read_a); read_a = true; response(a[1], 4); break;
      default: CHECK(read_a); response(b[0], 2); break;
      }
    }
    CHECK(acked && read_a);
  }
  for (unsigned i = 0; i < 4; ++i) hit(base+576+16*i, load, b[i]);
}

void check_buffered_replacement(const Line &a, const Line &b, bool invalidate_replacement) {
  const auto wa = prepare_dirty_pair(a, b);
  request(base+576+32, load, {}, 0xffff, true, 2);
  request(base+576+48, load, {}, 0xffff, true, 3);
  const auto [tb, wb] = accept_buffered_pair();
  // No copyback grant for either victim. All DATs and CompAck must pass.
  for (unsigned i : {3u, 1u, 0u, 2u}) refill_packet(tb, i, 1, a[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.popcode == 2); tick_model();
  if (invalidate_replacement) {
    auto &snp = chi_in.psnoops;
    snp.pbits = {}; snp.pbits.paddress = (base+576) >> 3; snp.pbits.popcode = 9;
    snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x60; snp.pvalid = 1;
    until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x60 && chi_out.prequester_uresponses.pbits.presp == 0);
    tick_model();
  } else {
    snoop_dirty_line(base+64, b, 0x53);
  }
  grant_copyback(wa, 0x51);
  const auto ta = accept_request(base+512, 7);
  drain_copyback(0x51, a, true);
  const auto prior_installs = cycles(InstallSite, "index", 1);
  grant_copyback(wb, 0x52); drain_copyback(0x52, b, invalidate_replacement);
  if (invalidate_replacement) {
    for (unsigned i = 0; i < 16; ++i) { eval(); CHECK(!core_out.presponse.pvalid); tick_model(); }
  } else {
    // Publication makes both disjoint loads eligible, even with A's store DAT withheld.
    response(a[2], 2); response(a[3], 3);
    // CompAck preceded the drain from the shared refill buffer. Even then,
    // B's tag cannot publish on or before its own last physical row write.
    const auto installed = cycles(InstallSite, "index", 1);
    CHECK(installed.size() == prior_installs.size() + 1 && !prior_installs.empty());
    for (unsigned row = 4; row < 8; ++row) {
      const auto writes = cycles(FillSite, "index", row);
      CHECK(!writes.empty() && prior_installs.back() < writes.back() && writes.back() < installed.back());
    }
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 2, a[i]);
  response({}, 1);
  if (invalidate_replacement) {
    refill(base+576, 2, b);
    response(b[2], 2); response(b[3], 3);
  }
  const auto &expected = invalidate_replacement ? b : a;
  for (unsigned i = 0; i < 4; ++i) { request(base+576+16*i, load); response(expected[i]); }
}

void check_two_dirty_misses(const Line &a, const Line &b, bool probe_waiting_victim) {
  const auto wa = prepare_dirty_pair(a, b);
  request(base+576, store, a[1], 0xffff, true, 2);
  const auto wb = accept_request(base+64, 0x1b);
  CHECK(wb != wa);
  if (probe_waiting_victim) {
    retry_response(7, 0, 5);
    retry_response(3, wb, 5);
    until([] { return chi_out.prequests.pvalid; });
    CHECK(!chi_out.prequests.pbits.pallow_uretry && chi_out.prequests.pbits.ppcrd_utype == 5);
    CHECK(accept_request(base+64, 0x1b) == wb);
  }
  grant_copyback(wb, 0x52);
  const auto tb = accept_request(base+576, 7);
  // A's grant must not change the owner of B's stalled victim packet.
  if (!probe_waiting_victim) {
    until([] { return chi_out.prequest_udata.pvalid; });
    grant_copyback(wa, 0x51);
  }
  drain_copyback(0x52, b, true);
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 2, b[i]);
  for (int i = 0; i < 8; ++i) { eval(); CHECK(!core_out.presponse.pvalid); tick_model(); }
  if (probe_waiting_victim) {
    snoop_dirty_line(base, a, 0x53);
    grant_copyback(wa, 0x51);
  }
  const auto ta = accept_request(base+512, 7);
  CHECK(ta != tb);
  drain_copyback(0x51, a, !probe_waiting_victim);
  for (unsigned i : {2u, 0u, 1u, 3u}) refill_packet(ta, i, 2, a[i]);
  response({}, 1); response({}, 2);
  request(base+512, load); response(b[1]);
  request(base+576, load); response(a[1]);
}

void check_victim_tag_retry_and_snoop(const Line &a, const Line &b) {
  reset = 1; tick_model(); reset = 0;
  constexpr auto peer = base + 64u, replacement = peer + 256u;
  constexpr auto victim = (UINT64_C(1) << 32) | peer;
  constexpr auto alias = (UINT64_C(1) << 33) | victim; // Outside cacheable RAM, inside CHI.
  request(victim, store, a[0]); refill(victim, 7, a); response({});
  request(peer, store, b[0]); refill(peer, 7, b); response({});
  request(replacement, store, b[1]);
  const auto wb = accept_request(victim, 0x1b);
  retry_response(3, wb, 5);
  core_in.prequest.pbits.paddress = base; // A different set on the live input.
  for (unsigned cycle = 0; cycle < 4; ++cycle) {
    eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
  }
  retry_response(7, 0, 5);
  until([] { return chi_out.prequests.pvalid; });
  for (unsigned cycle = 0; cycle < 4; ++cycle) {
    eval();
    const auto &req = chi_out.prequests;
    CHECK(req.pvalid && req.pbits.paddress == victim && req.pbits.ptxn_uid == wb);
    CHECK(!req.pbits.pallow_uretry && req.pbits.ppcrd_utype == 5);
    tick_model();
  }
  CHECK(accept_request(victim, 0x1b) == wb);
  grant_copyback(wb, 0x51);
  const auto fill = accept_request(replacement, 7);
  until([] { return chi_out.prequest_udata.pvalid; });

  // A granted copyback pins its real line, but cannot block an aliased probe.
  // Keep DAT stalled throughout the probe so it cannot pass merely by waiting for release.
  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = alias >> 3; snp.pbits.popcode = 9;
  snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x59; snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  const auto &rsp = chi_out.prequester_uresponses.pbits;
  CHECK(rsp.ptxn_uid == 0x59 && rsp.popcode == 1 && rsp.presp == 0);
  tick_model();
  snp.pbits.paddress = victim >> 3; snp.pbits.ptxn_uid = 0x5a; snp.pvalid = 1;
  for (unsigned cycle = 0; cycle < 4; ++cycle) {
    eval(); CHECK(!chi_out.psnoops.pready && chi_out.prequest_udata.pvalid); tick_model();
  }
  drain_copyback(0x51, a, true);
  until([] { return chi_out.psnoops.pready; }); tick_model(); snp.pvalid = 0;
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(rsp.ptxn_uid == 0x5a && rsp.popcode == 1 && rsp.presp == 0);
  tick_model();
  for (unsigned i = 0; i < 4; ++i) refill_packet(fill, i, 2, a[i]);
  response({});
  hit(replacement, load, b[1]);
  hit(peer, load, b[0]);
}

void check_early_refill_retry(const Line &a, const Line &b) {
  const auto wa = prepare_dirty_pair(a, b);
  constexpr unsigned replacement = base + 576, next = base + 128;
  request(replacement + 32, load, {}, 0xffff, true, 2);
  const auto [tb, wb] = accept_buffered_pair();
  request(next, load, {}, 0xffff, true, 3); // Both slots are occupied.
  grant_copyback(wb, 0x52);
  until([] { return chi_out.prequest_udata.pvalid; });
  const auto held = [&] {
    const auto &dat = chi_out.prequest_udata;
    CHECK(dat.pvalid && dat.pbits.ptxn_uid == 0x52 && dat.pbits.pdata_uid == 0);
    CHECK(dat.pbits.pbyte_uenable == 0xffff && dat.pbits.pdata == b[0]);
  };

  retry_response(3, tb, 5);
  for (unsigned i = 0; i < 4; ++i) {
    eval(); held(); CHECK(!chi_out.prequests.pvalid); tick_model();
  }
  retry_response(7, 0, 5);
  until([] { return chi_out.prequests.pvalid; });
  for (unsigned i = 0; i < 4; ++i) {
    eval(); held();
    const auto &req = chi_out.prequests;
    CHECK(req.pvalid && req.pbits.paddress == replacement && req.pbits.ptxn_uid == tb);
    CHECK(!req.pbits.pallow_uretry && req.pbits.ppcrd_utype == 5);
    tick_model();
  }
  CHECK(accept_request(replacement, 2) == tb);
  for (unsigned i : {2u, 0u, 3u, 1u}) refill_packet(tb, i, 1, a[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  CHECK(chi_out.prequester_uresponses.pbits.popcode == 2); tick_model();
  // CompAck is not slot release: completion cannot publish while the
  // original dirty victim is pinned. The waiting third miss cannot reuse B.
  for (unsigned i = 0; i < 8; ++i) {
    eval(); held(); CHECK(!chi_out.prequests.pvalid && !core_out.presponse.pvalid); tick_model();
  }
  drain_copyback(0x52, b, true);
  CHECK(accept_request(next, 2) == tb);
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 1, b[i]);
  response(a[2], 2); response(b[0], 3); // Published hits need not wait for A's store.
  grant_copyback(wa, 0x51);
  const auto ta = accept_request(base + 512, 7);
  drain_copyback(0x51, a, true);
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 2, a[i]);
  response({}, 1);
  for (unsigned i = 0; i < 4; ++i) hit(replacement + 16*i, load, a[i]);
}

static void check_squashed_store_stays_clean(const Line &line) {
  request(base, lr, {}, 0xff, false);
  refill(base, 7, line);
  response(Row{{line[0].words[0], line[0].words[1], 0, 0}});
  Row wrong = line[0];
  wrong.words[0] ^= 0xffffffff;
  hit(base, store, wrong, 0xffff, true, false); // Speculative hit, no WB commit
  tick_model();
  hit(base, load, line[0]);

  auto &snp = chi_in.psnoops;
  snp.pbits = {}; snp.pbits.paddress = base >> 3;
  snp.pbits.popcode = 9; snp.pbits.psrc_uid = 1; snp.pbits.ptxn_uid = 0x49;
  snp.pvalid = 1;
  until([] { return chi_out.psnoops.pready; });
  tick_model(); snp.pvalid = 0;
  until([] {
    CHECK(!chi_out.prequest_udata.pvalid);
    return chi_out.prequester_uresponses.pvalid;
  });
  CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x49);
  CHECK(chi_out.prequester_uresponses.pbits.popcode == 1); // SnpResp, no dirty data
  tick_model();
}

static void check_bank_overlap(const Line& a, const Line& b) {
  reset = 1; tick_model(); reset = 0;
  request(base, load); refill(base, 2, a); response(a[0]);
  request(base+64, load); refill(base+64, 2, b); response(b[0]);
  request(base+128, load); refill(base+128, 2, b); response(b[0]);
  // Row zero shares the service data bank even in a different set.
  for (unsigned offset : {64u, 80u, 128u, 160u}) {
    until([] { return core_out.pdrained; });
    auto &probe = pipeline_lookup_in;
    probe.pbits = {};
    probe.pbits.paddress = base+offset; probe.pbits.paccess = load;
    probe.pbits.pwidth = doubleword; probe.pbits.praw_ubeat = 1;
    probe.pbits.pbyte_umask = 0xffff; probe.pvalid = 1;
    // A non-default-locality load uses the service port even on a hit.
    // Pair that read with the speculative B lookup on the next edge.
    request(base, load, {}, 0xffff, true, 0x97, doubleword, atomic_swap, 1);
    tick_model(); probe.pvalid = 0;
    pipeline_in.prequest = probe; pipeline_in.prequest.pvalid = 1;
    eval();
    CHECK(pipeline_out.presponse.pvalid);
    const bool conflict = offset == 64 || offset == 128;
    CHECK(pipeline_out.presponse.pbits.poutcome == (conflict ? 3 : 1));
    if (!conflict) CHECK(pipeline_out.presponse.pbits.pdata == b[(offset % 64) / 16]);
    tick_model(); pipeline_in.prequest.pvalid = 0;
    response(a[0]);
  }
}

static void check_victim_refill(const Line& a, const Line& b, int first_row) {
  // In the held case, accept the entire refill behind a stalled victim DAT.
  // A writes only four bytes; its unmasked bytes and all victim bytes survive.
  const auto wa = prepare_dirty_pair(a, b, 0xf);
  request(base+576, load, {}, 0xffff, true, 2);
  const auto [tb, wb] = accept_buffered_pair();
  grant_copyback(wa, 0x51);
  const auto ta = accept_request(base+512, 7);
  drain_copyback(0x51, a, true);
  grant_copyback(wb, 0x52);
  until([] { return chi_out.prequest_udata.pvalid; });
  unsigned sent = 0;
  if (first_row >= 0) {
    refill_packet(ta, first_row, 2, a[first_row]);
    // Accept victim row 0, launching its SRAM read for row 1 on this edge.
    // Even if both use bank 1, the replacement is in another set: the
    // bank buffers its write and accepts the next DAT without a bubble.
    offer_packet(ta, 3, 2, a[3]);
    chi_in.prequest_udata.pready = 1;
    eval();
    CHECK(chi_out.prequest_udata.pvalid && chi_out.prequest_udata.pbits.pdata == b[0]);
    CHECK(chi_out.presponse_udata.pready);
    tick_model(); chi_in.prequest_udata.pready = 0;
    chi_in.presponse_udata.pvalid = 0;
    sent = (1u << first_row) | (1u << 3);
  }
  const unsigned held = first_row < 0 ? 0 : 1;
  for (unsigned i : {1u, 0u, 3u, 2u}) {
    if (sent & (1u << i)) continue;
    offer_packet(ta, i, 2, a[i]);
    until([&] {
      const auto& dat = chi_out.prequest_udata;
      CHECK(dat.pvalid && dat.pbits.pdata_uid == held && dat.pbits.pdata == b[held]);
      return chi_out.presponse_udata.pready;
    });
    tick_model(); chi_in.presponse_udata.pvalid = 0;
  }
  drain_copyback(0x52, b, true, held);
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 1, a[i]);
  response({}, 1); response(a[0], 2);
  Line expected = a;
  expected[0].words[0] = b[1].words[0];
  for (unsigned i = 0; i < 4; ++i) hit(base+512+16*i, load, expected[i]);
}

enum class StoreConflict { None, Queued, Retained };

void check_miss_after_early_load(const Line& data) {
  constexpr unsigned shared = base+64, source = base+128, younger = base+192;
  for (auto addr : {shared, source}) {
    request(addr, load); refill(addr, 2, data); response(data[0]);
  }
  request(base, store, data[0], 0xffff, true, 0xd0);
  const auto first = accept_request(base, 7);
  // This shared-line upgrade stops the classifier. The two stores stay ordered,
  // but neither needs the resident source line.
  request(shared, store, data[1], 0xffff, true, 0xd1);
  request(shared+16, store, data[2], 0xffff, true, 0xd2);
  request(source, load, {}, 0xffff, true, 0xd3);
  request(younger, store, data[3], 0xffff, true, 0xd4);
  response(data[0], 0xd3);
  for (unsigned i = 0; i < 4; ++i) refill_packet(first, i, 2, data[i]);
  response({}, 0xd0);
  const auto upgrade = accept_request(shared, 7);
  // Reach the last store without replaying the completed load or waiting for
  // the preceding store's upgrade to receive any DAT.
  const auto last = accept_request(younger, 7);
  for (unsigned i = 0; i < 4; ++i) refill_packet(last, i, 2, data[i]);
  for (unsigned i = 0; i < 4; ++i) refill_packet(upgrade, i, 2, data[i]);
  response({}, 0xd1); response({}, 0xd2); response({}, 0xd4);
}

void check_older_load_barrier(const Line& a) {
  constexpr unsigned src = base+64;
  request(src, load); refill(src, 2, a); response(a[0]);
  request(base, load, {}, 0xffff, true, 0x50);
  const auto txn = accept_request(base, 2);
  request(src, load, {}, 0xffff, true, 0xd1);
  for (unsigned n = 0; n < 16; ++n) {
    eval(); CHECK(!core_out.presponse.pvalid); tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 1, a[i]);
  response(a[0], 0x50); response(a[0], 0xd1);
}

void check_concurrent_data_and_ack(const Line& a, const Line& b) {
  constexpr unsigned src = base+64;
  request(base, store, a[0]); refill(base, 7, a); response({});
  request(src, load); refill(src, 2, a); response(a[0]);
  core_in.presponse.pready = 0;
  request(base+16, store, b[1], 0xffff, true, 0x51);
  request(src+32, load, {}, 0xffff, true, 0x72);
  until([] { return core_out.presponse.pvalid; });
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!core_out.pdrained && core_out.presponse.pbits.pcontext == 0x51);
    tick_model();
  }
  response({}, 0x51); response(a[2], 0x72);
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);

  // Each queued reply retains its own producer on the same enqueue edge,
  // even though the external response port drained them on different edges.
  const auto &g = rheg::graph();
  std::uint64_t ack_cycle = 0, data_cycle = 0;
  unsigned edges = 0;
  for (const auto &[parent, child] : g.edges) {
    if (child.site != ReplySite) continue;
    const auto ctx = g.field(child, "context").unsigned_value();
    if (ctx != 0x51 && ctx != 0x72) continue;
    const bool ack = ctx == 0x51;
    CHECK(parent.site == (ack ? ResolveSite : RowHitSite));
    CHECK(g.field(parent, "address").unsigned_value() == (ack ? base+16 : src+32));
    (ack ? ack_cycle : data_cycle) = g.nodes.at(parent).cycle;
    ++edges;
  }
  CHECK(edges == 2 && ack_cycle && ack_cycle == data_cycle);
  hit(base+16, load, b[1]);

  // Fill the ACK FIFO and leave a third store waiting on it. Load data
  // must already be enqueued before the external sink releases any ACK.
  for (unsigned i = 0; i < 3; ++i)
    request(base+16*i, store, b[i], 0xffff, true, 0x80+i);
  request(src+48, load, {}, 0xffff, true, 0x93);
  until([&] {
    const auto hits = samples(RowHitSite, "address");
    return std::count(hits.begin(), hits.end(), src+48) == 1;
  });
  for (unsigned i = 0; i < 3; ++i) response({}, 0x80+i);
  response(a[3], 0x93);
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);
}

void check_scalar_load_order(const Line& a, const Line& b) {
  constexpr unsigned src = base+64;
  for (auto addr : {base, src}) {
    request(addr, load); refill(addr, 2, a); response(a[0]);
  }
  // Both lines are resident. Hold ownership DAT for the store: the same-line
  // load would read stale bytes if the bypass only checked for a tag hit.
  request(base+8, store, b[0], 0xff00, false, 0x31);
  const auto txn = accept_request(base, 7);
  request(src+8, load, {}, 0xff00, false, 0x52);
  request(base+8, load, {}, 0xff00, false, 0x73);
  const Row upper{{a[0].words[2], a[0].words[3], 0, 0}};
  until([] { return core_out.presponse.pvalid; });
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!core_out.pdrained && core_out.presponse.pvalid &&
                  core_out.presponse.pbits.pcontext == 0x52 && core_out.presponse.pbits.pdata == upper);
    tick_model();
  }
  response(upper, 0x52);
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(!core_out.pdrained && !core_out.presponse.pvalid); tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 2, a[i]);
  response({}, 0x31);
  response(Row{{b[0].words[0], b[0].words[1], 0, 0}}, 0x73);
  until([] { return core_out.pdrained; });
}

enum class ReturningLoad { Hit, SameSet, Miss };

void check_scalar_during_load_return(const Line& a, const Line& b, ReturningLoad mode) {
  constexpr unsigned scalar = base+64;
  const bool same_set = mode == ReturningLoad::SameSet;
  const unsigned older = same_set ? scalar+256 : base+128;
  if (mode != ReturningLoad::Miss) {
    request(older, load); refill(older, 2, a); response(a[0]);
  }
  request(scalar, load); refill(scalar, 2, b); response(b[0]);
  request(base, load); refill(base, 2, a); response(a[0]);

  // A returning row and its replacement straddle the scalar EX lookup.
  // The replacement borrows the service lane or takes the idle demand lane.
  request(older+32, load, {}, 0xffff, true, 1);
  const auto accepted = test_cycles;
  auto &lookup = pipeline_lookup_in;
  lookup.pbits = {};
  lookup.pbits.paddress = scalar+8;
  lookup.pbits.paccess = load;
  lookup.pbits.pwidth = doubleword;
  lookup.pbits.pbyte_umask = 0xff00;
  lookup.pvalid = 1;
  const auto service_reads = cycles(TagSite, "index", 0).size();
  request(base+48, load, {}, 0xffff, true, 2);
  CHECK(test_cycles == accepted+1);
  CHECK(cycles(TagSite, "index", 0).size() == service_reads + !same_set);
  pipeline_in.prequest = lookup;
  eval(); CHECK(!cached_load_blocked && pipeline_out.presponse.pvalid);
  CHECK(pipeline_out.presponse.pbits.poutcome == (same_set ? 3 : 1));
  const Row upper{{b[0].words[2], b[0].words[3], 0, 0}};
  if (!same_set) CHECK(pipeline_out.presponse.pbits.pdata == upper);

  lookup.pvalid = 0;
  tick_model(); pipeline_in.prequest.pvalid = 0;
  if (mode == ReturningLoad::Miss) {
    const auto txn = accept_request(older, 2);
    eval(); CHECK(!core_out.presponse.pvalid);
    for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 1, a[i]);
  }
  response(a[2], 1); response(a[3], 2);
  if (mode != ReturningLoad::Miss) CHECK(cycles(RowHitSite, "address", older+32).size() == 1);
  CHECK(cycles(RowHitSite, "address", base+48).size() == 1);
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);
}

void check_paired_load_retry(const Line& a, const Line& b, bool conflict) {
  constexpr unsigned scalar = base+64;
  request(scalar, load); refill(scalar, 2, b); response(b[0]);
  request(base, load); refill(base, 2, a); response(a[0]);
  auto &lookup = pipeline_lookup_in;
  lookup.pbits = {};
  lookup.pbits.paddress = scalar+8;
  lookup.pbits.paccess = load;
  lookup.pbits.pwidth = doubleword;
  lookup.pbits.pbyte_umask = 0xff00;
  lookup.pvalid = 1;
  // Same data bank on admission: the scalar hit wins, the load is retained.
  const auto service_reads = cycles(TagSite, "index", 0).size();
  request(base, load, {}, 0xffff, true, 3);
  pipeline_in.prequest = lookup;
  lookup.pbits.paddress = scalar + (conflict ? 8 : 24);
  eval(); CHECK(cached_load_blocked && pipeline_out.presponse.pvalid);
  CHECK(pipeline_out.presponse.pbits.poutcome == 1);
  tick_model();
  CHECK(cycles(TagSite, "index", 0).size() == service_reads + !conflict);
  pipeline_in.prequest = lookup;
  lookup.pvalid = 0;
  eval(); CHECK(!cached_load_blocked && pipeline_out.presponse.pvalid);
  CHECK(pipeline_out.presponse.pbits.poutcome == (conflict ? 3 : 1));
  const Row upper{{b[1].words[2], b[1].words[3], 0, 0}};
  if (!conflict) CHECK(pipeline_out.presponse.pbits.pdata == upper);
  tick_model(); pipeline_in.prequest.pvalid = 0;
  response(a[0], 3);
  eval(); CHECK(core_out.pdrained && !core_out.presponse.pvalid);
}

void check_store_admission(const Line& a, const Line& b, bool retry, bool cold, bool alias_head) {
  constexpr unsigned src = base + 64;
  // In the four-set cache a different tag can still conflict with the
  // waiting store at base. The load's set is independent in both cases.
  const unsigned dst = alias_head ? base + 256 : src;
  if (!cold) {
    request(src, load); refill(src, 2, a); response(a[0]);
  }
  // A second store keeps the window occupied so the following store has
  // to enter it, even if the older load captures its bytes immediately.
  request(base, store, b[0], 0xffff, true, 1);
  const auto owner = accept_request(base, 7);
  request(base+16, store, b[1], 0xffff, true, 2);
  for (unsigned i = 0; i < 4; ++i) tick_model();
  pipeline_lookup_in.pbits = {};
  pipeline_lookup_in.pbits.paddress = base+128+32;
  pipeline_lookup_in.pbits.paccess = load;
  pipeline_lookup_in.pvalid = retry;
  request(src+32, load, {}, 0xffff, true, 3);
  pipeline_lookup_in.pvalid = 0;
  const auto accepted = test_cycles;
  eval(); CHECK(!cached_store_blocked && bool(cached_load_blocked) == retry);
  request(dst+32, store, b[2], 0xffff, true, 4);
  CHECK(test_cycles == accepted+1);
  if (!retry && !cold) CHECK(cycles(RowHitSite, "address", src+32).size() == 1);
  request(dst+32, load, {}, 0xffff, true, 5);
  CHECK(test_cycles == accepted+2);
  if (cold) {
    // A miss that spills after the store was accepted must still be first.
    refill(src, 2, a);
  }
  until([] { return core_out.presponse.pvalid; });
  for (unsigned i = 0; i < 6; ++i) {
    eval(); CHECK(!core_out.pdrained && !chi_out.prequests.pvalid);
    CHECK(core_out.presponse.pbits.pcontext == 3 && core_out.presponse.pbits.pdata == a[2]);
    tick_model();
  }
  response(a[2], 3);
  for (unsigned i = 0; i < 4; ++i) refill_packet(owner, i, 2, b[i]);
  response({}, 1); response({}, 2);
  refill(dst, 7, a);
  response({}, 4); response(b[2], 5);
  until([] { return core_out.pdrained; });
  eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid);
}

void check_spill_handoff(const Line& a, const Line& b, bool alias) {
  constexpr unsigned target = base + 64, other = base + 128;
  request(target, load); refill(target, 2, a); response(a[0]);
  if (!alias) {
    request(other, load); refill(other, 2, a); response(a[0]);
  }
  // A denied lookup retries alongside the store. On the next edge
  // the cold load spills, leaving the store older than the incoming load.
  pipeline_lookup_in.pbits = {};
  pipeline_lookup_in.pbits.paddress = other;
  pipeline_lookup_in.pbits.paccess = load;
  pipeline_lookup_in.pvalid = 1;
  request(base, load, {}, 0xffff, true, 1);
  pipeline_lookup_in.pvalid = 0;
  const auto start = test_cycles;
  request(target+16, store, b[1], 0xffff, true, 2);
  const auto younger = (alias ? target : other) + 16;
  eval(); CHECK(!cached_load_blocked);
  request(younger, load, {}, 0xffff, true, 3);
  CHECK(test_cycles == start+2);
  tick_model();
  CHECK(cycles(RowHitSite, "address", younger).size() == (alias ? 0 : 1));
  const auto miss = accept_request(base, 2);
  for (unsigned i = 0; i < 6; ++i) {
    eval(); CHECK(!core_out.presponse.pvalid && !core_out.pdrained);
    tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(miss, i, 1, a[i]);
  response(a[0], 1);
  if (!alias) response(a[1], 3);
  refill(target, 7, a);
  response({}, 2);
  if (alias) response(b[1], 3);
  until([] { return core_out.pdrained; });
  eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid);
}

void check_serial_return_credit(const Line& a, const Line& b, unsigned op) {
  request(base, lr, {}, 0xff, false);
  refill(base, 7, a);
  const Row old{{a[0].words[0], a[0].words[1], 0, 0}};
  response(old);

  // Fill only the return queue with captured hits. SC and AMO need both
  // resources; a plain store on the same serial path needs only an operand.
  for (unsigned i = 0; i < replay_slots; ++i)
    request(base + 16*(i%4), load, {}, 0xffff, true, i);
  tick_model();
  if (op == store) {
    // Non-default locality forces the serial route. Its ACK can displace
    // the stalled load offer without taking or releasing a data ticket.
    const auto start = test_cycles;
    request(base, store, b[0], 0xffff, true, 0x71, doubleword, atomic_swap, 1);
    CHECK(test_cycles == start + 1);
    until([] { return core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0x71; });
    response({}, 0x71);
    eval(); CHECK(cached_load_blocked);
    for (unsigned i = 0; i < replay_slots; ++i) response(a[i%4], i);
    until([] { return core_out.pdrained; });
    hit(base, load, b[0]);
    return;
  }

  auto &req = core_in.prequest;
  req.pbits = {};
  req.pbits.paddress = virtual_lookup_in.pbits = base;
  req.pbits.paccess = op;
  req.pbits.pwidth = doubleword;
  req.pbits.patomic = atomic_swap;
  req.pbits.pdata = b[0];
  req.pbits.pbyte_umask = 0xff;
  req.pbits.pcontext = 0x70;
  req.pvalid = virtual_lookup_in.pvalid = 1;
  for (unsigned i = 0; i < 4; ++i) {
    core_in.presponse.pready = i == 3;
    eval();
    CHECK(cached_load_blocked && !cached_store_blocked && !core_out.prequest.pready);
    CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0);
    CHECK(core_out.presponse.pbits.pdata == a[0]);
    tick_model();
  }
  core_in.presponse.pready = 0;
  eval(); CHECK(core_out.prequest.pready);
  tick_model();
  req.pvalid = virtual_lookup_in.pvalid = 0;
  eval(); CHECK(cached_load_blocked);

  // All the older captured bytes must precede the serial result. Neither
  // a successful SC nor an AMOSWAP may take the store ACK shortcut.
  for (unsigned i = 1; i < replay_slots; ++i) response(a[i%4], i);
  response(op == amo ? old : Row{}, 0x70);
  until([] { return core_out.pdrained; });
  eval(); CHECK(!core_out.presponse.pvalid);
  hit(base, load, Row{{b[0].words[0], b[0].words[1], a[0].words[2], a[0].words[3]}});
}

void check_full_return_queue(const Line& a, const Line& b) {
  constexpr unsigned src = base + 64, cold = base + 128;
  request(src, load); refill(src, 2, a); response(a[0]);
  request(base, store, b[0], 0xffff, true, 0xd0);
  const auto owner = accept_request(base, 7);
  request(base + 16, store, b[1], 0xffff, true, 0xd1);

  // Force admission retries with a competing speculative lookup. Fill
  // the return queue while the older disjoint store waits for ownership.
  pipeline_lookup_in.pbits.paddress = src;
  pipeline_lookup_in.pbits.paccess = load;
  pipeline_lookup_in.pvalid = 1;
  for (unsigned i = 0; i < replay_slots - 1; ++i)
    request(src + 16*(i%4), load, {}, 0xffff, true, i);
  pipeline_lookup_in.pvalid = 0;

  // The last hit consumes the final ticket on the same edge that a younger
  // store takes the window ingress. It must not generate a second ticket.
  request(src + 48, load, {}, 0xffff, true, replay_slots - 1);
  const auto last = test_cycles;
  const auto hits = cycles(RowHitSite, "address", src + 48).size();
  request(base + 48, store, b[3], 0xffff, true, 0xd2);
  CHECK(test_cycles == last + 1);
  CHECK(cycles(RowHitSite, "address", src + 48).size() == hits + 1);
  eval(); CHECK(cached_load_blocked && !cached_store_blocked);
  // Withhold store ownership throughout. Stream eight queued hits, then
  // drop ready mid-burst and check every remaining context and payload.
  core_in.presponse.pready = 1;
  until([] { return core_out.presponse.pvalid; });
  for (unsigned i = 0; i < 8; ++i) {
    eval();
    const auto &rsp = core_out.presponse;
    CHECK(rsp.pvalid && rsp.pbits.pcontext == i && rsp.pbits.pdata == a[i%4]);
    CHECK(!rsp.pbits.paccess_ufault);
    tick_model();
  }
  core_in.presponse.pready = 0;
  // With the sink blocked again, reuse return slots freed by the hits.
  pipeline_lookup_in.pvalid = 1;
  request(base + 32, store, b[2], 0xffff, true, 0xd3);
  for (unsigned i = 0; i < 7; ++i)
    request(src + 16*(i%4), load, {}, 0xffff, true, 0x80+i);
  pipeline_lookup_in.pvalid = 0;
  for (unsigned i = 8; i < replay_slots; ++i) response(a[i%4], i);
  for (unsigned i = 0; i < 7; ++i) response(a[i%4], 0x80+i);
  // A same-line read must wait for all four stores, and the later cold
  // load must not pass that read even if it acquires its line independently.
  request(base + 32, load, {}, 0xffff, true, 0xdf);
  request(cold, load, {}, 0xffff, true, 0xe0);
  for (unsigned i = 0; i < 8; ++i) {
    eval(); CHECK(!core_out.presponse.pvalid);
    tick_model();
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(owner, i, 2, b[i]);
  for (unsigned tag = 0xd0; tag <= 0xd3; ++tag) response({}, tag);
  response(b[2], 0xdf);
  refill(cold, 2, a); response(a[0], 0xe0);
  until([] { return core_out.pdrained; });
  eval(); CHECK(!core_out.presponse.pvalid);
}

void check_vector_row_order(const Line& a, const Line& b, StoreConflict conflict) {
  constexpr unsigned dst = base, src = base+64;
  request(src, store, a[0]); refill(src, 7, a); response({});
  // Advance the return ring so the following data tickets wrap.
  pipeline_lookup_in.pbits.paddress = src;
  pipeline_lookup_in.pbits.paccess = load;
  for (unsigned i = 0; i < replay_slots-3; ++i) {
    pipeline_lookup_in.pvalid = 1; request(src, load); pipeline_lookup_in.pvalid = 0;
    response(a[0]);
  }
  request(dst, store, b[0], 0xffff, true, 0xd0);
  const auto txn = accept_request(dst, 7); // Hold the oldest store in acquisition.
  request(conflict == StoreConflict::Queued ? src : dst+16, store, b[1], 0xffff, true, 0xd1);
  // Use a *different row* on the conflicting line, followed by a disjoint hit.
  pipeline_lookup_in.pvalid = 1; // Compete with the authorized demand reads.
  request(conflict == StoreConflict::Retained ? dst+48 : src+16, load, {}, 0xffff, true, 0xd2);
  request(src+32, load, {}, 0xffff, true, 0xd3);
  request(src, load, {}, 0xffff, true, 0xd4);
  pipeline_lookup_in.pvalid = 0;
  if (conflict != StoreConflict::None) {
    for (unsigned n = 0; n < 16; ++n) {
      eval(); CHECK(!core_out.presponse.pvalid); tick_model();
    }
  } else {
    // Captured bytes must remain stable until a load or ACK transfers.
    until([] { return core_out.presponse.pvalid; });
    for (unsigned n = 0; n < 12; ++n) {
      eval(); CHECK(core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0xd2 &&
                    core_out.presponse.pbits.pdata == a[1]); tick_model();
    }
    // Keep load data blocked across the store refill. Both ACKs must
    // displace the offered load while its bytes remain queued and ordered.
  }
  for (unsigned i = 0; i < 4; ++i) refill_packet(txn, i, 2, a[i]);
  if (conflict == StoreConflict::None)
    until([] { return core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0xd0; });
  response({}, 0xd0);
  if (conflict == StoreConflict::None)
    until([] { return core_out.presponse.pvalid && core_out.presponse.pbits.pcontext == 0xd1; });
  response({}, 0xd1);
  response(conflict == StoreConflict::Retained ? a[3] : a[1], 0xd2);
  response(a[2], 0xd3); response(conflict == StoreConflict::Queued ? b[1] : a[0], 0xd4);
  until([] { return core_out.pdrained; });
  eval(); CHECK(!core_out.presponse.pvalid);
}

static void check_nonallocating_loads(const Line& a, const Line& b) {
  // These three addresses share a set in the four-set, two-way fixture.
  constexpr auto dirty = base;
  constexpr auto clean = base + 256;
  constexpr auto stream = base + 512;
  request(dirty, store, b[0]); refill(dirty, 7, a); response({});
  request(clean, load); refill(clean, 2, a); response(a[0]);

  for (unsigned locality : {1u, 2u, 3u, 4u}) { // P1, Pall, S1, All
    for (unsigned read = 0; read < 2; ++read) {
      request(stream, load, {}, 0xffff, true, 0x97, doubleword, atomic_swap, locality);
      refill(stream, 2, b);
      response(b[0]);
      until([] { return core_out.pdrained; });
      hit(dirty, load, b[0]);
      hit(clean, load, a[0]);
    }
  }
}

int main() {
  rheg::graph().bind_manifest(rheg_generated::manifest());
  // Foreground-only CHI scripts neither issue nor service background cleans.
  quiesce_prefetch = 1;
  return run_wide_l1d([](const Line& a, const Line& b) {
    reset = 1; tick_model(); reset = 0;
    check_scalar_forwarding(a);
    for (bool store_miss : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      check_way_under_miss(a, b, store_miss);
    }
    reset = 1; tick_model(); reset = 0;
    check_nonallocating_loads(a, b);
    for (auto conflict : {StoreConflict::None, StoreConflict::Queued, StoreConflict::Retained}) {
      reset = 1; tick_model(); reset = 0;
      check_vector_row_order(a, b, conflict);
    }
    reset = 1; tick_model(); reset = 0;
    check_older_load_barrier(a);
    reset = 1; tick_model(); reset = 0;
    check_scalar_load_order(a, b);
    for (auto mode : {ReturningLoad::Hit, ReturningLoad::SameSet, ReturningLoad::Miss}) {
      reset = 1; tick_model(); reset = 0;
      check_scalar_during_load_return(a, b, mode);
    }
    for (bool conflict : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      check_paired_load_retry(a, b, conflict);
    }
    reset = 1; tick_model(); reset = 0;
    check_concurrent_data_and_ack(a, b);
    reset = 1; tick_model(); reset = 0;
    check_store_ack_credits(a, b);
    for (bool pop : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      check_refill_ack_credit(a, b, pop);
    }
    for (bool retry : {false, true}) {
      for (bool cold : {false, true}) {
        for (bool alias_head : {false, true}) {
          reset = 1; tick_model(); reset = 0;
          check_store_admission(a, b, retry, cold, alias_head);
        }
      }
    }
    for (bool alias : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      check_spill_handoff(a, b, alias);
    }
    for (auto op : {store, amo, sc}) {
      reset = 1; tick_model(); reset = 0;
      check_serial_return_credit(a, b, op);
    }
    reset = 1; tick_model(); reset = 0;
    check_full_return_queue(a, b);
    reset = 1; tick_model(); reset = 0;
    check_miss_after_early_load(a);
    reset = 1; tick_model(); reset = 0;
    check_early_refill_retry(a, b);
    check_victim_tag_retry_and_snoop(a, b);
    quiesce_prefetch = 0;
    check_high_resident_tag(b);
    reset = 1; tick_model(); reset = 0;
    check_hint_handoff(a, b);
    reset = 1; tick_model(); reset = 0;
    check_candidate_priority(a);
    reset = 1; tick_model(); reset = 0;
    check_last_slot_reserved(a);
    reset = 1; tick_model(); reset = 0;
    check_cleaner_probe_capacity(a, b);
    reset = 1; tick_model(); reset = 0;
    check_prefetch_probe_filters(a, b);
    check_prefetch_publication_credit(a, b);
    reset = 1; tick_model(); reset = 0;
    for (bool second : {false, true}) {
      check_resident_handoff(a, b, second);
      reset = 1; tick_model(); reset = 0;
    }
    for (bool bypass : {false, true}) {
      check_queued_prefetch_use(a, b, bypass);
      reset = 1; tick_model(); reset = 0;
    }
    check_reserved_victim(a, b);
    reset = 1; tick_model(); reset = 0;
    check_captured_rows_survive_eviction(a, b);
    reset = 1; tick_model(); reset = 0;
    quiesce_prefetch = 0;
    check_store_during_publication(a, b);
    reset = 1; tick_model(); reset = 0;
    for (auto race : {LoadVictimRace::Selected, LoadVictimRace::NoVictim, LoadVictimRace::Returning}) {
      check_queued_load_victim(a, b, race);
      reset = 1; tick_model(); reset = 0;
    }
    for (auto race : {VictimRace::None, VictimRace::Commit, VictimRace::Drain}) {
      check_clean_victim(a, b, race);
      reset = 1; tick_model(); reset = 0;
    }
    for (auto use : {PrefetchUse::Waiters, PrefetchUse::Discard, PrefetchUse::LateHit, PrefetchUse::Store}) {
      check_background_acquisition(a, b, use);
      reset = 1; tick_model(); reset = 0;
    }
    for (bool reverse : {true, false}) {
      quiesce_prefetch = 0;
      check_prefetch_disposition(a, reverse);
      quiesce_prefetch = 1;
      reset = 1; tick_model(); reset = 0;
      check_replay_load_credits(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_store_replay_permission(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_refill_forwarding(a, reverse);
      reset = 1; tick_model(); reset = 0;
      check_mshr_reuse(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_overlapping_loads(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_miss_barrier(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_store_miss_admission(a, b, reverse);
      check_two_dirty_misses(a, b, reverse);
      check_buffered_replacement(a, b, reverse);
      check_buffered_head_turn(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
      check_store_behind_load(a, b, reverse);
      reset = 1; tick_model(); reset = 0;
    }
    for (bool same_set : {false, true}) {
      check_head_load_during_compack(a, b, same_set);
      reset = 1; tick_model(); reset = 0;
    }
    for (unsigned delay = 0; delay < 8; ++delay) {
      check_store_head_under_refill(a, b, delay);
      reset = 1; tick_model(); reset = 0;
    }
    check_publication_with_disjoint_store_miss(a, b);
    reset = 1; tick_model(); reset = 0;
    check_hit_after_forwarded_leader(a, b);
    reset = 1; tick_model(); reset = 0;
    check_same_set_replay(a, b);
    reset = 1; tick_model(); reset = 0;
    check_ordered_refill_credit(a, b);
    reset = 1; tick_model(); reset = 0;
    check_full_forward_responses(a, b);
    reset = 1; tick_model(); reset = 0;
    check_demand_window(a, b);
    reset = 1; tick_model(); reset = 0;
    check_invalidated_head(a, b);
    reset = 1; tick_model(); reset = 0;
    check_installed_store(a, b);
    for (bool different_row : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      check_certified_read_overlap(a, b, different_row);
    }
    for (auto race : {ReplayRace::None, ReplayRace::Reuse, ReplayRace::Downgrade}) {
      reset = 1; tick_model(); reset = 0;
      check_installed_way(a, b, race);
    }
    reset = 1; tick_model(); reset = 0;
    check_shared_upgrade_barrier(a, b);
    reset = 1; tick_model(); reset = 0;
    check_bank_overlap(a, b);
    reset = 1; tick_model(); reset = 0;
    check_squashed_store_stays_clean(a);
    for (int first : {-1, 1, 2}) check_victim_refill(a, b, first);
  });
}
