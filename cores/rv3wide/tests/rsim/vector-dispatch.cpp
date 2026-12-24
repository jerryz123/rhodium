// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

int main() {
  return run_test([] {
    reset=1; tick_model(); reset=0;
    address_in.pready=0; work_in.pready=0;
    window_pages[0]=0x23; window_pages[1]=0x71;
    auto offer=[&](unsigned owner,bool mem,bool store=false) {
      ingress_in.pvalid=1; ingress_in.pbits={}; direct=mem;
      auto& e=ingress_in.pbits;
      e.powner=owner;
      auto& d=e.pchecked.pdescriptor;
      d.ppc=0x1000+4*owner; d.pscalar=store ? 0xffc : 0x800;
      d.pstate.pvl=8; d.pcontrol.pmemory=mem; d.pcontrol.pstore=store;
      d.pcontrol.pdispatch_ukind=mem ? (store ? 3 : 2) : 1;
      eval();
    };
    auto probe=[&](std::uint64_t page,unsigned offset,bool store=false) {
      scalar_probe_in.pvalid=1; auto& s=scalar_probe_in.pbits;
      s={}; s.pstore=store; s.ppages[0]=page; s.pfirst=s.plast=offset;
      eval(); return bool(scalar_conflict);
    };
    offer(0,true,true); CHECK(ingress_out.pready && !address_out.pvalid); tick_model();
    ingress_in.pvalid=0; window_pages[1]=0x90; eval();
    // Before the store enters VSAQ, a scalar load aliases either translated page,
    // never a disjoint byte or a later live translation of the second page.
    CHECK(address_out.pvalid && address_out.pbits.pissue.powner==0);
    CHECK(probe(0x23,0xfff) && probe(0x71,3) && !probe(0x71,4) && !probe(0x90,0));
    // A full VMDQ cannot partially enqueue a younger load on the register side.
    offer(1,true); CHECK(!ingress_out.pready); tick_model();
    address_in.pready=1; eval(); CHECK(ingress_out.pready && address_out.pbits.pissue.powner==0);
    tick_model(); ingress_in.pvalid=0; eval();
    CHECK(address_out.pvalid && address_out.pbits.pissue.powner==1);
    CHECK(!probe(0x23,0x800) && probe(0x23,0x800,true) && !probe(0x71,0));
    // VXDQ is still stalled on the older store: memory has gone ahead independently.
    CHECK(work_out.pvalid && work_out.pbits.pentry.powner==0);
    offer(2,false); CHECK(ingress_out.pready); tick_model();
    offer(3,false); CHECK(ingress_out.pready); tick_model();
    offer(0,true); CHECK(!ingress_out.pready && !address_out.pvalid);
    tick_model(); work_in.pready=1; eval();
    // A full VXDQ retires the store while accepting the new load into both queues.
    CHECK(ingress_out.pready && !address_out.pvalid && work_out.pvalid);
    CHECK(work_out.pbits.pentry.powner==0 && work_out.pbits.pentry.pchecked.pdescriptor.pcontrol.pstore);
    tick_model(); ingress_in.pvalid=0;
    for (unsigned i=1;i<=4;++i) {
      eval(); CHECK(work_out.pvalid && work_out.pbits.pentry.powner==i%4);
      CHECK(work_out.pbits.pdirect==(i==1 || i==4));
      CHECK(!work_out.pbits.pentry.pchecked.pdescriptor.pcontrol.pstore);
      CHECK(address_out.pvalid==(i==1));
      if (address_out.pvalid) CHECK(address_out.pbits.pissue.powner==0);
      tick_model();
    }
    eval(); CHECK(!work_out.pvalid && !address_out.pvalid);
    // An older checked address wins VMDQ. The direct request must neither
    // bypass into work nor be lost when the checked command drains.
    checked_address_in.pvalid=1; checked_address_in.pbits.pissue.powner=2;
    offer(3,true);
    CHECK(checked_address_out.pready && !ingress_out.pready && !work_out.pvalid);
    tick_model(); checked_address_in.pvalid=0; eval();
    CHECK(address_out.pvalid && address_out.pbits.pissue.powner==2);
    CHECK(ingress_out.pready && work_out.pvalid && work_out.pbits.pentry.powner==3);
    tick_model(); ingress_in.pvalid=0; eval();
    CHECK(address_out.pvalid && address_out.pbits.pissue.powner==3 && !work_out.pvalid);
    tick_model();
    // Physical aliases use the inclusive certified envelope, not the base
    // or the upper VA bits. Keep both queues stalled and replace all inputs.
    for (unsigned mode : {1u,2u,3u}) { // strided, unordered and ordered ei8
      address_in.pready=work_in.pready=0;
      offer(mode,true,true);
      auto& d=ingress_in.pbits.pchecked.pdescriptor;
      const unsigned first=mode==1 ? 0x340 : 0x704;
      const unsigned last=mode==1 ? 0x37f : 0x807;
      const auto page=(1ull<<35)+mode;
      d.pprecertified=1;
      d.pcontrol.pmemory_uaddressing=mode;
      d.pscalar=0x12345000+(mode==1 ? 0x378 : first);
      d.pstride_uor_ufpr=mode==1 ? -8ull : 0;
      d.pcertificate.pppn=d.pcertificate.plast_uppn=page;
      d.pcertificate.prange.pfirst=0x12345000+first;
      d.pcertificate.prange.plast=0x12345000+last;
      d.pcertificate.prange.pstore=1;
      eval(); CHECK(ingress_out.pready); tick_model();
      ingress_in={}; direct=0; window_pages[0]=mode;
      for (unsigned stall=0;stall<3;++stall) {
        CHECK(probe(page,first) && probe(page,last));
        CHECK(!probe(page,first-1) && !probe(page,last+1) && !probe(mode,first));
        CHECK(work_out.pvalid && address_out.pvalid && work_out.pbits.pdirect);
        const auto& saved=work_out.pbits.pentry.pchecked.pdescriptor;
        CHECK(saved.pprecertified && saved.pcertificate.pppn==page);
        CHECK((saved.pcertificate.prange.pfirst&4095)==first && (saved.pcertificate.prange.plast&4095)==last);
        tick_model();
      }
      address_in.pready=work_in.pready=1;
      eval(); tick_model(); eval(); CHECK(!address_out.pvalid && !work_out.pvalid);
    }
  });
}
