// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include "test-sites.h"

int main() {
  return run_test([] {
    auto& graph = rheg::graph();
    graph.bind_manifest(rheg_generated::manifest());
    reset = 1;
    tick_model();
    reset = 0;

    auto offer = [&](unsigned index) {
      auto& req = port_in.preq;
      req.pvalid = 1;
      req.pbits.popcode = 4; // ReadNoSnp
      req.pbits.ptgt_uid = 9;
      req.pbits.psrc_uid = 3;
      req.pbits.ptxn_uid = 10 + index;
      req.pbits.paddress = 64 * index;
      req.pbits.psize_uor_unum_ureq = 6; // Four 16-byte DAT beats
      req.pbits.preturn_unid_uor_ustash_unid_uor_udata_utarget = 3;
      req.pbits.preturn_utxn_uid_uor_ustash_ulpid = 20 + index;
      eval();
    };
    auto request = [&](unsigned index) {
      offer(index);
      for (unsigned wait = 0; !port_out.preq.pready && wait < 32; ++wait) tick_model();
      CHECK(port_out.preq.pready);
      tick_model();
      port_in.preq = {};
      CHECK(graph.nodes.contains({site_request, index}));
    };
    auto& ready = port_in.pdat.presponse.pready;
    const auto& dat = port_out.pdat.presponse;
    ready = 0;
    request(0);
    request(1);
    offer(2);
    // Three completion entries and three queued operations can absorb A and
    // half of B. C has a free transaction slot but must not replace B yet.
    for (unsigned stall = 0; stall < 12; ++stall) {
      CHECK(!port_out.preq.pready);
      tick_model();
    }
    CHECK(graph.nodes.size() == 2 && graph.edges.empty());

    for (unsigned i = 0; i < 12; ++i) {
      const unsigned owner = i / 4;
      eval();
      for (unsigned wait = 0; !dat.pvalid && wait < 32; ++wait) tick_model();
      CHECK(dat.pvalid);
      const auto held_data = dat.pbits.pdata;
      for (unsigned stall = 0; stall < 3; ++stall) {
        CHECK(dat.pvalid && dat.pbits.popcode == 4); // CompData
        CHECK(dat.pbits.pdata == held_data && dat.pbits.pbyte_uenable == 0xffff);
        CHECK(dat.pbits.ptxn_uid == 20 + owner && dat.pbits.pdata_uid == i % 4);
        tick_model();
        if (i < 2) CHECK(!port_out.preq.pready);
        CHECK(graph.edges.size() == i);
      }
      ready = 1;
      eval();
      CHECK(dat.pvalid && dat.pbits.ptxn_uid == 20 + owner && dat.pbits.pdata_uid == i % 4);
      tick_model();
      ready = 0;
      if (i == 1) {
        // Releasing A's second beat makes room for B's final operation.
        // Accept C before A retires, then stall DAT again across the handoff.
        for (unsigned wait = 0; !port_out.preq.pready && wait < 8; ++wait) tick_model();
        CHECK(port_out.preq.pready);
        tick_model();
        port_in.preq = {};
        CHECK(graph.nodes.contains({site_request, 2}));
      }
      rheg::Ref child{site_read_data, i};
      CHECK(graph.nodes.contains(child) && !graph.nodes.at(child).ancestry_unknown);
      CHECK(graph.edges.contains({{site_request, owner}, child}));
      CHECK(graph.nodes.size() == (i == 0 ? 2 : 3) + i + 1 && graph.edges.size() == i + 1);
    }
    ready = 1;
    tick_model();
    CHECK(!dat.pvalid && graph.nodes.size() == 15 && graph.edges.size() == 12);
    graph.validate();
  });
}
