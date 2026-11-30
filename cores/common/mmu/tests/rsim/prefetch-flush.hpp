// Checks a full two-stage hint pipeline across a flush with no ingress bubbles.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

template <typename Drive, typename Tick>
void check_prefetch_flush_burst(std::uint64_t base, bool gates_output, Drive drive, Tick tick) {
  auto expect = [&](unsigned line, unsigned operation) {
    CHECK(physical_prefetch_out.pvalid == (operation != 0));
    if (operation)
      CHECK(physical_prefetch_out.pbits.paddress == base + line * 64 &&
            physical_prefetch_out.pbits.poperation == operation);
  };
  auto offer = [&](unsigned line, std::uint8_t operation, bool flush = false) {
    prefetch_in = {static_cast<std::uint8_t>(operation != 0), {base + line * 64 + 7, operation}};
    drive(flush);
  };
  offer(0, 2); tick(); expect(0, 0);
  offer(1, 3); tick(); expect(0, 2);
  offer(2, 2, true); expect(0, gates_output ? 0 : 2);
  tick(); expect(0, 0);
  offer(3, 3); tick(); expect(0, 0);
  offer(4, 2); tick(); expect(3, 3);
  offer(0, 0); tick(); expect(4, 2);
  tick(); expect(0, 0);
}
