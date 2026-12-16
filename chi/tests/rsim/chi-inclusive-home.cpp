// SPDX-License-Identifier: Apache-2.0
#include "inclusive-home-behavior.hpp"

void check_back_to_back_backing_reads(unsigned stall_cycles) {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  send_request(LINE0, READ_ONCE, 6, HTIF_ID, false, true, 1, 41);
  send_request(LINE1, READ_ONCE, 6, HTIF_ID, false, true, 2, 42);
  // A's synchronous lookup has returned; B's lookup is issuing this cycle.
  eval();
  const auto& req = port_out.psubordinate.preq;
  CHECK(req.pvalid && req.pbits.popcode == READ_NO_SNP && req.pbits.paddress == LINE0);
  const auto a = req.pbits.ptxn_uid;
  const auto held = req.pbits;
  for (unsigned i = 0; i < stall_cycles; ++i) {
    home_tick();
    CHECK(req.pvalid && same_request(req.pbits, held));
  }
  subordinate_requests_ready_in.pready = 1;
  home_tick();
  CHECK(req.pvalid && req.pbits.popcode == READ_NO_SNP && req.pbits.paddress == LINE1);
  const auto b = req.pbits.ptxn_uid;
  CHECK(b != a);
  home_tick();
  CHECK(!req.pvalid);
  subordinate_requests_ready_in = {};
  for (unsigned id = 0; id < 4; ++id) return_fill_packet(id, 0x20 + id, 0, b);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(42, id, 0x20 + id);
  for (unsigned id = 0; id < 4; ++id) return_fill_packet(id, 0x10 + id, 0, a);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(41, id, 0x10 + id);
}

void check_fill_during_other_lookup(bool error) {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  send_request(LINE0, READ_ONCE, 6, HTIF_ID, false, true, 1, 41);
  std::uint16_t first;
  accept_memory_request_slot(LINE0, first);
  send_request(LINE1, READ_ONCE, 6, HTIF_ID, false, true, 2, 42);

  // Four consecutive DAT handshakes for A while B looks up and issues
  // its backing read. Neither a partial line nor B's data may leak to A.
  subordinate_requests_ready_in.pready = 1;
  bool saw_second = false;
  for (unsigned id : {2u, 0u, 3u, 1u}) {
    eval();
    CHECK(!port_out.prequester.presponse_udata.pvalid);
    if (port_out.psubordinate.preq.pvalid) {
      CHECK(!saw_second && port_out.psubordinate.preq.pbits.paddress == LINE1);
      saw_second = true;
    }
    return_fill_packet(id, 0x10 + id, error && id == 2 ? 2 : 0, first);
  }
  subordinate_requests_ready_in.pready = 0;
  const auto second = latest_memory_txn;
  CHECK(saw_second && second != first);
  for (unsigned id = 0; id < 4; ++id) return_fill_packet(id, 0x20 + id, 0, second);
  unsigned next[2]{};
  for (unsigned beat = 0; beat < 8; ++beat) {
    eval();
    CHECK(port_out.prequester.presponse_udata.pvalid);
    const auto txn = port_out.prequester.presponse_udata.pbits.ptxn_uid;
    CHECK(txn == 41 || txn == 42);
    CHECK(port_out.prequester.presponse_udata.pbits.presp_uerr == (txn == 41 && error ? 2 : 0));
    const auto id = next[txn - 41]++;
    CHECK(id < 4);
    accept_routed_packet(txn, id, (txn == 41 ? 0x10 : 0x20) + id);
  }
}

void check_interleaved_full_home() {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  std::uint16_t slots[2];
  for (unsigned i = 0; i < 2; ++i) {
    const auto line = i ? LINE1 : LINE0;
    send_request(line, READ_ONCE, 6, HTIF_ID, false, true, i, 50 + i);
    accept_memory_request_slot(line, slots[i]);
  }
  CHECK(slots[0] != slots[1]);
  const unsigned ids[2][4] = {{3, 0, 2, 1}, {2, 1, 3, 0}};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned slot = 0; slot < 2; ++slot) {
      const auto id = ids[slot][i];
      CHECK(!response_data_ready_in.pready);
      return_fill_packet(id, 0x40 * (slot + 1) + id, 0, slots[slot]);
    }
  for (unsigned i = 0; i < 5; ++i) home_tick();
  // Both fills are complete. Stall the middle and last beats of the first
  // response; neither a stall nor an earlier handshake may switch owners.
  const auto& dat = port_out.prequester.presponse_udata;
  for (unsigned id = 0; id < 4; ++id) {
    eval();
    CHECK(dat.pvalid);
    if (id == 1 || id == 3) {
      const auto held = dat.pbits;
      for (unsigned cycle = 0; cycle < 3; ++cycle) {
        home_tick();
        CHECK(dat.pvalid && same_data(dat.pbits, held));
      }
    }
    accept_routed_packet(50, id, 0x40 + id);
  }
  accept_ready_line(51, 0x80);

  // A lower-half read releases on DataID 1, not the end of the cache line.
  send_request(LINE0, READ_NO_SNP, 5, HTIF_ID, false, false, 2, 52);
  send_request(LINE1, READ_NO_SNP, 6, HTIF_ID, false, false, 3, 53);
  accept_routed_packet(52, 0, 0x40);
  CHECK(dat.pvalid);
  accept_routed_packet(52, 1, 0x41);
  accept_ready_line(53, 0x80);
}

void check_fill_on_request_edge() {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  send_request(LINE0, READ_ONCE);
  while (!port_out.psubordinate.preq.pvalid) home_tick();
  const auto txn = port_out.psubordinate.preq.pbits.ptxn_uid;
  subordinate_requests_ready_in.pready = 1;
  return_fill_packet(3, 0x43, 0, txn);
  subordinate_requests_ready_in = {};
  for (unsigned id : {1u, 2u, 0u}) return_fill_packet(id, 0x40 + id, 0, txn);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(1620, id, 0x40 + id);
}

void check_install_during_request() {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  send_request(LINE0, READ_ONCE, 6, HTIF_ID, false, true, 1, 51);
  std::uint16_t first;
  accept_memory_request_slot(LINE0, first);
  for (unsigned id = 0; id < 3; ++id) return_fill_packet(id, 0x40 + id, 0, first);
  send_request(LINE1, READ_ONCE, 6, HTIF_ID, false, true, 2, 52);
  while (!port_out.psubordinate.preq.pvalid) home_tick();
  const auto second = port_out.psubordinate.preq.pbits.ptxn_uid;
  return_fill_packet(3, 0x43, 0, first);
  subordinate_requests_ready_in.pready = 1;
  eval();
  CHECK(port_out.psubordinate.preq.pvalid && port_out.psubordinate.preq.pbits.paddress == LINE1);
  home_tick();  // Accept B's request and install A on the same edge.
  subordinate_requests_ready_in = {};
  CHECK(port_out.prequester.presponse_udata.pvalid);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(51, id, 0x40 + id);
  for (unsigned id = 0; id < 4; ++id) return_fill_packet(id, 0x80 + id, 0, second);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(52, id, 0x80 + id);
}

void check_parallel_recency_updates() {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  // Leave one invalid way in set 0; in set 1 LINE1 is initially LRU.
  const auto fill = [](std::uint64_t address, unsigned base) {
    send_request(address, READ_NO_SNP);
    fill_and_return(address, base);
  };
  fill(LINE0, 0x10);
  fill(LINE1, 0x20);
  fill(SECOND_SET_PEER, 0x30);
  send_request(LINE2, READ_ONCE, 6, HTIF_ID, false, true, 1, 51);
  std::uint16_t slot;
  accept_memory_request_slot(LINE2, slot);
  for (unsigned id = 0; id < 3; ++id) return_fill_packet(id, 0x40 + id, 0, slot);
  send_request(LINE1, READ_ONCE, 6, HTIF_ID, false, true, 2, 52);
  return_fill_packet(3, 0x43, 0, slot); // Lookup issues; the install and hit touch PLRU next edge.
  home_tick();
  unsigned next[2]{};
  for (unsigned beat = 0; beat < 8; ++beat) {
    while (!port_out.prequester.presponse_udata.pvalid) home_tick();
    const auto txn = port_out.prequester.presponse_udata.pbits.ptxn_uid;
    CHECK(txn == 51 || txn == 52);
    const unsigned id = next[txn - 51]++;
    CHECK(id < 4);
    accept_routed_packet(txn, id, (txn == 51 ? 0x40 : 0x20) + id);
  }
  fill(LINE3, 0x50);
  fill(SECOND_SET_REPLACEMENT, 0x60);
  for (auto address : {LINE2, LINE1}) {
    send_request(address, READ_ONCE);
    for (unsigned id = 0; id < 4; ++id)
      accept_routed_packet(1620, id, (address == LINE2 ? 0x40 : 0x20) + id);
  }
}

void check_install_against_store_merge() {
  reset = 1; home_tick(); reset = 0;
  finish_directory_sweep();
  send_request(LINE0, WRITE_NO_SNP_FULL);
  while (!port_out.prequester.presponses.pvalid) home_tick();
  requester_responses_ready_in.pready = 1; home_tick(); requester_responses_ready_in = {};
  for (unsigned id = 0; id < 4; ++id) send_write_packet(id, 0x30 + id);
  std::uint16_t store, load;
  accept_memory_request_slot(LINE0, store);
  send_request(LINE1, READ_ONCE, 6, HTIF_ID, false, true, 2, 52);
  accept_memory_request_slot(LINE1, load);
  for (unsigned id = 0; id < 3; ++id) return_fill_packet(id, 0x80 + id, 0, load);
  for (unsigned id = 0; id < 4; ++id) return_fill_packet(id, id, 0, store);
  return_fill_packet(3, 0x83, 0, load);  // Store installs its backing line.
  home_tick();  // Store merge owns the port. Load must retain its install.
  CHECK(!port_out.prequester.presponse_udata.pvalid);
  CHECK(port_out.prequester.presponses.pvalid && port_out.prequester.presponses.pbits.popcode == COMP);
  requester_responses_ready_in.pready = 1; home_tick(); requester_responses_ready_in = {};
  CHECK(port_out.prequester.presponse_udata.pvalid);
  for (unsigned id = 0; id < 4; ++id) accept_routed_packet(52, id, 0x80 + id);
  for (unsigned i = 0; i < 2; ++i) {
    send_request(i ? LINE1 : LINE0, READ_ONCE);
    for (unsigned id = 0; id < 4; ++id) accept_routed_packet(1620, id, (i ? 0x80 : 0x30) + id);
  }
}

int main() {
  return run_test([] {
    run_case();
    check_back_to_back_backing_reads(0);
    check_back_to_back_backing_reads(1);  // Accept A's retained offer on B's lookup result.
    check_back_to_back_backing_reads(4);
    check_competing_writebacks(true);
    check_interleaved_full_home();
    check_fill_on_request_edge();
    check_install_during_request();
    check_install_against_store_merge();
    check_parallel_recency_updates();
    for (bool error : {false, true}) check_fill_during_other_lookup(error);
    const char *labels[] = {
        "chi_inclusive_hnf_copyback_byte_enable",
        "chi_inclusive_hnf_requester_write_data_id_unique",
        "chi_inclusive_hnf_copyback_state_consistent",
        "chi_inclusive_victim_writeback_dbid_error_zero",
        "chi_inclusive_victim_writeback_completion_matches_dbid"};
    for (INVALID_CASE = 1; INVALID_CASE <= 5; ++INVALID_CASE) {
      dut = Model{};
      expect_failure(labels[INVALID_CASE - 1], run_case);
    }
  });
}
