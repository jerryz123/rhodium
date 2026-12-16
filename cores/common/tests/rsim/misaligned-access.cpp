// Checks ownership of the split data word across transfers and fault replies.
// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

using Word = decltype(start_in.pbits.pdata);
constexpr unsigned bytes = sizeof(Word);
constexpr Word payload = Word(0x7867564534231201ULL);
constexpr Word first = Word(0xfedcba9876543210ULL);
constexpr Word last = Word(0x8877665544332211ULL);
constexpr Word assembled = (first >> ((bytes - 3) * 8)) | (last << 24);

static void start_access(bool store) {
  CHECK(start_out.pready && !busy);
  start_in.pvalid = 1;
  auto &op = start_in.pbits;
  op.paddress = 0x1ffd;
  op.paccess = store ? 2 : 1;
  op.pwidth = bytes == 8 ? 3 : 2;
  op.pdata = payload;
  op.pcontext = 0xc5;
  tick_model();
  start_in = {};
}

static void check_fragment(bool store, bool second) {
  for (int i = 0; i < 2; ++i) {
    CHECK(busy && !completion_out.pvalid && request_out.pvalid);
    CHECK(fault_address == (second ? 0x2000 : 0x1ffd));
    const auto &op = request_out.pbits;
    CHECK(op.pcontext == 0xc5 && op.paccess == (store ? 2 : 1));
    CHECK(op.paddress == (second ? 0x2000 : 0x2000 - bytes));
    CHECK(op.pbyte_umask == (second ? (1u << (bytes - 3)) - 1 : 7u << (bytes - 3)));
    if (store)
      CHECK(op.pdata == (second ? payload >> 24 : payload << ((bytes - 3) * 8)));
    tick_model();
  }
}

static void transfer(Word value, bool error = false) {
  request_in.pready = 1;
  tick_model();
  request_in = {};
  CHECK(!request_out.pvalid && !completion_out.pvalid);
  tick_model();
  physical_response_in.pvalid = 1;
  physical_response_in.pbits.pdata = value;
  physical_response_in.pbits.paccess_ufault = error;
  eval();
  CHECK(physical_response_out.pready);
  tick_model();
  physical_response_in = {};
}

enum class Outcome { Success, AccessFault, PageFault, GuestFault };

static void finish(bool second, Outcome outcome, std::uint64_t gpa = 0,
                   bool implicit = false) {
  eval();
  CHECK(completion_out.pvalid && busy && !start_out.pready && !request_out.pvalid);
  const auto &out = completion_out.pbits;
  CHECK(out.presponse.pcontext == 0xc5);
  CHECK(out.presponse.paccess_ufault == (outcome == Outcome::AccessFault));
  CHECK(out.pfault_uaddress == (second ? 0x2000 : 0x1ffd));
  const bool guest = outcome == Outcome::GuestFault;
  CHECK(out.ppage_ufault == (guest || outcome == Outcome::PageFault));
  CHECK(out.pguest.ppage_ufault == guest);
  CHECK(out.pguest.pdetails.pguest_uphysical_uaddress == gpa);
  CHECK(out.pguest.pdetails.pguest_uvirtual_uaddress == guest);
  CHECK(out.pguest.pdetails.paccess == implicit);
  tick_model();
  CHECK(!busy && start_out.pready && !completion_out.pvalid);
}

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    eval();
    for (bool store : {false, true}) {
      for (bool second : {false, true}) {
        for (bool implicit : {false, true}) {
          start_access(store);
          if (second)
            transfer(first);
          check_fragment(store, second);
          const auto gpa = implicit ? 0x8000123456789ab8ULL : 0x0080fedcba987ffdULL;
          request_fault = 1;
          request_guest.ppage_ufault = 1;
          request_guest.pdetails.pguest_uphysical_uaddress = gpa;
          request_guest.pdetails.pguest_uvirtual_uaddress = 1;
          request_guest.pdetails.paccess = implicit;
          tick_model();
          request_guest = {};
          request_fault = 0;
          CHECK(completion_out.pbits.presponse.pdata == 0);
          finish(second, Outcome::GuestFault, gpa, implicit);
        }

        // An error after acceptance must not report either the data or a stale GPA.
        start_access(store);
        if (second)
          transfer(first);
        transfer(last, true);
        finish(second, Outcome::AccessFault);

        start_access(store);
        if (second)
          transfer(first);
        request_access_fault = store;
        request_fault = !store;
        tick_model();
        request_access_fault = request_fault = 0;
        CHECK(completion_out.pbits.presponse.pdata == 0);
        finish(second, store ? Outcome::AccessFault : Outcome::PageFault);
      }
      start_access(store);
      check_fragment(store, false);
      transfer(first);
      check_fragment(store, true);
      transfer(last);
      CHECK(completion_out.pbits.presponse.pdata == (store ? 0 : assembled));
      finish(true, Outcome::Success);
    }
  });
}
