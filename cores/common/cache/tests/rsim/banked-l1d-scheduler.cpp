// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    auto fill = [](unsigned row, unsigned value) {
      fill_in.pvalid = 1;
      fill_in.pbits.prow_unumber = row;
      fill_in.pbits.pmask = 0xffff;
      fill_in.pbits.pdata.words[0] = value;
    };
    auto lookup = [](auto &port, unsigned row, bool data = true) {
      port.pvalid = 1;
      port.pbits.prow = row;
      port.pbits.pwith_udata = data;
    };
    for (unsigned i = 0; i < 8; ++i) {
      fill(i, 0x100+i);
      eval(); CHECK(fill_out.pready); tick_model();
    }
    // A scalar load can borrow one bank turn from an eager clean. Keep
    // the load stream active and the clean row stable through the grant.
    fill_in.pvalid = 0;
    // Rows 0 and 5 have independent tag and row banks. A service offer
    // takes precedence even when its own bank is temporarily unavailable.
    lookup(demand_in, 0);
    demand_in.pbits.pspeculative = 1;
    admission_in.pvalid = 1;
    admission_in.pbits.prow = 5;
    lookup(issue_in, 6);
    gather_in.pvalid = 1; gather_in.pbits = 2;
    eval(); CHECK(!issue_out.pready && !admission_out.pready && demand_out.pready);
    gather_in.pvalid = 0;
    eval(); CHECK(issue_out.pready && !admission_out.pready && demand_out.pready);
    tick_model(); issue_in.pvalid = 0;
    for (bool retry : {false, true}) {
      admission_in.pbits.pretry = retry;
      eval(); CHECK(admission_out.pready && demand_out.pready);
      tick_model(); eval();
      CHECK(!service_result_out.pvalid && row_result_out.pvalid && spec_result_out.pvalid);
      CHECK(row_result_out.pbits.prows[0].words[0] == 0x105);
      CHECK(spec_result_out.pbits.prows[0].words[0] == 0x100);
    }
    // First collide only on tags (set 4 vs set 0), then only on data.
    for (unsigned row : {17u, 4u}) {
      admission_in.pbits.prow = row;
      admission_in.pbits.pretry = 0;
      eval(); CHECK(demand_out.pready && !admission_out.pready);
      tick_model(); eval(); CHECK(spec_result_out.pvalid && !row_result_out.pvalid);
      admission_in.pbits.pretry = 1;
      eval(); CHECK(!demand_out.pready && admission_out.pready);
      tick_model(); eval(); CHECK(!spec_result_out.pvalid && row_result_out.pvalid);
    }
    admission_in = {};
    demand_in = {};
    victim_in.pvalid = 1;
    victim_in.pbits.prow = 4;
    victim_in.pbits.peager = 1;
    lookup(demand_in, 0);
    demand_in.pbits.pspeculative = 1;
    fill(4, 0x404);
    eval(); CHECK(demand_out.pready && !victim_out.pready && !fill_out.pready);
    tick_model(); fill_in.pvalid = 0;
    eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x100);
    CHECK(!victim_data_out.pvalid && !demand_out.pready && victim_out.pready);
    tick_model(); eval();
    CHECK(!spec_result_out.pvalid && victim_data_out.pvalid);
    CHECK(victim_data_out.pbits[0].words[0] == 0x104);
    // Neither unrelated banks nor tag-only reads need to delay a clean.
    lookup(demand_in, 1);
    eval(); CHECK(demand_out.pready && victim_out.pready);
    lookup(demand_in, 0, false);
    eval(); CHECK(demand_out.pready && victim_out.pready);
    // Authorized reads cannot borrow a turn, nor can a speculative read
    // displace a dirty eviction.
    lookup(demand_in, 0);
    demand_in.pbits.pspeculative = 0;
    eval(); CHECK(!demand_out.pready && victim_out.pready);
    demand_in.pbits.pspeculative = 1;
    victim_in.pbits.peager = 0;
    eval(); CHECK(!demand_out.pready && victim_out.pready);
    demand_in.pbits.pspeculative = 0;

    // Three independent row operations plus a lookup on the fourth bank.
    gather_in.pvalid = victim_in.pvalid = 1;
    gather_in.pbits = 0; victim_in.pbits.prow = 1;
    fill(2, 0x202); lookup(demand_in, 3);
    eval();
    CHECK(gather_out.pready && victim_out.pready && fill_out.pready && demand_out.pready);
    tick_model(); eval();
    CHECK(snoop_data_out.pvalid && snoop_data_out.pbits[0].words[0] == 0x100);
    CHECK(victim_data_out.pvalid && victim_data_out.pbits[0].words[0] == 0x101);
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x103);
    // Collide on row bank only. The denied lookup must not consume its
    // metadata bank: a younger metadata-only command to the same set fits.
    gather_in.pbits = 0; victim_in.pvalid = fill_in.pvalid = 0;
    lookup(issue_in, 4); lookup(demand_in, 5, false);
    eval(); CHECK(!issue_out.pready && demand_out.pready);
    tick_model(); eval();
    CHECK(!service_result_out.pvalid && spec_result_out.pvalid && !spec_result_out.pbits.pwith_udata);
    // Window and speculative lookups can use disjoint banks in one cycle.
    gather_in.pvalid = 0; lookup(demand_in, 2);
    eval(); CHECK(issue_out.pready && demand_out.pready);
    tick_model(); eval();
    CHECK(service_result_out.pbits.prows[0].words[0] == 0x104);
    CHECK(spec_result_out.pbits.prows[0].words[0] == 0x202);

    // Different local rows in bank 0. The service grant must override the
    // demand address, then a tag-only conflict must leave bank 0 idle.
    lookup(demand_in, 0);
    eval(); CHECK(issue_out.pready && !demand_out.pready);
    tick_model(); eval();
    CHECK(service_result_out.pvalid && service_result_out.pbits.prows[0].words[0] == 0x104);
    CHECK(!spec_result_out.pvalid);
    issue_in.pvalid = 0;
    probe_in.pvalid = 1; probe_in.pbits = 0;
    eval(); CHECK(probe_out.pready && !demand_out.pready);
    tick_model(); eval();
    CHECK(!service_result_out.pvalid && !spec_result_out.pvalid);

    // Squash the denied demand. A queued bypass must use its own row,
    // even when the next demand replaces it on the same return edge.
    probe_in.pvalid = demand_in.pvalid = 0;
    lookup(bypass_in, 4);
    eval(); CHECK(bypass_out.pready);
    tick_model();
    bypass_in.pvalid = 0; lookup(demand_in, 0);
    eval(); CHECK(demand_out.pready && row_result_out.pvalid && !spec_result_out.pvalid);
    CHECK(row_result_out.pbits.prows[0].words[0] == 0x104);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x100);

    // The demand uses row 0 now. The deferred refill owns the bank on
    // the next edge, even though the new demand also addresses row 8.
    fill(8, 0x408);
    eval(); CHECK(fill_out.pready && demand_out.pready);
    tick_model(); fill_in.pvalid = 0; lookup(demand_in, 8);
    eval(); CHECK(!demand_out.pready);
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x100);
    tick_model(); eval(); CHECK(!spec_result_out.pvalid && demand_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x408);

    // A certified replay and a real tag lookup may use the same set on the
    // same edge. They still conflict if both request the same row bank.
    lookup(issue_in, 4); issue_in.pbits.pskip_utags = 1;
    lookup(demand_in, 4);
    eval(); CHECK(issue_out.pready && !demand_out.pready);
    lookup(demand_in, 5, false);
    eval(); CHECK(issue_out.pready && demand_out.pready);
    tick_model(); eval();
    CHECK(service_result_out.pvalid && service_result_out.pbits.prows[0].words[0] == 0x104);
    CHECK(spec_result_out.pvalid && !spec_result_out.pbits.pwith_udata);
    issue_in.pbits.pskip_utags = 0;
    // Publication needs both metadata writes. A probe excludes the entire
    // action; on release the tag and permission appear together.
    demand_in.pvalid = issue_in.pvalid = 0;
    probe_in.pvalid = publish_in.pvalid = 1;
    probe_in.pbits = publish_in.pbits.pset = 1;
    publish_in.pbits.ptag = 0x123; publish_in.pbits.pstate = 2;
    eval(); CHECK(probe_out.pready && !publish_available && !publish_out.pready); tick_model();
    probe_in.pvalid = 0;
    drain_in.pvalid = 1; drain_in.pbits.prow_unumber = 4;
    drain_in.pbits.pmark_udirty = 1; drain_in.pbits.pmask = 1;
    drain_in.pbits.pdata.words[0] = 0x57;
    eval(); CHECK(publish_out.pready && !drain_out.pready); tick_model();
    publish_in.pvalid = 0; lookup(demand_in, 5, false);
    eval(); CHECK(drain_out.pready && demand_out.pready); tick_model(); eval();
    CHECK(spec_result_out.pbits.ptags[0] == 0x123 && spec_result_out.pbits.pstates[0] == 4);
    drain_in.pvalid = 0; lookup(demand_in, 4);
    tick_model(); eval(); CHECK(spec_result_out.pbits.prows[0].words[0] == 0x157);
    // Read two different tag banks at once. Check the tags, not just ready,
    // to catch a return accidentally routed to the other reader.
    demand_in.pvalid = 0;
    publish_in.pvalid = 1; publish_in.pbits.pset = 0; publish_in.pbits.ptag = 0x456;
    tick_model();
    publish_in.pvalid = 0;
    lookup(demand_in, 0);
    prefetch_in.pvalid = 1; prefetch_in.pbits.pset = 1;
    eval(); CHECK(demand_out.pready && prefetch_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0x456);
    CHECK(spec_result_out.pbits.prows[0].words[0] == 0x100);
    CHECK(prefetch_result_out.pvalid && prefetch_result_out.pbits.ptags[0] == 0x123);

    // Service steals demand's row bank, leaving demand's tag bank free.
    // A queued bypass must not take the denied demand's place.
    lookup(issue_in, 4); lookup(bypass_in, 1);
    prefetch_in.pbits.pset = 0;
    eval(); CHECK(issue_out.pready && !demand_out.pready && !bypass_out.pready && prefetch_out.pready);
    tick_model(); eval();
    CHECK(service_result_out.pvalid && service_result_out.pbits.ptags[0] == 0x123);
    CHECK(!spec_result_out.pvalid && prefetch_result_out.pvalid && prefetch_result_out.pbits.ptags[0] == 0x456);

    // Set 4 aliases set 0's tag bank. A tagless service can free it
    // only if it still blocks the selected bypass on the row bank.
    demand_in.pvalid = 0;
    lookup(issue_in, 16);
    eval(); CHECK(issue_out.pready && !bypass_out.pready && !prefetch_out.pready);
    lookup(issue_in, 17);
    eval(); CHECK(issue_out.pready && !bypass_out.pready && !prefetch_out.pready);
    issue_in.pbits.pskip_utags = 1;
    eval(); CHECK(issue_out.pready && !bypass_out.pready && prefetch_out.pready);
    lookup(issue_in, 16);
    eval(); CHECK(issue_out.pready && bypass_out.pready && !prefetch_out.pready);
    issue_in.pvalid = issue_in.pbits.pskip_utags = bypass_in.pvalid = 0;

    // A same-bank collision grants demand alone. Retrying the candidate on
    // a permission-only update can still use the independent tag SRAM.
    lookup(demand_in, 0);
    eval(); CHECK(demand_out.pready && !prefetch_out.pready);
    tick_model(); eval(); CHECK(spec_result_out.pvalid && !prefetch_result_out.pvalid);
    update_in.pvalid = 1; update_in.pbits.pset = 0; update_in.pbits.pstate = 2;
    prefetch_in.pbits.pwith_ustate = 1;
    eval(); CHECK(update_out.pready && !prefetch_out.pready);
    prefetch_in.pbits.pwith_ustate = 0;
    eval(); CHECK(update_out.pready && !demand_out.pready && prefetch_out.pready);
    tick_model(); eval();
    CHECK(!spec_result_out.pvalid && prefetch_result_out.pvalid && prefetch_result_out.pbits.ptags[0] == 0x456);
    CHECK(prefetch_result_out.pbits.pclean == 0);
    update_in.pvalid = demand_in.pvalid = 0; prefetch_in.pbits.pwith_ustate = 1;
    tick_model(); eval();
    CHECK(prefetch_result_out.pvalid && (prefetch_result_out.pbits.pclean & 1));
    // A store mark on the read edge must defeat the SRAM's old clean bit.
    drain_in.pvalid = 1; drain_in.pbits.prow_unumber = 0;
    eval(); CHECK(drain_out.pready && prefetch_out.pready);
    tick_model(); eval(); CHECK(prefetch_result_out.pvalid && !(prefetch_result_out.pbits.pclean & 1));
    prefetch_in.pvalid = drain_in.pvalid = 0;
    lookup(demand_in, 0);
    demand_in.pbits.pspeculative = 1;
    tick_model(); eval(); CHECK(spec_result_out.pbits.pstates[0] == 4); // UniqueDirty
    // A cleaner clears just the dirty bit. Its grant forwards the new
    // state to the simultaneous reader and persists in the dirty SRAM.
    update_in.pvalid = update_in.pbits.pclean_uonly = 1;
    eval(); CHECK(update_out.pready && demand_out.pready);
    tick_model(); update_in.pvalid = update_in.pbits.pclean_uonly = 0;
    eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.pstates[0] == 2);
    CHECK(spec_result_out.pbits.ptags[0] == 0x456);
    tick_model(); eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.pstates[0] == 2);
    publish_in.pvalid = 1; publish_in.pbits.pprefetch = 1;
    // Authorized lookup waits for publication, then reads the installed tag.
    publish_in.pbits.ptag = 0x678;
    demand_in.pbits.pspeculative = 0;
    eval(); CHECK(!demand_out.pready && publish_out.pready); tick_model();
    publish_in.pvalid = 0; eval(); CHECK(demand_out.pready && !spec_result_out.pvalid);
    tick_model(); eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0x678);
    // Only the speculative scalar offer can read the old tag on a collision.
    publish_in.pvalid = 1; publish_in.pbits.ptag = 0x789;
    demand_in.pbits.pspeculative = 1;
    eval(); CHECK(demand_out.pready && publish_available && !publish_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0x678);
    // Demand never drops valid. The held fill gets the next eligible edge.
    CHECK(!demand_out.pready && publish_available && publish_out.pready); tick_model();
    publish_in.pvalid = 0;
    eval(); CHECK(demand_out.pready && !spec_result_out.pvalid); tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0x789);
    // No deferral for a disjoint bank or a demand fill.
    publish_in.pvalid = 1; publish_in.pbits.pset = 1;
    eval(); CHECK(publish_out.pready && demand_out.pready); tick_model();
    publish_in.pbits.pset = 0; publish_in.pbits.pprefetch = 0;
    eval(); CHECK(publish_available && publish_out.pready && !demand_out.pready); tick_model();
    // The speculative reader can take the other way on the refill edge.
    // It still borrows only one publication turn and leaves no drain debt.
    publish_in.pbits.pprefetch = 1; fill(0, 0x321);
    eval(); CHECK(fill_out.pready && !publish_out.pready && demand_out.pready);
    tick_model(); fill_in.pvalid = 0;
    eval(); CHECK(!writes_pending && publish_out.pready && !demand_out.pready);
    tick_model();
    // A deferred tag write does not offer its dirty-state port to a store.
    drain_in.pvalid = 1; drain_in.pbits.prow_unumber = 1;
    eval(); CHECK(demand_out.pready && !publish_out.pready && !drain_out.pready);
    tick_model(); probe_in.pvalid = 1; probe_in.pbits = 0;
    eval(); CHECK(probe_out.pready && !publish_available && !publish_out.pready && !demand_out.pready);
    tick_model(); probe_in.pvalid = 0;
    eval(); CHECK(publish_out.pready && !demand_out.pready && !drain_out.pready);
    tick_model(); drain_in.pvalid = 0;
    // Set 4 shares set 0's tag bank but is not the same line or set.
    publish_in.pbits.pset = 4; publish_in.pbits.ptag = 0xabc;
    eval(); CHECK(demand_out.pready && !publish_out.pready);
    tick_model(); eval(); CHECK(publish_out.pready && !demand_out.pready);
    tick_model(); publish_in.pvalid = 0; lookup(demand_in, 16);
    tick_model(); eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0xabc);
    // A queued bypass alone doesn't borrow the install turn.
    demand_in.pvalid = 0; lookup(bypass_in, 0); publish_in.pvalid = 1;
    eval(); CHECK(publish_out.pready && !bypass_out.pready);
    tick_model(); publish_in.pvalid = bypass_in.pvalid = 0;

    // Read bank 0 while installing a different set in way 1. The next
    // refill beat uses bank 1 alongside the physical bank 0 write.
    demand_in.pbits.pspeculative = 0;
    lookup(demand_in, 0);
    fill_in.pbits.pway = 1;
    fill(4, 0x504);
    eval(); CHECK(demand_out.pready && fill_out.pready); tick_model();
    demand_in.pvalid = 0; lookup(issue_in, 4); fill(5, 0x505);
    eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x321);
    CHECK(!issue_out.pready && fill_out.pready); tick_model();
    fill_in.pvalid = 0;
    eval(); CHECK(!service_result_out.pvalid && issue_out.pready); tick_model(); eval();
    CHECK(service_result_out.pvalid && service_result_out.pbits.prows[1].words[0] == 0x504);
    CHECK(service_result_out.pbits.prows[0].words[0] == 0x157);
    lookup(issue_in, 5);
    tick_model(); eval();
    CHECK(service_result_out.pvalid && service_result_out.pbits.prows[1].words[0] == 0x505);

    // Each drain can take a replacement write. Neither a snoop nor
    // a victim may read before both byte masks have reached SRAM.
    lookup(issue_in, 4);
    drain_in.pvalid = 1; drain_in.pbits.prow_unumber = 0;
    drain_in.pbits.pmask = 1; drain_in.pbits.pdata.words[0] = 0x78;
    eval(); CHECK(issue_out.pready && drain_out.pready); tick_model();
    issue_in.pvalid = 0;
    gather_in.pvalid = victim_in.pvalid = 1;
    gather_in.pbits = 0; victim_in.pbits.prow = 4;
    drain_in.pbits.pmask = 2; drain_in.pbits.pdata.words[0] = 0x5600;
    eval(); CHECK(!gather_out.pready && !victim_out.pready && drain_out.pready);
    tick_model(); drain_in.pvalid = 0;
    eval(); CHECK(!gather_out.pready && !victim_out.pready); tick_model();
    eval(); CHECK(gather_out.pready && !victim_out.pready); tick_model(); eval();
    CHECK(snoop_data_out.pvalid && snoop_data_out.pbits[0].words[0] == 0x5678);
    gather_in.pvalid = 0;
    eval(); CHECK(victim_out.pready); tick_model(); eval();
    CHECK(victim_data_out.pvalid && victim_data_out.pbits[1].words[0] == 0x504);

    // A victim read wins an exact-row collision. Once it leaves, a
    // same-row demand waits for the write instead of seeing old bytes.
    fill(4, 0x604);
    eval(); CHECK(victim_out.pready && !fill_out.pready); tick_model();
    victim_in.pvalid = 0; lookup(demand_in, 4);
    eval(); CHECK(fill_out.pready && !demand_out.pready);
    CHECK(victim_data_out.pvalid && victim_data_out.pbits[1].words[0] == 0x504);
    tick_model(); fill_in.pvalid = 0;
    eval(); CHECK(demand_out.pready && !spec_result_out.pvalid); tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[1].words[0] == 0x604);
    // Split the exact row between the filling way and the reader, in
    // both directions. A second read sees the new data without a bubble.
    demand_in.pbits.pspeculative = 1;
    for (unsigned way : {1u, 0u}) {
      fill_in.pbits.pway = way;
      fill(4, 0x700 + way);
      eval(); CHECK(fill_out.pready && demand_out.pready);
      tick_model(); fill_in.pvalid = 0;
      eval(); CHECK(spec_result_out.pvalid && !writes_pending && demand_out.pready);
      CHECK(spec_result_out.pbits.prows[1-way].words[0] == (way ? 0x157 : 0x701));
      tick_model(); eval();
      CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[way].words[0] == 0x700 + way);
    }

    // Buffer a masked store behind a different-row read. Three consecutive
    // loads of that row must see just the stored byte in just the saved way.
    lookup(demand_in, 0);
    drain_in.pvalid = 1;
    drain_in.pbits = {};
    drain_in.pbits.prow_unumber = 4;
    drain_in.pbits.pway = 1;
    drain_in.pbits.pmask = 1;
    drain_in.pbits.pdata.words[0] = 0xab;
    eval(); CHECK(drain_out.pready && demand_out.pready); tick_model();
    drain_in.pvalid = 0; lookup(demand_in, 4);
    for (unsigned turn = 0; turn < 3; ++turn) {
      eval(); CHECK(writes_pending && demand_out.pready);
      tick_model(); eval();
      CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[1].words[0] == 0x7ab);
      CHECK(spec_result_out.pbits.prows[0].words[0] == 0x700);
    }
    // Still requesting: force a drain on the fourth turn, then read SRAM.
    CHECK(writes_pending && !demand_out.pready);
    // A load that cannot get the data bank must not delay an install.
    publish_in.pvalid = 1; publish_in.pbits.pset = 5;
    eval(); CHECK(publish_out.pready && !demand_out.pready);
    tick_model(); publish_in.pvalid = 0; eval();
    CHECK(!writes_pending && !spec_result_out.pvalid && demand_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[1].words[0] == 0x7ab);

    // A different local row must not see the mask. Borrow again at the
    // matching row, then replace the pending write on the return edge.
    drain_in.pvalid = 1; drain_in.pbits.prow_unumber = 0;
    drain_in.pbits.pway = 0; drain_in.pbits.pdata.words[0] = 0xffcd;
    eval(); CHECK(drain_out.pready && demand_out.pready); tick_model();
    drain_in.pvalid = 0;
    eval(); CHECK(writes_pending && demand_out.pready); tick_model();
    lookup(demand_in, 0);
    eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x700);
    CHECK(writes_pending && demand_out.pready); tick_model();
    fill(8, 0x808);
    eval(); CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x56cd);
    CHECK(writes_pending && fill_out.pready && !demand_out.pready); tick_model();
    fill_in.pvalid = 0; gather_in.pvalid = 1; gather_in.pbits = 8;
    eval(); CHECK(writes_pending && !gather_out.pready && !demand_out.pready); tick_model();
    eval(); CHECK(!writes_pending && gather_out.pready && !demand_out.pready); tick_model();
    gather_in.pvalid = 0; lookup(demand_in, 0);
    eval(); CHECK(snoop_data_out.pvalid && snoop_data_out.pbits[0].words[0] == 0x808);
    CHECK(demand_out.pready); tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x56cd);

    // A pending refill can lend its bank. A background tag install in the
    // same tag bank must yield once, then publish despite continued demand.
    fill(8, 0x818);
    eval(); CHECK(fill_out.pready && demand_out.pready); tick_model();
    fill_in.pvalid = 0;
    publish_in.pvalid = 1; publish_in.pbits.pset = 4;
    publish_in.pbits.pprefetch = 1; publish_in.pbits.ptag = 0xdef;
    eval(); CHECK(writes_pending && demand_out.pready && !publish_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.prows[0].words[0] == 0x56cd);
    CHECK(writes_pending && !demand_out.pready && publish_out.pready);
    tick_model(); publish_in.pvalid = 0; lookup(demand_in, 16);
    eval(); CHECK(!writes_pending && !spec_result_out.pvalid && demand_out.pready);
    tick_model(); eval();
    CHECK(spec_result_out.pvalid && spec_result_out.pbits.ptags[0] == 0xdef);

    // Sets 0 and 4 share a bank but have different local addresses. A
    // denied prefetch must not steer demand or claim its return.
    prefetch_in.pvalid = 1; prefetch_in.pbits.pset = 0;
    prefetch_in.pbits.pwith_ustate = 1;
    eval(); CHECK(demand_out.pready && !prefetch_out.pready);
    tick_model(); eval();
    CHECK(!prefetch_result_out.pvalid && spec_result_out.pvalid);
    CHECK(spec_result_out.pbits.ptags[0] == 0xdef && spec_result_out.pbits.pstates[0] == 2);

    // Write set 4's state while the independent tag bank reads set 0.
    // Check both halves on return, then read back the replacement state.
    demand_in.pvalid = 0;
    update_in.pvalid = 1; update_in.pbits.pset = 4; update_in.pbits.pstate = 3;
    eval(); CHECK(update_out.pready && !prefetch_out.pready);
    prefetch_in.pbits.pwith_ustate = 0;
    eval(); CHECK(update_out.pready && prefetch_out.pready);
    tick_model(); update_in.pvalid = prefetch_in.pvalid = 0;
    lookup(demand_in, 16, false);
    eval(); CHECK(demand_out.pready && prefetch_result_out.pvalid);
    CHECK(prefetch_result_out.pbits.ptags[0] == 0x789);
    CHECK(!prefetch_result_out.pbits.pclean && !prefetch_result_out.pbits.punique_udirty);
    tick_model(); eval();
    CHECK(!prefetch_result_out.pvalid && spec_result_out.pvalid);
    CHECK(spec_result_out.pbits.ptags[0] == 0xdef && spec_result_out.pbits.pstates[0] == 3);
  });
}
