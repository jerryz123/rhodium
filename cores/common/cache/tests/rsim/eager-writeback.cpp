// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"
#include "test-sites.h"

void check_discovery_edge(const Line &a, const Line &b, bool copyback) {
  constexpr unsigned stride = 8*64, old_a = base, new_a = base+2*stride;
  constexpr unsigned old_b = base+64, new_b = old_b+2*stride;
  reset = 1; tick_model(); reset = 0;
  for (auto addr : {old_b, old_b+stride}) {
    request(addr, load); refill(addr, 2, b); response(b[0]);
  }
  if (copyback)
    for (auto addr : {old_a, old_a+stride}) {
      request(addr, store, a[0]); refill(addr, 7, a); store_response(dut);
    }
  request(new_a, copyback ? store : load, a[0]);
  if (copyback) {
    auto txn = accept_request(old_a, 0x1b);
    auto &rsp = chi_in.presponses;
    rsp.pbits = {}; rsp.pbits.popcode = 5; rsp.pbits.psrc_uid = 1;
    rsp.pbits.ptgt_uid = 3; rsp.pbits.ptxn_uid = txn; rsp.pbits.pdbid_uor_ugroup_uid = 0x56;
    rsp.pvalid = 1; until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
  }
  const auto ta = accept_request(new_a, copyback ? 7 : 2);
  if (copyback) {
    for (unsigned i = 0; i < 4; ++i) {
      until([] { return chi_out.prequest_udata.pvalid; });
      CHECK(chi_out.prequest_udata.pbits.pdata_uid == i && chi_out.prequest_udata.pbits.pdata == a[i]);
      if (i < 3) { chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0; }
    }
  } else {
    chi_in.prequester_uresponses.pready = 0;
    for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
    until([] { return chi_out.prequester_uresponses.pvalid; });
  }
  // An older request to a different line of A's reserved set pins the
  // classifier. B can only acquire by early discovery.
  request(new_a+stride, load);
  for (unsigned i = 0; i < 8; ++i) tick_model();
  request(new_b, load);
  tick_model(); // B's admission miss transfers into the discovery window.
  chi_in.prequest_udata.pready = copyback;
  chi_in.prequester_uresponses.pready = 1;
  tick_model(); // Last DAT or CompAck transfers on B's tag-read edge.
  chi_in.prequest_udata.pready = 0;
  tick_model(); // Release or publication coincides with B's acquisition.
  const auto &graph = rheg::graph();
  std::optional<std::uint64_t> discovery, completion;
  for (const auto &[ref, node] : graph.nodes) {
    if (ref.site == DiscoverSite && graph.field(ref, "address").unsigned_value() == new_b)
      discovery = node.cycle;
    if (!copyback && ref.site == InstallSite && graph.field(ref, "index").unsigned_value() == 0)
      completion = node.cycle;
    for (auto site : WritebackSites)
      if (copyback && ref.site == site && graph.field(ref, "address").unsigned_value() == old_a)
        completion = node.end_cycle;
  }
  CHECK(discovery.has_value());
  CHECK(discovery == completion);
  const auto tb = accept_request(new_b, 2);
  // Before B gets any DAT, its PLRU victim must already be invalid.
  // A's disjoint publication/invalidation must also have survived.
  auto probe = [](unsigned address, unsigned state) {
    offer_snoop(address, 0x53, 3); accept_snoop();
    until([] { CHECK(!chi_out.prequest_udata.pvalid); return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x53 && chi_out.prequester_uresponses.pbits.presp == state);
    tick_model();
  };
  probe(old_b, 0); probe(copyback ? old_a : new_a, copyback ? 0 : 1);
  for (unsigned i = 0; i < 4; ++i) refill_packet(tb, i, 1, b[i]);
  until([] { return chi_out.prequester_uresponses.pvalid; });
  tick_model(); tick_model();
  probe(new_b, 1);
}

void check_same_set_discovery_wait(const Line &a, const Line &b) {
  constexpr unsigned sibling = base + 8*64;
  reset = 1; tick_model(); reset = 0;
  request(base, load);
  const auto ta = accept_request(base, 2);
  chi_in.prequester_uresponses.pready = 0;
  for (unsigned i = 0; i < 4; ++i) refill_packet(ta, i, 1, a[i]);
  request(sibling, load);
  for (unsigned i = 0; i < 12; ++i) {
    eval(); CHECK(chi_out.prequester_uresponses.pvalid && !chi_out.prequests.pvalid);
    tick_model();
  }
  chi_in.prequester_uresponses.pready = 1;
  tick_model(); // CompAck, then publication; the outgoing owner still reserves this set.
  eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
  refill(sibling, 2, b);
  response(a[0]); response(b[0]);
  hit(base, load, a[0]); hit(sibling, load, b[0]);
}

int main() {
  constexpr unsigned stride = 8 * 64; // Another way in the same set.
  return run_test([&] {
    rheg::graph().bind_manifest(rheg_generated::manifest());
    node_id = 3;
    chi_in.prequester_uresponses.pready = 1;
    reset = 1; tick_model(); reset = 0;
    Line dirty{}, other{};
    for (unsigned i = 0; i < 4; ++i) {
      dirty[i].words[0] = 0xa100 + i;
      other[i].words[0] = 0xb200 + i;
    }
    check_discovery_edge(dirty, other, false);
    check_discovery_edge(dirty, other, true);
    check_same_set_discovery_wait(dirty, other);
    reset = 1; tick_model(); reset = 0;
    request(base, store, dirty[0]); refill(base, 7, dirty); store_response(dut);
    request(base+stride, load); refill(base+stride, 2, other); response(other[0]);
    until([] { return core_out.pdrained; });
    hit(base+stride, load, other[0]);
    const auto id = accept_request(base, 0x17);
    unsigned live_clean = 0;
    for (const auto &[ref, node] : rheg::graph().nodes) {
      for (auto site : WritebackSites) if (ref.site == site && !node.end_cycle) {
        CHECK(rheg::graph().field(ref, "address").unsigned_value() == base);
        CHECK(rheg::graph().field(ref, "opcode").unsigned_value() == 0x17);
        ++live_clean;
      }
    }
    CHECK(live_clean == 1);
    // No copyback grant: resident bytes in the other way can retire through
    // both demand interfaces, even when the authorized reply is backpressured.
    hit(base+stride+16, load, other[1]);
    request(base+stride+32, load); response(other[2]);
    for (unsigned address : {base, base+2*stride}) {
      auto &lookup = pipeline_lookup_in;
      lookup.pbits = {}; lookup.pbits.paccess = load; lookup.pbits.paddress = address;
      lookup.pvalid = 1; tick_model(); lookup.pvalid = 0;
      pipeline_in.prequest = lookup; pipeline_in.prequest.pvalid = 1;
      eval(); CHECK(pipeline_out.presponse.pvalid && pipeline_out.presponse.pbits.poutcome == 3);
      CHECK(!chi_out.prequests.pvalid);
      tick_model(); pipeline_in.prequest.pvalid = 0;
    }
    request(base, store, other[0]);
    auto &rsp = chi_in.presponses;
    rsp.pbits = {}; rsp.pbits.popcode = 5; rsp.pbits.psrc_uid = 1;
    rsp.pbits.ptgt_uid = 3; rsp.pbits.ptxn_uid = id; rsp.pbits.pdbid_uor_ugroup_uid = 0x51;
    rsp.pvalid = 1; until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
    for (unsigned i = 0; i < 4; ++i) {
      until([] { return chi_out.prequest_udata.pvalid; });
      auto d = chi_out.prequest_udata.pbits;
      CHECK(d.presp == 6 && d.pbyte_uenable == 0xffff && d.pdata_uid == i && d.pdata == dirty[i]);
      CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid && !chi_out.prequests.pvalid);
      chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
    }
    store_response(dut);
    hit(base, load, other[0]);
    hit(base+stride, load, other[0]);
    // A second clean proves the queued store re-dirtied the retained line.
    const auto second = accept_request(base, 0x17);
    dirty[0] = other[0];
    snoop_dirty_line(base, dirty, 0x34); // Invalidate before the clean grant.
    rsp.pbits.ptxn_uid = second;
    rsp.pvalid = 1; until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
    for (unsigned i = 0; i < 4; ++i) {
      until([] { return chi_out.prequest_udata.pvalid; });
      const auto &d = chi_out.prequest_udata.pbits;
      CHECK(d.presp == 0 && d.pbyte_uenable == 0 && d.pdata_uid == i);
      chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
    }
    request(base, load); refill(base, 2, dirty); response(dirty[0]);

    auto finish_clean = [&](unsigned txn, unsigned other_way = 0) {
      rsp.pbits.ptxn_uid = txn; rsp.pvalid = 1;
      until([] { return chi_out.presponses.pready; });
      auto &lookup = pipeline_lookup_in;
      if (other_way) {
        // Read the sibling in the same set on the WriteCleanFull grant.
        lookup.pbits = {};
        lookup.pbits.paddress = other_way + 16;
        lookup.pbits.paccess = load;
        lookup.pbits.pwidth = doubleword;
        lookup.pbits.praw_ubeat = 1;
        lookup.pbits.pbyte_umask = 0xffff;
        lookup.pvalid = 1;
        eval(); CHECK(chi_out.presponses.pready);
      }
      tick_model(); rsp.pvalid = lookup.pvalid = 0;
      if (other_way) {
        pipeline_in.prequest = lookup; pipeline_in.prequest.pvalid = 1;
        eval(); CHECK(pipeline_out.presponse.pvalid && pipeline_out.presponse.pbits.poutcome == 1);
        CHECK(pipeline_out.presponse.pbits.pdata == other[1]);
        tick_model(); pipeline_in.prequest.pvalid = 0;
        // Holding DAT back must not pin unrelated bytes after the permission change.
        until([] { return chi_out.prequest_udata.pvalid; });
        hit(other_way + 48, load, other[3]);
      }
      for (unsigned i = 0; i < 4; ++i) {
        until([] { return chi_out.prequest_udata.pvalid; });
        CHECK(chi_out.prequest_udata.pbits.pdata == dirty[i]);
        chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
      }
    };

    // A store to a different owned way of the cleaner's set must wait. Once
    // the clean releases the set it must retire even with B's CompAck held.
    reset = 1; tick_model(); reset = 0;
    request(base, store, dirty[0]); refill(base, 7, dirty); store_response(dut);
    request(base+stride, load);
    const auto warm = accept_request(base+stride, 2);
    for (unsigned i = 0; i < 4; ++i) refill_packet(warm, i, 2, other[i]);
    response(other[0]);
    hit(base+stride, load, other[0]);
    const auto held_clean = accept_request(base, 0x17);
    request(base+stride, store, other[2], 0xffff, true, 0x41);
    request(base+64, store, other[3], 0xffff, true, 0x42);
    const auto disjoint = accept_request(base+64, 7);
    chi_in.prequester_uresponses.pready = 0;
    for (unsigned i = 0; i < 4; ++i) refill_packet(disjoint, i, 2, dirty[i]);
    until([] { return chi_out.prequester_uresponses.pvalid; });
    for (unsigned i = 0; i < 12; ++i) {
      eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid); tick_model();
    }
    finish_clean(held_clean);
    store_response(dut, 0x41);
    eval(); CHECK(chi_out.prequester_uresponses.pvalid && !store_ack_out.pvalid && !core_out.presponse.pvalid);
    chi_in.prequester_uresponses.pready = 1;
    store_response(dut, 0x42);
    hit(base+stride, load, other[2]); hit(base+64, load, other[3]);

    // Park a store hit behind an ordered miss. Touch its sibling to start
    // cleaning the store's set, then finish the ordered miss but not the clean.
    reset = 1; tick_model(); reset = 0;
    request(base, store, dirty[0]); refill(base, 7, dirty); store_response(dut);
    request(base+stride, load); refill(base+stride, 2, other); response(other[0]);
    request(base+64, store, other[0], 0xffff, true, 1);
    const auto leader = accept_request(base+64, 7);
    request(base, store, other[1], 0xffff, true, 2);
    request(base+stride, load); response(other[0]);
    const auto cleaning = accept_request(base, 0x17);
    for (unsigned i = 0; i < 4; ++i) refill_packet(leader, i, 2, other[i]);
    store_response(dut, 1);

    // Only background work is left. The younger store can acquire ownership
    // now, but cannot write its bytes or ACK ahead of the parked store.
    request(base+128, store, other[2], 0xffff, true, 3);
    for (unsigned i = 0; i < 32; ++i) {
      eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid);
      if (chi_out.prequests.pvalid) break;
      tick_model();
    }
    eval(); CHECK(chi_out.prequests.pvalid && "independent store must acquire before cleaner grant");
    refill(base+128, 7, dirty);
    for (unsigned i = 0; i < 8; ++i) {
      eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid && !chi_out.prequests.pvalid); tick_model();
    }
    offer_snoop(base+128, 0x52, 3); accept_snoop(); // SnpOnce: still UniqueClean.
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x52);
    CHECK(chi_out.prequester_uresponses.pbits.presp == 2 && !chi_out.prequest_udata.pvalid);
    tick_model();
    finish_clean(cleaning);
    store_response(dut, 2); store_response(dut, 3);
    request(base+128, load); response(other[2]);
    request(base, load); response(other[1]);

    // The head has not been classified: its set is already pinned by the
    // cleaner. Four older store rows must not hide a distinct line. An
    // intervening LR, however, must bar discovery until ordered service.
    for (bool barrier : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      request(base, store, dirty[0]); refill(base, 7, dirty); store_response(dut);
      request(base+stride, load); refill(base+stride, 2, other); response(other[0]);
      hit(base+stride, load, other[0]);
      const auto pinned = accept_request(base, 0x17);
      for (unsigned i = 0; i < 4; ++i)
        request(base+16*i, store, other[i], 0xffff, true, 0x20+i);
      if (barrier) request(base+64, lr, {}, 0xff, false, 0x28);
      request(base+128, store, other[2], 0xffff, true, 0x30);
      request(base+144, store, other[3], 0xffff, true, 0x31);
      if (!barrier) {
        for (unsigned n = 0; n < 32; ++n) {
          eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid);
          if (chi_out.prequests.pvalid) break;
          tick_model();
        }
        eval(); CHECK(chi_out.prequests.pvalid && "disjoint store miss hidden by unclassified rows");
        refill(base+128, 7, dirty);
        offer_snoop(base+128, 0x53, 3); accept_snoop();
        until([] { return chi_out.prequester_uresponses.pvalid; });
        CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x53);
        CHECK(chi_out.prequester_uresponses.pbits.presp == 2); // UniqueClean.
        tick_model();
      }
      for (unsigned n = 0; n < 16; ++n) {
        eval(); CHECK(!store_ack_out.pvalid && !core_out.presponse.pvalid && !chi_out.prequests.pvalid); tick_model();
      }
      finish_clean(pinned);
      for (unsigned i = 0; i < 4; ++i) store_response(dut, 0x20+i);
      if (barrier) {
        refill(base+64, 7, dirty);
        response(Row{{dirty[0].words[0], dirty[0].words[1], 0, 0}}, 0x28);
        refill(base+128, 7, dirty);
      }
      store_response(dut, 0x30); store_response(dut, 0x31);
      request(base+128, load); response(other[2]);
      request(base+144, load); response(other[3]);
    }

    // The second set becomes eligible only while the first clean is stalled.
    for (bool retouch : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      for (unsigned off : {0u, 64u}) {
        request(base+off, store, dirty[0]); refill(base+off, 7, dirty); store_response(dut);
        request(base+off+stride, load); refill(base+off+stride, 2, other); response(other[0]);
      }
      hit(base+stride, load, other[0]);
      const auto first = accept_request(base, 0x17);
      hit(base+stride+64, load, other[0]);
      if (retouch) hit(base+64, load, dirty[0]); // Now the PLRU way is clean.
      for (unsigned n = 0; n < 8; ++n) tick_model();
      finish_clean(first, base+stride);
      if (!retouch) {
        accept_request(base+64, 0x17);
      } else {
        for (unsigned n = 0; n < 16; ++n) {
          eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
        }
      }
    }

    // Hold one clean and nominate five distinct sets. Keep just one of these
    // victims cold on each run so probe-time slot contention cannot mask FIFO depth.
    for (unsigned cold = 1; cold <= 5; ++cold) {
      reset = 1; tick_model(); reset = 0;
      for (unsigned s = 0; s <= 5; ++s) {
        const auto addr = base + 64*s;
        request(addr, store, dirty[0]); refill(addr, 7, dirty); store_response(dut);
        request(addr+stride, load); refill(addr+stride, 2, other); response(other[0]);
      }
      hit(base+stride, load, other[0]);
      const auto held = accept_request(base, 0x17);
      for (unsigned s = 1; s <= 5; ++s) hit(base+stride+64*s, load, other[0]);
      for (unsigned s = 1; s <= 5; ++s)
        if (s != cold) hit(base+64*s, load, dirty[0]);
      finish_clean(held);
      if (cold <= 4) finish_clean(accept_request(base+64*cold, 0x17));
      for (unsigned n = 0; n < 16; ++n) {
        eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
      }
    }
  });
}
