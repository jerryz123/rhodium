// SPDX-License-Identifier: Apache-2.0
#include "inclusive-home-behavior.hpp"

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
  unsigned next[2]{};
  for (unsigned beat = 0; beat < 8; ++beat) {
    eval();
    CHECK(port_out.prequester.presponse_udata.pvalid);
    const auto txn = port_out.prequester.presponse_udata.pbits.ptxn_uid;
    CHECK(txn == 50 || txn == 51);
    const unsigned slot = txn - 50, id = next[slot]++;
    CHECK(id < 4);
    accept_routed_packet(txn, id, 0x40 * (slot + 1) + id);
  }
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

int main() {
  return run_test([] {
    run_case();
    check_competing_writebacks(true);
    check_interleaved_full_home();
    check_fill_on_request_edge();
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
