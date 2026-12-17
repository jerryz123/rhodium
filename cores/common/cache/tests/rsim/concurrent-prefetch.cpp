// SPDX-License-Identifier: Apache-2.0
#include "wide-l1d-contract.hpp"

int main() {
  return run_test([] {
    reset = 1; tick_model(); reset = 0;
    node_id = 3; chi_in.prequester_uresponses.pready = 1;
    constexpr unsigned a=0x1000, b=0x1040, c=0x1080, demand=0x10c0, sibling=0x2100;
    Line original{}, fresh{};
    original[1].words[0]=0x1234; fresh[1].words[0]=0x9876;
    // A's lane is now offering sibling. B and C must both bypass that conflict.
    const auto ta=accept_request(a,2), tb=accept_request(b,2), tc=accept_request(c,2);
    CHECK(ta!=tb && ta!=tc && tb!=tc);
    for (unsigned i=0; i<40; ++i) {
      eval(); CHECK(!chi_out.prequests.pvalid); tick_model();
    }
    // The fourth speculative line couldn't take the demand reserve. Fill
    // that very line on demand so its pending prediction becomes redundant.
    quiesce_prefetch=1;
    request(demand+16,load);
    refill(demand,2,fresh); response(fresh[1]);
    refill_packet(ta,0,1,original[0]);
    auto &snp=chi_in.psnoops;
    snp.pbits={}; snp.pbits.paddress=a>>3; snp.pbits.popcode=9;
    snp.pbits.psrc_uid=1; snp.pbits.ptxn_uid=0x71; snp.pvalid=1;
    until([] {return chi_out.psnoops.pready;}); tick_model(); snp.pvalid=0;
    until([] {return chi_out.prequester_uresponses.pvalid;});
    CHECK(chi_out.prequester_uresponses.pbits.ptxn_uid==0x71); tick_model();
    // Complete in reverse order. Only the snooped owner must refetch.
    for (auto txn : {tc,tb}) for (unsigned i=0;i<4;++i) refill_packet(txn,i,1,original[i]);
    for (unsigned i=1;i<4;++i) refill_packet(ta,i,1,original[i]);
    until([] {return core_out.pdrained;});
    hit(c+16,load,original[1]); hit(b+16,load,original[1]);
    request(a+16,load); refill(a,2,fresh); response(fresh[1]);
    hit(a+16,load,fresh[1]);
    // The other lane's grants must not acknowledge the blocked offer.
    quiesce_prefetch=0;
    refill(sibling,2,original);
    until([] {return core_out.pdrained;});
    hit(sibling+16,load,original[1]);
  });
}
