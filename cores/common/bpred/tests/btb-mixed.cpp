// SPDX-License-Identifier: Apache-2.0
#include "Btb.hpp"
#include <cstdint>
#include <cstdio>
#include <random>

// Only the external-direction variant exposes prediction bits as inputs.
static void drive_direction(auto& in, std::mt19937_64& rng) {
  if constexpr (requires { in.pconditional_utaken; }) {
    for (auto& bit : in.pconditional_utaken) bit = rng() & 1;
  }
}

int main() {
  rsim_pBtb::Model model;
  auto& in = model.inputs;
  std::mt19937_64 rng(913);
  auto sample = [&] {
    const auto& p = model.outputs().pprediction;
    std::printf("%u %llx %llx %u %u\n", unsigned(p.pvalid),
                static_cast<unsigned long long>(p.ppc), static_cast<unsigned long long>(p.ptarget),
                unsigned(p.pcompressed), unsigned(p.pras_uaction));
  };
  // Fill each row, then exceed both capacities. Mix in duplicate PCs,
  // colliding writers, high address aliases and odd offsets. Compare the
  // payload even on misses and on both sides of a clearing edge.
  for (unsigned edge = 0; edge < 4096; ++edge) {
    const auto sourcePage = rng() % 12;
    auto pc = edge < 40 ? edge * 2 : sourcePage * 16384 + rng() % 8;
    if (edge % 17 == 1) pc |= UINT64_C(1) << 47;
    if (edge % 13 == 2) pc |= UINT64_MAX << 38;
    const auto low = rng() % (12 * 16384);
    const auto target = edge < 40 ? pc + 128 : low | ((rng() & 1) << 38);
    in.pcursor = pc & ~(rng() & 7);
    drive_direction(in, rng);
    in.preset = edge % 1021 == 0;
    in.pinvalidate_uall_uin.pvalid = edge % 503 == 0;
    in.pinvalidate_uin = {edge >= 40 && rng() % 9 == 0, pc};
    in.pupdate_uin = {edge < 40 || rng() % 3 == 0,
                      {pc, target, edge < 40 || rng() % 4 != 0, bool(rng() & 1),
                       edge < 40 || bool(rng() & 1), bool(rng() & 1), std::uint8_t(rng() % 4), 0, 0}};
    in.pdiscover_uin = {rng() % 3 == 0, {rng() % 4 != 0, pc, target ^ 64,
                                         bool(rng() & 1), std::uint8_t(rng() % 4)}};
    model.eval();
    sample();
    model.tick();
    sample();
  }
}
