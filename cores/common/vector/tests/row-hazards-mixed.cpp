// SPDX-License-Identifier: Apache-2.0
#include "VectorRowHazards.hpp"
#include <cstdio>
#include <random>

int main() {
  rsim_pVectorRowHazards::Model model;
  auto& in = model.inputs;
  std::mt19937 rng(7601);
  for (unsigned sample = 0; sample < 4096; ++sample) {
    // Exhaust owner ages across wraparound. Include idle, claim-only,
    // slot-only and overlapping sources with arbitrary holes in pair masks.
    in.pcurrent_uowner = sample & 3;
    in.pdrain_uowner = (sample >> 2) & 3;
    in.psplat_uowner = (sample >> 4) & 3;
    in.ppending = sample & 64 ? rng() & 15 : 0;
    in.pwrites = sample & 128 ? rng() & 255 : 0;
    in.pprogressive = rng() & 15;
    for (unsigned i = 0; i < 4; ++i) {
      auto& claim = in.pdestinations[i];
      claim.ppairs = rng() & 65535;
      claim.pskip_ufirst_ueven = rng() & 1;
      claim.pskip_ulast_uodd = rng() & 1;
      in.pfrontier[i] = (sample + 31 * i) & 127;
    }
    for (unsigned i = 0; i < 8; ++i) {
      in.pslot_uowner[i] = rng() & 3;
      in.pwrite_uaddress[i] = sample & 256 ? rng() & 63 : 63;
    }
    model.eval();
    const auto& hazards = model.outputs().phazards;
    std::printf("%016llx%016llx\n", static_cast<unsigned long long>(hazards.pforeign),
                static_cast<unsigned long long>(hazards.polder));
  }
}
