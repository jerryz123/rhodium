// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"
#include "test-sites.h"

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
    request(base, store, dirty[0]); refill(base, 7, dirty); response({});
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
      CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid);
      chi_in.prequest_udata.pready = 1; tick_model(); chi_in.prequest_udata.pready = 0;
    }
    response({});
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
      until([] { return chi_out.presponses.pready; }); tick_model(); rsp.pvalid = 0;
      if (other_way) {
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

    // Park a store hit behind an ordered miss. Touch its sibling to start
    // cleaning the store's set, then finish the ordered miss but not the clean.
    reset = 1; tick_model(); reset = 0;
    request(base, store, dirty[0]); refill(base, 7, dirty); response({});
    request(base+stride, load); refill(base+stride, 2, other); response(other[0]);
    request(base+64, store, other[0], 0xffff, true, 1);
    const auto leader = accept_request(base+64, 7);
    request(base, store, other[1], 0xffff, true, 2);
    request(base+stride, load); response(other[0]);
    const auto cleaning = accept_request(base, 0x17);
    for (unsigned i = 0; i < 4; ++i) refill_packet(leader, i, 2, other[i]);
    response({}, 1);

    // Only background work is left. The younger store can acquire ownership
    // now, but cannot write its bytes or ACK ahead of the parked store.
    request(base+128, store, other[2], 0xffff, true, 3);
    for (unsigned i = 0; i < 32; ++i) {
      eval(); CHECK(!core_out.presponse.pvalid);
      if (chi_out.prequests.pvalid) break;
      tick_model();
    }
    eval(); CHECK(chi_out.prequests.pvalid && "independent store must acquire before cleaner grant");
    refill(base+128, 7, dirty);
    for (unsigned i = 0; i < 8; ++i) {
      eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid); tick_model();
    }
    offer_snoop(base+128, 0x52, 3); accept_snoop(); // SnpOnce: still UniqueClean.
    until([] { return chi_out.prequester_uresponses.pvalid; });
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid == 0x52);
    CHECK(chi_out.prequester_uresponses.pbits.presp == 2 && !chi_out.prequest_udata.pvalid);
    tick_model();
    finish_clean(cleaning);
    response({}, 2); response({}, 3);
    request(base+128, load); response(other[2]);
    request(base, load); response(other[1]);

    // The head has not been classified: its set is already pinned by the
    // cleaner. Four older store rows must not hide a distinct line. An
    // intervening LR, however, must bar discovery until ordered service.
    for (bool barrier : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      request(base, store, dirty[0]); refill(base, 7, dirty); response({});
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
          eval(); CHECK(!core_out.presponse.pvalid);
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
        eval(); CHECK(!core_out.presponse.pvalid && !chi_out.prequests.pvalid); tick_model();
      }
      finish_clean(pinned);
      for (unsigned i = 0; i < 4; ++i) response({}, 0x20+i);
      if (barrier) {
        refill(base+64, 7, dirty);
        response(Row{{dirty[0].words[0], dirty[0].words[1], 0, 0}}, 0x28);
        refill(base+128, 7, dirty);
      }
      response({}, 0x30); response({}, 0x31);
      request(base+128, load); response(other[2]);
      request(base+144, load); response(other[3]);
    }

    // The second set becomes eligible only while the first clean is stalled.
    for (bool retouch : {false, true}) {
      reset = 1; tick_model(); reset = 0;
      for (unsigned off : {0u, 64u}) {
        request(base+off, store, dirty[0]); refill(base+off, 7, dirty); response({});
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
        request(addr, store, dirty[0]); refill(addr, 7, dirty); response({});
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
