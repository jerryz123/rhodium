// SPDX-License-Identifier: Apache-2.0
#include <cstdio>

#if __has_include("RiscvCompressedFixture.hpp")
#include "RiscvCompressedFixture.hpp"
using rsim_pRiscvCompressedFixture::Model;
#else
#include "RiscvCompressedExpander.hpp"
using rsim_pRiscvCompressedExpander::Model;
#endif

// Record the entire physical output, including invalid instruction bits.
void record(const auto& value) {
  std::printf("%u%08x", unsigned(value.pvalid), unsigned(value.pinstruction));
}

int main() {
  Model model;
  for (unsigned i = 0; i < 65536; ++i) {
    model.inputs.pcompressed = i;
    model.eval();
    const auto& out = model.outputs();
#if __has_include("RiscvCompressedFixture.hpp")
    record(out.prv32f);
    record(out.prv32d);
    record(out.prv64d);
    record(out.prv64_uzca);
    record(out.prv64_uzcb);
#else
    record(out.pexpansion);
#endif
    std::puts("");
  }
}
