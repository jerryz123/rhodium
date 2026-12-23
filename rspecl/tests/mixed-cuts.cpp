// SPDX-License-Identifier: Apache-2.0
#include "MixedCuts.hpp"
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string_view>

int main() {
  rsim_pMixedCuts::Model model;
  std::mt19937 rand(16);
  auto& in = model.inputs;
  for (unsigned edge = 0; edge < 2048; ++edge) {
    in.preset = edge % 61 == 60;
    in.psend = rand() & 1;
    in.ptake = rand() & 1;
    in.pflush = (rand() & 7) == 0;
    in.pdata = rand() & 3;
    // A rejected edge must leave every abstract state bank untouched.
    if (!in.preset && edge % 13 == 0) {
      in.pfault = 1;
      try {
        model.tick();
        return 1;
      } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()).find("retry") == std::string_view::npos) return 2;
      }
    }
    in.pfault = 0;
    model.eval();
    for (int phase = 0; phase < 3; ++phase) {
      const auto& o = model.outputs();
      std::printf("%u%u%u%u%u%u%u%u%u\n", unsigned(o.pone), unsigned(o.ptwo),
                  unsigned(o.ppiped), unsigned(o.pseries), unsigned(o.praw),
                  unsigned(o.proom), unsigned(o.pcount), unsigned(o.pvalid), unsigned(o.pprior));
      if (phase == 0) model.tick();
      else model.eval();
    }
  }
}
