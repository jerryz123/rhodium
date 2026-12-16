// Checks independent lookup ports against simultaneous Bare and paged guest entries.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <utility>

int main() {
  return run_test([] {
    constexpr uint64_t va = 0xffffffc000210000, bare_gpa = 0x00abcdef87654000;
    constexpr uint64_t paged_gpa = (UINT64_C(1) << 40) | 0x4321000, pa = 0xeabc0000;
    constexpr unsigned access_fault = 3, guest_fault = 2;
    reset = 1; tick_model(); reset = 0;
    lookup.pvirtualized = lookup.pcontext.pvs_umode = lookup.pcontext.pprivilege = 1;
    lookup.paccess = 1;
    lookup.pvirtual_uaddress = va;
    auto bare = lookup;
    auto paged = lookup;
    paged.pcontext.pg_umode = 1;
    auto install = [&](auto key, uint64_t guest, uint64_t physical) {
      auto &f = fill_in.pbits;
      f = {}; f.prequest = key;
      f.presult.pguest_uphysical_uaddress = guest; f.presult.pphysical_uaddress = physical;
      auto &vs = f.presult.pvs_uleaf;
      vs.pvalid = vs.pread = vs.pwrite = vs.pdirty = vs.paccessed = 1;
      auto &g = f.presult.pg_uleaf;
      g = vs; g.puser = 1; g.pwrite = 0;
      fill_in.pvalid = 1; tick_model(); fill_in.pvalid = 0;
    };
    install(bare, bare_gpa, bare_gpa);
    install(paged, paged_gpa, pa);
    // Invalid fills with identical low bits must not replace either entry.
    install(paged, paged_gpa | (UINT64_C(1) << 41), 0x1000);
    install(bare, bare_gpa | (UINT64_C(1) << 56), bare_gpa | (UINT64_C(1) << 56));
    for (bool reverse : {false, true}) {
      lookup = reverse ? paged : bare; probe = reverse ? bare : paged;
      lookup.pvirtual_uaddress += 0x21; probe.pvirtual_uaddress += 0xfe8;
      for (bool store : {false, true}) {
        lookup.paccess = probe.paccess = store ? 2 : 1; eval();
        CHECK(hit && probe_raw_hit && probe_hit);
        auto check = [&](const auto &r, bool g_paged, uint64_t offset) {
          const auto gpa = (g_paged ? paged_gpa : bare_gpa) | offset;
          CHECK(r.pguest_uphysical_uaddress == gpa && r.pfault_udetails.pguest_uphysical_uaddress == gpa);
          CHECK(r.pfault_udetails.pguest_uvirtual_uaddress && !r.pfault_udetails.paccess);
          CHECK(r.pfault == (g_paged ? (store ? guest_fault : 0) : access_fault));
          CHECK(r.pphysical_uaddress == ((g_paged ? pa : (bare_gpa & UINT32_MAX)) | offset));
        };
        check(translation, reverse, 0x21); check(probe_translation, !reverse, 0xfe8);
      }
    }
    // Sv39x4 input eligibility is independent of the resident page payload.
    paged.pcontext.pvs_umode = 0; paged.pvirtual_uaddress = paged_gpa;
    install(paged, paged_gpa, pa);
    lookup = probe = paged; lookup.pvirtual_uaddress ^= UINT64_C(1) << 40;
    eval(); CHECK(!hit && probe_hit && probe_translation.pphysical_uaddress == pa);
    lookup = paged; lookup.pvirtual_uaddress ^= UINT64_C(1) << 41;
    eval(); CHECK(!hit && probe_hit && probe_translation.pguest_uphysical_uaddress == paged_gpa);
    std::swap(lookup, probe); eval(); CHECK(hit && !probe_raw_hit && translation.pguest_uphysical_uaddress == paged_gpa);
  });
}
