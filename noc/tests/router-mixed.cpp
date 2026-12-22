// SPDX-License-Identifier: Apache-2.0
#include "RouterFamilyFixture.hpp"
#include <iostream>
#include <random>

int main() {
  rsim_pRouterFamilyFixture::Model model;
  auto& in = model.inputs;
  const auto& out = model.outputs();
  std::mt19937 rng(517);
  auto sample = [&] {
    // Compare every pin, including the payload on invalid and stalled offers.
    auto packet = [](const auto& port) {
      std::cout << +port.pvalid << ' ' << +port.pbits.proute_ukey << ' '
                << +port.pbits.ppayload << ' ';
    };
    packet(out.psource_uegress_u0_uout);
    packet(out.psource_uegress_u1_uout);
    packet(out.phub_uegress_u0_uout);
    packet(out.phub_uegress_u1_uout);
    std::cout << +out.psource_uingress_u0_uout.pready
              << +out.psource_uingress_u1_uout.pready
              << +out.psource_uingress_u2_uout.pready
              << +out.phub_uingress_u0_uout.pready
              << +out.phub_uingress_u1_uout.pready
              << +out.phub_uingress_u2_uout.pready << '\n';
  };
  for (unsigned edge = 0; edge < 4096; ++edge) {
    in.preset = edge % 113 == 0;
    in.psource_uegress_u0_uin.pready = rng() & 1;
    in.phub_uegress_u0_uin.pready = edge % 11 > 4;
    in.phub_uegress_u1_uin.pready = rng() & 1;
    auto offer = [&](auto& port, unsigned route) {
      if (in.preset || !port.pvalid) {
        port.pvalid = !in.preset && (rng() & 1);
        port.pbits.proute_ukey = route;
        port.pbits.ppayload = rng() & 255;
      }
    };
    offer(in.psource_uingress_u0_uin, 0);
    offer(in.phub_uingress_u0_uin, 2);
    offer(in.phub_uingress_u1_uin, 0);
    offer(in.phub_uingress_u2_uin, 1);
    model.eval();
    sample();
    const auto ready = out;
    model.tick();
    sample();
    if (ready.psource_uingress_u0_uout.pready) in.psource_uingress_u0_uin.pvalid = 0;
    if (ready.phub_uingress_u0_uout.pready) in.phub_uingress_u0_uin.pvalid = 0;
    if (ready.phub_uingress_u1_uout.pready) in.phub_uingress_u1_uin.pvalid = 0;
    if (ready.phub_uingress_u2_uout.pready) in.phub_uingress_u2_uin.pvalid = 0;
  }
}
