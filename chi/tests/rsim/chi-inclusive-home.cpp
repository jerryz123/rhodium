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

int main() {
  return run_test([] {
    run_case();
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
