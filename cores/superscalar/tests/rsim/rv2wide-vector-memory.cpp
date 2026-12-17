// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

void step(unsigned cycles = 1) {
  while (cycles--) {
    eval();
    tick_model();
    eval();
  }
}
void initialize() {
  reset = 1;
  issue_valid = response_valid = split_valid = request_fault = 0;
  certified = packed = is_store = truncate = ordered_busy = 0;
  split_page_fault = split_access_fault = split_guest_fault = 0;
  enabled = last = lookup_valid = commit_ready = completion_ready = 1;
  request_ready = split_ready = 1;
  lookup_outcome = 1;
  lookup_guest = {};
  lookup_data = UINT64_C(0x8877665544332211);
  width = 0;
  byte_mask = 2;
  address = 0x1001;
  physical_address = 0x8001;
  pc = 0x4000;
  tag = 0;
  store_data = 0xab;
  step(2);
  reset = 0;
  eval();
  CHECK(idle);
  CHECK(memory_start_ready);
}
void launch() {
  issue_valid = 1;
  eval();
  CHECK(issue_ready);
  step();
  issue_valid = 0;
  eval();
}
void precise_wb() {
  launch();
  CHECK(!feedback_valid);
  step(2);
  CHECK(feedback_valid);
}
void drain() {
  step(2);
  CHECK(idle);
}

// A rejected WB offer retries from issue. Only aligned stores use the cache's
// lane placement; split service must see every byte of the unshifted operand.
void check_store_formats() {
  initialize();
  const unsigned bytes = word_bytes;
  const auto xmask = low_mask(bytes * 8);
  for (unsigned size = 0; (1u << size) <= bytes; ++size) {
    const unsigned count = 1u << size;
    for (unsigned lane = 0; lane < bytes; ++lane) {
      const bool split = lane % count != 0;
      const auto addr = 0x2000 - bytes + lane;
      const auto value = UINT64_C(0xfedcba9876543210) & low_mask(count * 8);
      const auto positioned = (value << (lane * 8)) & xmask;
      const auto mask = (low_mask(count) << lane) & low_mask(bytes);
      for (bool accept : {false, true}) {
        is_store = 1;
        lookup_outcome = 0;
        request_ready = split_ready = accept;
        width = size;
        address = addr;
        store_data = value;
        byte_mask = mask;
        launch();
        CHECK(bool(lookup) == !split);
        if (!split) CHECK(lookup_store == positioned);
        address = 0x5001;
        store_data = ~value & xmask;
        width = byte_mask = 0;
        step(2);
        CHECK(!committed && bool(split_requested) == split && bool(requested) == !split);
        if (split) {
          CHECK(split_store == value && split_address == addr);
        } else {
          CHECK(request_is_store && request_address == addr);
          CHECK(request_store == positioned && request_mask == mask);
        }
        if (!accept) {
          CHECK(feedback_valid && feedback.pdisposition == 1 && !outcome_valid);
          drain();
        }
      }
      if (split) {
        CHECK(!feedback_valid);
        step(3);
        CHECK(!split_requested && !idle && !feedback_valid);
        split_valid = 1;
        eval();
      }
      CHECK(feedback_valid && feedback.pdisposition == 0 && feedback.pslow);
      completion_ready = 0;
      step();
      split_valid = 0;
      response_valid = !split;
      step(2);
      CHECK(completion_valid && !idle && !requested && !split_requested);
      completion_ready = 1;
      step();
      response_valid = 0;
      drain();
    }
  }
}

int main() {
  return run_test([] {
    check_store_formats();
    // Faultable stores are a fixed pipeline, not one outstanding transaction.
    // A rejected/faulting middle commit flushes younger attempts before side effects.
    for (int reject = 0; capacity >= 4 && reject < 3; ++reject) {
      initialize();
      is_store = 1;
      lookup_outcome = 2;
      int accepted = 0;
      for (int cycle = 0; cycle < 9; ++cycle) {
        issue_valid = cycle < 4;
        tag = cycle % unsigned(capacity);
        address = 0x1000 + cycle;
        last = cycle == 3;
        commit_ready = !(reject == 1 && cycle == 4);
        lookup_outcome = reject == 2 && cycle == 3 ? 4 : 2;
        eval();
        if (cycle < 3)
          CHECK(!feedback_valid);
        if (cycle == 3 || (!reject && cycle >= 4 && cycle <= 6)) {
          CHECK(feedback_valid && feedback.pdisposition == 0 && committed);
          CHECK(feedback.ptag == unsigned(cycle - 3) % unsigned(capacity));
          accepted++;
        } else if (reject && cycle == 4) {
          CHECK(feedback_valid && feedback.pdisposition == unsigned(reject) &&
                feedback.ptag == 1 % unsigned(capacity) && !issue_ready);
          if (reject == 2)
            CHECK(!committed && outcome_valid);
        } else if (cycle >= 5 && reject) {
          CHECK(!feedback_valid && !committed && !requested);
        }
        step();
      }
      CHECK(accepted == (reject ? 1 : 4));
      drain();
    }

    initialize();
    const auto raw = std::uint64_t(lookup_data);
    const auto full_word = raw & low_mask(word_bytes * 8);

    // Prepared packed loads launch in their issue cycle and return two cycles
    // later. Precise fallback and certified capture keep distinct feedback.
    for (unsigned certificate = 0; certificate < 2; ++certificate) {
      initialize();
      certified = certificate;
      packed = 1;
      address = physical_address = 0x8000;
      width = word_bytes == 8 ? 3 : 2;
      byte_mask = low_mask(word_bytes);
      issue_valid = 1;
      eval();
      CHECK(issue_ready && lookup && lookup_address == 0x8000);
      CHECK(!memory_start_ready);
      step();
      issue_valid = 0;
      eval();
      CHECK(!lookup && !completion_valid);
      CHECK(bool(feedback_valid) == bool(certificate));
      step();
      if (certificate)
        CHECK(completion_valid && completed.ptag == 0 && completed.pdata == full_word);
      else
        CHECK(feedback_valid && !feedback.pslow && feedback.pdata == full_word);
      CHECK(bool(memory_start_ready) == bool(certificate));
      if (certificate) {
        completion_ready = 0;
        eval();
        CHECK(!memory_start_ready); // A blocked hit is a retry, not release credit.
        completion_ready = 1;
        eval();
        CHECK(memory_start_ready);
      }
      drain();
    }

    if (capacity > 1) {
      // Older ordinary EX ownership wins over a younger packed bypass.
      // A rejected store rewinds both retained attempts, not just its own tag.
      for (unsigned rejection = 0; rejection < 2; ++rejection) {
        initialize();
        certified = packed = is_store = 1;
        address = physical_address = 0x8000;
        width = word_bytes == 8 ? 3 : 2;
        byte_mask = low_mask(word_bytes);
        lookup_outcome = 2;
        launch();
        CHECK(lookup && lookup_address == 0x8000);
        is_store = 0;
        tag = 1;
        address = physical_address = 0x9000;
        issue_valid = 1;
        eval();
        CHECK(issue_ready && lookup && lookup_address == 0x8000);
        step();
        issue_valid = 0;
        eval();
        CHECK(lookup && lookup_address == 0x9000);
        commit_ready = !rejection;
        step();
        CHECK(committed && !completion_valid);
        if (rejection) {
          CHECK(!store_completed_valid);
          step();
          CHECK(!completion_valid);
          commit_ready = 1;
          step();
          CHECK(lookup && lookup_address == 0x8000);
          step();
          CHECK(lookup && lookup_address == 0x9000 && !completion_valid);
          step();
          CHECK(committed && store_completed_valid && store_completed_tag == 0);
        } else {
          CHECK(store_completed_valid && store_completed_tag == 0);
        }
        lookup_outcome = 1;
        step();
        CHECK(completion_valid && completed.ptag == 1 && completed.pdata == full_word);
        drain();
      }
    }

    initialize();
    // Speculative lookup returns a word; the committed memory responder formats the byte.
    precise_wb();
    CHECK(outcome_valid && feedback.pdisposition == 0 && !feedback.pslow);
    CHECK(feedback.pdata == ((raw >> 8) & 255) && feedback.ppc == 0x4000);
    drain();
    lookup_outcome = 0;
    precise_wb();
    CHECK(requested && feedback.pslow && feedback.pdisposition == 0);
    CHECK(request_address == 0x1001 && request_mask == 2);
    step();
    address = 0x2000;
    response_valid = 1;
    response_data = (raw >> 8) & 255;
    completion_ready = 0;
    eval();
    CHECK(completion_valid && !response_ready && completed.pdata == ((raw >> 8) & 255));
    step(3);
    CHECK(completion_valid && completed.ptag == 0 && !idle);
    completion_ready = 1;
    eval();
    CHECK(response_ready);
    step();
    response_valid = 0;
    drain();

    // A rejected attempt replays without reserving a response or retiring a macro.
    request_ready = 0;
    precise_wb();
    CHECK(feedback.pdisposition == 1 && !outcome_valid && !feedback.pslow);
    drain();
    request_ready = 1;
    request_fault = 1;
    fault_cause = 13;
    fault_address = 0x3000;
    precise_wb();
    CHECK(feedback.pdisposition == 2 && feedback.pfault_uaddress == 0x3000);
    CHECK(feedback.pcause == 13 && !feedback.pslow && outcome_valid);
    drain();
    request_fault = 0;

    // The MEM register must hold the selected fault payload, not the live
    // lookup word or the following cycle's guest metadata.
    address = 0x1001;
    for (unsigned kind : {4u, 5u}) {
      lookup_outcome = kind;
      lookup_guest.ppage_ufault = kind == 4;
      lookup_guest.pdetails.pguest_uvirtual_uaddress = 1;
      lookup_guest.pdetails.pguest_uphysical_uaddress = UINT64_C(0x8000000000002345);
      lookup_guest.pdetails.paccess = 1;
      launch();
      step(2);
      lookup_guest = {};
      lookup_outcome = 1;
      eval();
      CHECK(outcome_valid && feedback_valid && feedback.pdisposition == 2);
      CHECK(feedback.pcause == (kind == 4 ? 21 : 5) && feedback.pfault_uaddress == address);
      CHECK(guest.pguest_uvirtual_uaddress && guest.paccess == 1);
      CHECK(guest.pguest_uphysical_uaddress == UINT64_C(0x8000000000002345));
      CHECK(!completion_valid && !requested);
      drain();
      precise_wb();
      CHECK(feedback.pdisposition == 0 && feedback.pdata == ((raw >> 8) & 255));
      CHECK(!guest.pguest_uvirtual_uaddress);
      drain();
    }

    // Stores position byte data for the raw-word cache port and retry failed commits.
    is_store = 1;
    address = 0x1001;
    lookup_outcome = 2;
    launch();
    CHECK(lookup && lookup_store == 0xab00);
    step(2);
    CHECK(committed && feedback_valid && feedback.pdisposition == 0);
    drain();
    commit_ready = 0;
    precise_wb();
    CHECK(committed && feedback.pdisposition == 1);
    drain();
    commit_ready = 1;

    // Split service owns the attempt until its outcome; it receives unshifted data.
    lookup_outcome = 0;
    const auto page = word_bytes == 8 ? UINT64_C(0xffffffc100000000) : UINT64_C(0x81000000);
    address = page + 0x1fff;
    width = 1;
    store_data = 0x1234;
    launch();
    CHECK(!lookup);
    step(2);
    CHECK(split_requested && !feedback_valid && split_store == 0x1234 && split_address == page + 0x1fff);
    step();
    eval();
    CHECK(!issue_ready && !idle);
    address = 0x6001;
    pc = 0x8000;
    step(4);
    split_valid = 1;
    split_page_fault = 1;
    split_fault_address = page + 0x2000;
    eval();
    CHECK(feedback_valid && outcome_valid && feedback.pdisposition == 2);
    CHECK(feedback.pcause == 15 && feedback.pfault_uaddress == page + 0x2000 && feedback.ppc == 0x4000);
    CHECK(!completion_valid);
    step();
    split_valid = split_page_fault = 0;
    drain();

    // Fault-first guest failure keeps the faulting fragment, not the element base.
    is_store = 0;
    truncate = 1;
    address = page + 0x1fff;
    launch();
    step(3);
    split_valid = split_guest_fault = 1;
    eval();
    CHECK(feedback_valid && feedback.pdisposition == 3 && feedback.pcause == 21);
    CHECK(feedback.pfault_uaddress == page + 0x2000 && guest.pguest_uvirtual_uaddress);
    CHECK(guest.pguest_uphysical_uaddress == 0x2345);
    step();
    split_valid = split_guest_fault = truncate = 0;
    drain();
    // A successful split authorizes first, then returns its already aligned value.
    launch();
    step(3);
    split_data = 0x4321;
    split_valid = 1;
    eval();
    CHECK(feedback_valid && feedback.pslow && feedback.pdisposition == 0);
    step();
    split_valid = 0;
    completion_ready = 0;
    eval();
    CHECK(completion_valid && completed.pdata == 0x4321);
    step(2);
    completion_ready = 1;
    drain();

    // Drive a younger store into MEM on the split's WB edge. Recovery
    // must discard it even if the split is rejected and needs replay.
    for (bool store : {false, true}) {
      initialize();
      const unsigned split_tag = capacity - 1;
      for (bool accept : {false, true}) {
        address = page + 0x1fff;
        pc = 0x4000;
        tag = split_tag;
        width = 1;
        is_store = store;
        store_data = 0x5abe;
        split_ready = accept;
        launch();
        CHECK(!lookup);
        address = 0x7000;
        pc = 0x5000;
        tag = width = 0;
        is_store = 1;
        store_data = 0xca;
        lookup_outcome = 2;
        launch();
        CHECK(lookup && lookup_address == 0x7000);
        step();
        CHECK(split_requested && split_address == page + 0x1fff && !committed);
        if (store) CHECK(split_store == 0x5abe);
        CHECK(bool(feedback_valid) == !accept && !outcome_valid);
        if (!accept)
          CHECK(feedback.pdisposition == 1 && feedback.ptag == split_tag);
        step();
        CHECK(!committed && !feedback_valid && !split_requested && !requested);
        if (!accept) drain();
      }
      for (unsigned cycle = 0; cycle < 4; ++cycle) {
        CHECK(!idle && !issue_ready && !memory_start_ready && !committed);
        CHECK(!requested && !feedback_valid && !completion_valid && !outcome_valid);
        step();
      }
      split_data = 0x7654;
      split_valid = 1;
      completion_ready = 0;
      eval();
      CHECK(feedback_valid && outcome_valid && feedback.pslow && feedback.pdisposition == 0);
      CHECK(feedback.ptag == split_tag && feedback.ppc == 0x4000);
      CHECK(!completion_valid && !committed && !split_requested);
      step();
      split_valid = 0;
      split_data = 0;
      for (unsigned cycle = 0; cycle < 3; ++cycle) {
        eval();
        CHECK(completion_valid && completed.ptag == split_tag && completed.pdata == 0x7654);
        CHECK(!feedback_valid && !outcome_valid && !committed);
        step();
      }
      completion_ready = 1;
      step();
      CHECK(!completion_valid);
      precise_wb();
      CHECK(committed && feedback.ppc == 0x5000 && feedback.ptag == 0);
      drain();
    }

    initialize();
    enabled = 0;
    lookup_outcome = 4;
    request_ready = 0;
    launch();
    CHECK(!lookup);
    step(2);
    CHECK(feedback_valid && feedback.pdisposition == 0 && outcome_valid);
    CHECK(!requested && !committed && !split_requested);
    drain();

    // A certificate makes capture irrevocable. Cache replay stays inside the LSU,
    // even if live scalar controls and the next descriptor change afterward.
    initialize();
    certified = 1;
    lookup_outcome = 3;
    launch();
    CHECK(feedback_valid && feedback.pslow && feedback.pdisposition == 0);
    CHECK(lookup && lookup_physical && lookup_address == 0x8001);
    pc = 0x5000;
    is_store = 1;
    physical_address = 0x9000;
    step();
    CHECK(!feedback_valid);
    step(5);
    CHECK(!feedback_valid && !outcome_valid && !idle);
    lookup_outcome = 1;
    completion_ready = 0;
    for (unsigned i = 0; !completion_valid && i < 12; ++i)
      step();
    CHECK(completion_valid && completed.pdata == ((raw >> 8) & 255));
    completion_ready = 1;
    step();
    drain();

    // Only capture reports the VA. Both rejected physical attempts and the
    // accepted store must use the original owner and payload, not the live offer.
    initialize();
    const auto pa = word_bytes == 8 ? UINT64_C(0x12345678000) : UINT64_C(0xabcdef00);
    const auto va = page + (pa & 0xfff);
    const unsigned owner = capacity - 1;
    const unsigned mask = word_bytes == 8 ? 0xa5 : 0x5;
    certified = packed = is_store = 1;
    lookup_outcome = request_ready = 0;
    tag = owner;
    byte_mask = mask;
    width = word_bytes == 8 ? 3 : 2;
    physical_address = pa;
    address = va;
    store_data = full_word;
    launch();
    pc = 0x5100;
    tag = 0;
    address = 0x6002;
    physical_address = 0x7002;
    store_data = width = byte_mask = certified = is_store = packed = 0;
    // In the one-slot fixture keep a second certified offer live but unaccepted.
    if (capacity == 1) certified = issue_valid = 1;
    eval();
    CHECK(feedback_valid && feedback.pslow && feedback.pdisposition == 0);
    CHECK(feedback.ptag == owner && feedback.ppc == 0x4000 && feedback.pfault_uaddress == va);
    CHECK(lookup && lookup_physical && lookup_address == pa);
    unsigned offers = 0;
    for (unsigned cycle = 0; cycle < 24 && offers < 3; ++cycle) {
      step();
      CHECK(!feedback_valid && !outcome_valid && !completion_valid);
      if (capacity == 1) CHECK(!issue_ready);
      if (requested) {
        CHECK(request_physical && request_is_store && request_address == pa);
        CHECK(request_store == full_word && request_mask == mask);
        if (++offers == 3) request_ready = 1;
      }
    }
    CHECK(offers == 3);
    issue_valid = 0;
    step();
    response_valid = 1;
    eval();
    CHECK(response_ready && completion_valid && completed.ptag == owner);
    step();
    response_valid = 0;
    drain();

    // Store-hit completion bypasses load-return backpressure entirely.
    initialize();
    certified = is_store = 1;
    lookup_outcome = 2;
    completion_ready = 0;
    launch();
    CHECK(feedback_valid && feedback.pslow);
    step(2);
    CHECK(committed && store_completed_valid && store_completed_tag == 0);
    step();
    CHECK(!committed && !completion_valid && !store_completed_valid);
    step(5);
    CHECK(!committed && !completion_valid && !store_completed_valid && idle);
    completion_ready = 1;
    drain();

    if (capacity > 1) {
      // A store hit and an older load response complete together even when
      // the data-return lane was backpressured up to that commit cycle.
      initialize();
      certified = 1;
      lookup_outcome = 0;
      completion_ready = 0;
      launch();
      step(2);
      CHECK(requested);
      step();
      is_store = 1;
      tag = 1;
      lookup_outcome = 2;
      launch();
      step(2);
      response_valid = 1;
      response_data = (raw >> 8) & 255;
      eval();
      CHECK(committed && store_completed_valid && store_completed_tag == 1);
      CHECK(completion_valid && completed.ptag == 0 && !response_ready);
      completion_ready = 1;
      eval();
      CHECK(store_completed_valid && completion_valid && response_ready);
      step();
      response_valid = 0;
      drain();

      // Retrying a younger certified beat must neither reissue the accepted
      // prefix nor erase its independently backpressured response owner.
      initialize();
      certified = 1;
      lookup_outcome = 0;
      completion_ready = 0;
      launch();
      CHECK(feedback_valid && feedback.ptag == 0);
      tag = 1;
      physical_address = 0x9002;
      address = 0x2002;
      launch();
      CHECK(feedback_valid && feedback.ptag == 1);
      step();
      CHECK(requested && request_address == 0x8001);
      step();
      request_ready = 0;
      response_valid = 1;
      response_data = (raw >> 8) & 255;
      eval();
      CHECK(requested && request_address == 0x9002 && !feedback_valid);
      CHECK(completion_valid && completed.ptag == 0 && !response_ready);
      step();
      request_ready = 1;
      for (unsigned wait = 0; !requested && wait < 12; ++wait)
        step();
      CHECK(requested && request_address == 0x9002);
      CHECK(completion_valid && completed.ptag == 0 && completed.pdata == ((raw >> 8) & 255));
      completion_ready = 1;
      step();
      response_valid = 0;
      step(2);
      CHECK(!requested && !idle);
      response_valid = 1;
      response_data = (raw >> 16) & 255;
      eval();
      CHECK(completion_valid && completed.ptag == 1 && completed.pdata == ((raw >> 16) & 255));
      step();
      response_valid = 0;
      drain();
    }
  });
}
