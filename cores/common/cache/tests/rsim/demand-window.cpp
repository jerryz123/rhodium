// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    auto drive = [](unsigned tag, bool store) {
      ingress_in.pvalid = 1;
      auto &offer = ingress_in.pbits;
      offer.pwrite_uoperand = store;
      offer.prequest.pcontext = tag;
      offer.prequest.paddress = 0x1000 + 64 * tag;
      offer.prequest.paccess = store ? 2 : 1;
      offer.prequest.plocality = 0;
      offer.prequest.pdata.words[0] = tag;
      offer.prequest.pbyte_umask = tag;
      if (store) queued_store_set = tag % 64;
      else incoming_line = offer.prequest.paddress >> 6;
      eval();
      offer.pnominate = store ? nominate_store : nominate_spill;
    };
    auto offer = [&](unsigned tag, bool store) {
      drive(tag, store);
      eval(); CHECK(ingress_out.pready);
    };
    auto push = [&](unsigned tag, bool store) {
      offer(tag, store); tick_model(); ingress_in.pvalid = 0;
    };
    auto check_head = [](unsigned tag, bool store) {
      eval();
      const auto &req = egress_out.pbits;
      CHECK(egress_out.pvalid && req.pcontext == tag && req.paddress == 0x1000 + 64 * tag);
      CHECK(req.paccess == (store ? 2 : 1));
      if (store) CHECK(req.pdata.words[0] == tag && req.pbyte_umask == tag);
    };

    // The two candidates disagree. Release the head as the winner enters;
    // a different tag in the departing set must still lose its nomination.
    for (bool store : {false, true}) {
      for (bool alias : {false, true}) {
        push(1, true);
        push(2, false);
        incoming_line = 64 + (alias ? 3 : 1);
        queued_store_set = alias ? 3 : 1;
        const unsigned winner = alias ? 65 : 3;
        offer(winner, store);
        CHECK(bool(nominate_spill) == (store ? alias : !alias));
        CHECK(bool(nominate_store) == (store ? !alias : alias));
        CHECK(discover_out.pvalid && discover_out.pbits.pcontext == 2);
        discover_in.pready = egress_in.pready = 1;
        tick_model();
        discover_in.pready = egress_in.pready = ingress_in.pvalid = 0;
        check_head(2, false);
        CHECK(count == 2 && bool(discover_out.pvalid) == !alias);
        if (!alias) CHECK(discover_out.pbits.pcontext == winner);
        egress_in.pready = 1;
        tick_model(); check_head(winner, store); tick_model();
        egress_in.pready = 0;
      }
    }

    // An interior LR or non-default store blocks both candidates, even in
    // other sets. Removing it opens discovery for new offers only.
    for (bool lr : {false, true}) {
      push(1, true);
      drive(2, !lr);
      if (lr) ingress_in.pbits.prequest.paccess = 3;
      else ingress_in.pbits.prequest.plocality = 1;
      ingress_in.pbits.pnominate = 0;
      eval(); CHECK(ingress_out.pready); tick_model();
      queued_store_set = 4;
      push(3, false);
      eval(); CHECK(!nominate_spill && !nominate_store && !discover_out.pvalid);
      egress_in.pready = 1;
      tick_model();
      push(4, true);
      egress_in.pready = 0;
      check_head(3, false);
      CHECK(!discover_out.pvalid);
      push(5, false);
      eval(); CHECK(discover_out.pvalid && discover_out.pbits.pcontext == 5);
      egress_in.pready = 1;
      tick_model(); tick_model(); tick_model();
      egress_in.pready = 0;
    }

    // With just one free operand, each transfer consumes the last slot
    // and releases a different one. Stop one past the second wrap so a
    // stale free boundary cannot match its starting position by accident.
    constexpr unsigned slots = 16;
    unsigned oldest = 1, incoming = 1;
    for (unsigned i = 0; i < slots - 1; ++i) push(incoming++, true);
    egress_in.pready = 1;
    for (unsigned i = 0; i < 2 * slots + 1; ++i) {
      offer(incoming++, true);
      check_head(oldest++, true);
      CHECK(count == slots - 1 && write_room);
      tick_model();
    }
    egress_in.pready = 0;
    push(incoming++, true);
    drive(incoming, true);
    egress_in.pready = 1;
    check_head(oldest++, true);
    CHECK(count == slots && read_room && !write_room && !ingress_out.pready);
    tick_model();
    egress_in.pready = 0;
    push(incoming, true);
    egress_in.pready = 1;
    for (unsigned remaining = slots; remaining; --remaining) {
      check_head(oldest++, true);
      CHECK(count == remaining && bool(write_room) == (remaining < slots));
      tick_model();
    }
    egress_in.pready = 0;
    eval(); CHECK(!count && write_room);

    // A free descriptor is not a store credit. Change and withdraw stalled
    // offers, then release the oldest operand while the next store waits.
    for (unsigned tag = 1; tag <= 16; ++tag) push(tag, true);
    for (unsigned tag : {81u, 82u, 83u}) {
      drive(tag, true);
      ingress_in.pvalid = tag != 82;
      check_head(1, true);
      CHECK(count == 16 && read_room && !write_room && !ingress_out.pready);
      tick_model();
    }
    egress_in.pready = 1;
    check_head(1, true);
    CHECK(!ingress_out.pready);
    tick_model();
    egress_in.pready = 0;
    push(17, true);

    // Fill all 24 descriptors. An interior release cannot make its ID
    // available until the next cycle, even with a load waiting at ingress.
    for (unsigned tag = 18; tag <= 25; ++tag) push(tag, false);
    for (unsigned tag : {91u, 92u}) {
      drive(tag, false);
      check_head(2, true);
      CHECK(count == 24 && !read_room && !ingress_out.pready);
      tick_model();
    }
    eval();
    CHECK(row_candidate_out.pvalid && bypass_load.pcontext == 18);
    bypass_return_in.pbits = row_candidate_out.pbits;
    bypass_return_in.pvalid = bypass_complete = 1;
    check_head(2, true);
    CHECK(returned_live && returned_load.pcontext == 18 && !ingress_out.pready);
    tick_model();
    bypass_return_in.pvalid = bypass_complete = 0;
    eval();
    CHECK(count == 23 && !returned_live && ingress_out.pready);
    push(26, false);
    eval();
    CHECK(count == 24 && returned_live && returned_load.pcontext == 26);

    // Head retirement also returns credit only after the edge.
    drive(27, false);
    egress_in.pready = 1;
    check_head(2, true);
    CHECK(!ingress_out.pready);
    tick_model();
    egress_in.pready = 0;
    check_head(3, true);
    CHECK(count == 23 && ingress_out.pready && write_room);
    push(27, false);

    // One operand is still free, but the last descriptor went to a load.
    // A waiting store cannot borrow a descriptor on its release edge.
    drive(28, true);
    egress_in.pready = 1;
    check_head(3, true);
    CHECK(count == 24 && !write_room && !ingress_out.pready);
    tick_model();
    egress_in.pready = 0;
    push(28, true);
    egress_in.pready = 1;
    for (unsigned tag = 4; tag <= 28; ++tag) {
      if (tag == 18) continue;
      check_head(tag, tag <= 17 || tag == 28);
      tick_model();
    }
    egress_in.pready = 0;
    eval(); CHECK(!count && !egress_out.pvalid && write_room);

    // Release the head and the first load behind a run of stores. Sweep
    // every depth and reachable interior rank, including a tail load.
    for (unsigned depth = 2; depth <= 24; ++depth) {
      for (unsigned rank = 1; rank < depth && rank <= slots; ++rank) {
        for (unsigned i = 0; i < depth; ++i) push(i + 1, i < rank);
        eval();
        CHECK(row_candidate_out.pvalid && bypass_load.pcontext == rank + 1);
        const auto head = issue_out.pbits;
        const auto interior = row_candidate_out.pbits;
        bypass_return_in.pbits = interior;
        bypass_return_in.pvalid = bypass_complete = egress_in.pready = 1;
        const bool store = rank < slots;
        drive(depth + 1, store);
        check_head(1, true);
        CHECK(bool(ingress_out.pready) == (depth < 24));
        CHECK(returned_live && returned_load.pcontext == rank + 1);
        tick_model();
        ingress_in.pvalid = bypass_return_in.pvalid = bypass_complete = egress_in.pready = 0;
        eval();
        CHECK(count == depth - 2 + (depth < 24) && !returned_live);
        bypass_return_in.pbits = head;
        eval(); CHECK(!returned_live);
        if (depth == 24) push(depth + 1, store);

        egress_in.pready = 1;
        for (unsigned i = 1; i < depth; ++i) {
          if (i == rank) continue;
          check_head(i + 1, i < rank);
          tick_model();
        }
        check_head(depth + 1, store);
        tick_model();
        egress_in.pready = 0;
        eval(); CHECK(!count && !egress_out.pvalid);
      }
    }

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
