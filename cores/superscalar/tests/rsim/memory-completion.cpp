// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    // Admit a store, then a disjoint load. The returned destination, not
    // admission order or a completion-slot number, identifies its write.
    admit = 1; tick_model(); tick_model(); admit = 0;
    returning = 1; rd = 19; data = 0x87654321; write_ready = 0;
    for (unsigned i=0; i<4; ++i) {
      eval(); CHECK(pending && !response_ready && !ack && write_valid);
      CHECK(destination==19 && result==0x87654321); tick_model();
    }
    write_ready=1; eval(); CHECK(response_ready && !ordered); tick_model();
    store=1; write_ready=0; eval();
    CHECK(pending && response_ready && ack && !write_valid && !ordered); tick_model();
    returning=0; eval(); CHECK(drained);
    // An SC status is data, not an ordinary store ACK.
    store=0; admit=1; tick_model(); admit=0; atomic=1; returning=1; data=1;
    eval(); CHECK(write_valid && !response_ready && !ack && !ordered);
    write_ready=1; eval(); CHECK(ordered && destination==19 && result==1);
    tick_model(); returning=0; eval(); CHECK(drained);
  });
}
