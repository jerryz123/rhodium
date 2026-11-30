// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    // Two successive dirty lines; no reset or idle bubble between them.
    for (unsigned line : {0x12340u, 0xabc00u}) {
      eval(); CHECK(!busy && !read_out.pvalid && !packet_out.pvalid);
      start = 1; tick_model(); start = 0;
      unsigned reads = 0, packets = 0, stalls = 0, denials = 0;
      bool returning = false;
      for (unsigned cycle = 0; cycle < 96 && packets < 4; ++cycle) {
        // Return data only for a grant on the previous edge; poison idle cycles.
        returned_in.pvalid = returning;
        returned_in.pbits = returning ? line + reads - 1 : 0xdeadbeef;
        const bool packet_due = reads == 4 * (packets + 1);
        packet_in.pready = stalls == packets + 1;
        // Grant row four on the first packet's transfer edge; deny others
        // both within a packet and immediately after a packet boundary.
        read_in.pready = reads == 4 || denials == reads % 3 + 1;
        eval(); CHECK(busy && bool(packet_out.pvalid) == packet_due);
        const bool offer = reads < 16 && (!packet_due || packet_in.pready);
        CHECK(bool(read_out.pvalid) == offer);
        if (offer) CHECK(read_out.pbits == reads); // Including the first offer after restart.
        if (packet_due) {
          CHECK(packet_out.pbits.pindex == packets);
          for (unsigned i = 0; i < 4; ++i)
            CHECK(packet_out.pbits.pdata.words[i] == line + 4 * packets + i);
        }
        returning = offer && read_in.pready;
        if (returning) { ++reads; denials = 0; }
        else if (offer) ++denials;
        if (packet_due && packet_in.pready) { ++packets; stalls = 0; }
        else if (packet_due) ++stalls;
        tick_model();
      }
      CHECK(reads == 16 && packets == 4);
    }
    eval(); CHECK(!busy && !read_out.pvalid && !packet_out.pvalid);
  });
}
