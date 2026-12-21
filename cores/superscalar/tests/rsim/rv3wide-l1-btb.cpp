// SPDX-License-Identifier: Apache-2.0
#include "driver.hpp"

bool response_valid = false, delivered = false;
std::uint64_t response_data = 0;
int cycle = 0, source = -1, target = -1, later = -1;

void falling_update() {}
void drive() {
  translation_in = {translation_out.prequest.pbits, {0, 0, 0, {}}, 0};
  memory_in.presponse = {std::uint8_t(response_valid), {response_data, 0, 0}};
}
void observe() {
  defer(response_valid, !reset && memory_out.prequest.pvalid &&
                            !memory_out.ps1_ukill && !memory_out.pflush);
  // jalr x0, 0(x2) has neither an immediate target nor a return-stack hint.
  defer(response_data, memory_out.prequest.pbits.paddress == 0x100
                           ? UINT64_C(0x0000001300010067)
                           : UINT64_C(0x0000001300000013));
  if (reset) return;
  ++cycle;
  CHECK(cycle < 100);
  if (virtual_lookup_out.pvalid && virtual_lookup_in.pready) {
    if (virtual_lookup_out.pbits == 0x100) source = cycle;
    if (virtual_lookup_out.pbits == 0x300) target = cycle;
    if (virtual_lookup_out.pbits == 0x380) later = cycle;
  }
  if (instructions_out.pvalid && instructions_in.pready) {
    const auto &first = instructions_out.pbits.pentries[0];
    if (first.ppc == 0x100) {
      CHECK(first.pprediction.pvalid && first.pprediction.ptarget == 0x300);
      delivered = true;
    }
  }
}

void exercise(int replacements, bool later_l0 = false) {
  reset = 1;
  virtual_lookup_in.pready = 0;
  instructions_in.pready = 1;
  falling();
  falling();
  reset = 0;
  cycle = 0;
  source = target = later = -1;
  delivered = false;
  start_in = {1, 0x100};
  falling();
  start_in = {};
  for (int i = 0; i <= replacements; ++i) {
    std::uint64_t pc = 0x100 + 8 * i;
    branch_update_in = {1, {pc, pc + 0x200, 1, 0, 1, 0, 0, 0, pc + 4}};
    falling();
  }
  if (later_l0) {
    // A later L0 target must not mask an earlier L1 branch in the same block.
    branch_update_in = {1, {0x104, 0x380, 1, 0, 1, 0, 0, 0, 0x108}};
    falling();
  }
  branch_update_in = {};
  virtual_lookup_in.pready = 1;
  until([] { return delivered && target >= 0; });
  CHECK(source >= 0);
  CHECK(target == source + (replacements ? 2 : 1));
  if (later_l0) CHECK(later == source + 1);
}

int main() {
  return run_test([] {
    exercise(0);
    exercise(32);
    exercise(32, true);
  });
}
