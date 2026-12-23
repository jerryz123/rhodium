// SPDX-License-Identifier: Apache-2.0
#include "BtbSelect.hpp"
#include <cstdint>
#include <cstdio>
#include <random>

int main() {
  rsim_pBtbSelect::Model model;
  auto& in = model.inputs;
  std::mt19937 rng(913);
  for (unsigned sample = 0; sample < 4096; ++sample) {
    // Exercise the entire 96-bit offset port, including lanes crossing word boundaries.
    for (auto& offset : in.poffsets) offset = rng() & 7;
    if (sample == 0) {
      in.pcandidates = 0;
    } else if (sample <= 32) {
      in.pcandidates = std::uint32_t{1} << (sample - 1);
    } else {
      in.pcandidates = rng();
      if (sample % 4 == 0) for (auto& offset : in.poffsets) offset |= 1;
      if (sample % 4 == 1) in.poffsets.fill(6);
    }
    model.eval();
    std::printf("%u\n", static_cast<unsigned>(model.outputs().pselected));
  }
}
