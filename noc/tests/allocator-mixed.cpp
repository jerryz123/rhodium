// SPDX-License-Identifier: Apache-2.0
#include "RouterAllocator.hpp"
#include <array>
#include <random>

int main() {
  rsim_pRouterAllocator::Model model;
  auto& in = model.inputs;
  constexpr auto rows = std::tuple_size_v<decltype(in.prequests)>;
  constexpr auto cols = std::tuple_size_v<decltype(in.paccepts)>;
  std::array<unsigned, cols> priority{};
  std::mt19937 random(871);
  for (unsigned edge = 0; edge < 4096; ++edge) {
    in.preset = edge % 71 == 0;
    // Isolate the highest bit of each matrix, including the last wide word.
    // Alternate idle, request-only and fallback-only samples with random traffic.
    const unsigned sample = edge % 29;
    for (unsigned j = 0; j < cols; ++j) {
      in.ptarget_uavailable[j] = sample == 1 || (sample > 2 && (random() & 1));
      in.paccepts[j] = edge % 5 && (random() & 1);
    }
    auto choices = in.prequests;
    for (unsigned i = 0; i < rows; ++i) {
      bool adaptive = false;
      for (unsigned j = 0; j < cols; ++j) {
        const bool high = i == rows - 1 && j == cols - 1;
        in.prequests[i][j] = sample <= 2 ? sample == 1 && high : edge % 7 && (random() & 1);
        in.pfallback_urequests[i][j] = sample <= 2 ? sample == 2 && high : edge % 7 && (random() % 4 == 0);
        choices[i][j] = in.prequests[i][j] && !in.pfallback_urequests[i][j] && in.ptarget_uavailable[j];
        adaptive |= choices[i][j];
      }
      if (!adaptive) choices[i] = in.pfallback_urequests[i];
    }
    model.eval();
    for (bool before : {true, false}) {
      std::array<bool, rows> taken{};
      auto expected = decltype(in.prequests){};
      for (unsigned j = 0; j < cols; ++j) {
        for (unsigned k = 0; k < rows; ++k) {
          auto i = (priority[j] + k) % rows;
          if (taken[i] || !choices[i][j]) continue;
          taken[i] = true;
          expected[i][j] = 1;
          if (before && in.paccepts[j]) priority[j] = (i + 1) % rows;
          break;
        }
      }
      if (model.outputs().pgrants != expected) return 1;
      if (before) {
        if (in.preset) priority.fill(0);
        model.tick();
      }
    }
  }
}
