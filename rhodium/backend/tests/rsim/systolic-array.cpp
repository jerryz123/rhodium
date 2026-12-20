// Checks signed output-stationary tiles against a matrix product and an edge-by-edge schedule.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <bit>
#include <random>

constexpr unsigned rows = std::tuple_size_v<std::remove_reference_t<decltype(a)>>;
constexpr unsigned cols = std::tuple_size_v<std::remove_reference_t<decltype(b)>>;
// The reduction dimension is a generator parameter, not a port dimension.
constexpr unsigned depth = rows == cols ? rows : (rows == 3 && cols == 4 ? 5 : 0);
static_assert(depth > 0);
constexpr unsigned latency = depth + rows + cols - 2;
constexpr unsigned acc_width = 16 + std::bit_width(depth - 1);

using Left = std::array<std::array<int, depth>, rows>;
using Right = std::array<std::array<int, cols>, depth>;

void reset_tile() {
  reset = 1;
  valid = 0;
  tick_model();
  CHECK(!result_valid);
  reset = 0;
}

void step(const Left &lhs, const Right &rhs, unsigned k) {
  valid = k < depth;
  for (unsigned i = 0; i < rows; ++i)
    a[i] = valid ? std::uint8_t(lhs[i][k]) : 0x5a;
  for (unsigned j = 0; j < cols; ++j)
    b[j] = valid ? std::uint8_t(rhs[k][j]) : 0xa5;
  tick_model();
}

void check_tile(const Left &lhs, const Right &rhs) {
  for (unsigned k = 0; k < latency; ++k) {
    step(lhs, rhs, k);
    CHECK(result_valid == (k + 1 == latency));
  }
  for (unsigned i = 0; i < rows; ++i) {
    for (unsigned j = 0; j < cols; ++j) {
      int sum = 0;
      for (unsigned k = 0; k < depth; ++k)
        sum += lhs[i][k] * rhs[k][j];
      CHECK(result[i][j] == (std::uint64_t(sum) & low_mask(acc_width)));
    }
  }
}

int main() {
  return run_test([] {
    Left lhs{};
    Right rhs{};
    reset_tile();
    for (auto &row : lhs) row.fill(-128);
    for (auto &row : rhs) row.fill(-128);
    check_tile(lhs, rhs);
    for (auto &row : rhs) row.fill(127);
    check_tile(lhs, rhs);

    // Exhaust small schedules. For the large array, sample the first and
    // last feed and drain boundaries instead of repeating a full tile per edge.
    for (unsigned cut = 1; cut < latency; ++cut) {
      if (rows == 128 && cut != 1 && cut != depth - 1 && cut != depth &&
          cut != depth + 1 && cut != latency - 1)
        continue;
      for (unsigned k = 0; k < cut; ++k) step(lhs, rhs, k);
      reset_tile();
      check_tile(Left{}, Right{});
    }

    std::mt19937 random(42);
    std::uniform_int_distribution<int> sample(-128, 127);
    constexpr unsigned trials = rows == 128 ? 4 : 100;
    for (unsigned tile = 0; tile < trials; ++tile) {
      for (auto &row : lhs)
        for (auto &value : row) value = sample(random);
      for (auto &row : rhs)
        for (auto &value : row) value = sample(random);
      check_tile(lhs, rhs);
      const auto held = result;
      for (unsigned idle = 0; idle < tile % 4; ++idle) {
        step(lhs, rhs, depth);
        CHECK(!result_valid);
        CHECK(result == held);
      }
    }

    if (depth > 1) {
      step(lhs, rhs, 0);
      expect_failure("systolic_tile_schedule", [&] { step(lhs, rhs, depth); });
      reset_tile();
    }
    if (latency > depth) {
      for (unsigned k = 0; k < depth; ++k) step(lhs, rhs, k);
      expect_failure("systolic_tile_schedule", [&] { step(lhs, rhs, 0); });
    }
  });
}
