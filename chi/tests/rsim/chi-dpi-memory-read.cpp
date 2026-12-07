// Checks continuous line requests and DAT beats through the DPI read expander.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

extern "C" char rhodium_chi_memory_init(int, long long, long long) { return 0; }

extern "C" char rhodium_chi_memory_access(int, long long, char beat_bytes,
                                          unsigned char write, long long address,
                                          const std::uint32_t*, long long, std::uint32_t* data) {
  CHECK(!write && beat_bytes == 16 && address >= 0 && address < 128 && address % 16 == 0);
  std::fill_n(data, 16, 0);
  data[0] = static_cast<std::uint32_t>(address);
  return 0;
}

int main() {
  return run_test([] {
    identity.pnode_uid = 9;
    identity.pbase_uaddress = 0x80000000;
    reset = 1;
    tick_model();
    reset = 0;

    port_in.pdat.presponse.pready = 1;
    auto& req = port_in.preq;
    req.pvalid = 1;
    req.pbits.popcode = 4; // ReadNoSnp
    req.pbits.psrc_uid = 3;
    req.pbits.ptgt_uid = 9;
    req.pbits.ptxn_uid = 5;
    req.pbits.paddress = 0x80000000;
    req.pbits.psize_uor_unum_ureq = 6; // 64 bytes
    req.pbits.preturn_unid_uor_ustash_unid_uor_udata_utarget = 3;
    req.pbits.preturn_utxn_uid_uor_ustash_ulpid = 5;
    eval();
    CHECK(port_out.preq.pready);
    tick_model();
    req.pbits.ptxn_uid = req.pbits.preturn_utxn_uid_uor_ustash_ulpid = 6;
    req.pbits.paddress += 64;
    const auto& dat = port_out.pdat.presponse;
    unsigned beat = 0;
    for (unsigned cycle = 1; cycle <= 24 && beat < 8; ++cycle) {
      eval();
      if (cycle <= 4) CHECK(bool(port_out.preq.pready) == (cycle == 4));
      if (dat.pvalid) {
        CHECK(dat.pbits.popcode == 4 && dat.pbits.ptxn_uid == 5 + beat / 4);
        CHECK(dat.pbits.pdata_uid == beat % 4 && dat.pbits.pdata.words[0] == beat * 16);
        ++beat;
      } else {
        require(beat == 0, "bubble in unstalled DAT stream");
      }
      tick_model();
      if (cycle == 4) req.pvalid = 0;
    }
    CHECK(beat == 8 && !dat.pvalid);
  });
}
