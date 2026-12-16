// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

using Word = decltype(response_in.pbits.pdata);
constexpr unsigned bytes = sizeof(Word), word_sew = bytes == 8 ? 3 : 2;
constexpr unsigned word_eew = bytes == 8 ? 7 : 6;

static unsigned issued_beats;

static void step() {
  CHECK(test_cycles < 500);
  eval();
  if (issued) ++issued_beats;
  tick_model();
  eval();
}

static void launch(unsigned insn, unsigned base) {
  instruction = insn;
  scalar = base;
  request_valid = 1;
  eval();
  while (!request_ready) step();
  step();
  request_valid = 0;
}

static auto pending(unsigned address) {
  eval();
  while (!resolution_out.pvalid) step();
  CHECK(resolution_out.pbits.paddress == address);
  return resolution_out.pbits;
}

static void decide() {
  decision_hold = 0;
  step();
  decision_hold = 1;
}

static void drain() {
  eval();
  while (active) step();
}

static void respond(unsigned tag, Word data) {
  response_in.pvalid = 1;
  response_in.pbits.ptag = tag;
  response_in.pbits.pdata = data;
  eval();
  while (!response_out.pready) step();
  step();
  response_in = {};
}

// Hold a whole indexed group or the prefix before a split. The accepted
// first element must survive both retry and fault on the second element.
static void indexed_checkpoint(bool split, bool reject) {
  constexpr unsigned load = (1u << 25) | (word_eew << 12) | 0x07;
  constexpr unsigned gather = load | (1u << 26) | (2u << 20) | (12u << 7);
  constexpr Word prefix = 0x7112;
  vtype = (word_sew << 3) | 1; // LMUL=2, four XLEN elements fit on both widths.
  vl = 4;
  launch(load | (2u << 7), 0x400);
  for (unsigned i = 0; i < 4; ++i) {
    pending(0x400 + i * bytes);
    hit_data = i * bytes + (split && i == 1);
    decide();
  }
  drain();

  issued_beats = 0;
  launch(gather, 0x500);
  for (unsigned i = 0; i < 12; ++i) step();
  CHECK(issued_beats == (split ? 2 : 4));
  const auto first = pending(0x500);
  CHECK(!first.ppacked && !first.pprecertified);
  slow = 1;
  decide();
  slow = 0;
  const auto second = pending(0x500 + bytes + split);
  for (unsigned i = 0; i < 5; ++i) step();
  CHECK(issued_beats == (split ? 2 : 4));
  retry = reject;
  fault = !reject;
  decision_hold = 0;
  eval();
  CHECK(bool(fault_start_out.pvalid) == !reject);
  if (!reject) CHECK(fault_start_out.pbits == 1);
  step();
  fault = retry = 0;
  decision_hold = 1;
  if (reject) {
    for (unsigned i = 1; i < 4; ++i) {
      const auto token = pending(0x500 + i * bytes + (split && i == 1));
      if (i == 1) CHECK(token.pcompletion_utag == second.pcompletion_utag);
      hit_data = prefix + i;
      decide();
    }
  }
  for (unsigned i = 0; i < 4; ++i) {
    step();
    CHECK(active && !resolution_out.pvalid);
  }
  respond(first.pcompletion_utag, prefix);
  drain();
  vl = reject ? 4 : 1;
  launch(load | (12u << 7) | 0x20, 0x600);
  for (unsigned i = 0; i < vl; ++i) {
    const auto word = pending(0x600 + i * bytes);
    CHECK(word.pstore && word.pstore_udata == prefix + i);
    decide();
  }
  drain();
}

int main() {
  return run_test([] {
    reset = issue_ready = decision_hold = 1;
    step();
    reset = 0;
    vl = 1;
    vtype = word_sew << 3;
    constexpr unsigned unmasked = 1u << 25;
    constexpr unsigned load_word = unmasked | (word_eew << 12) | 0x07;
    const Word original = static_cast<Word>(UINT64_C(0xf1e2d3c4b5a69788));
    const Word mask = 2u | (3u << (bytes - 2));
    for (unsigned vd : {0u, 8u}) {
      launch(load_word | (vd << 7), 0x100);
      CHECK(pending(0x100).penabled);
      hit_data = vd == 0 ? mask : original;
      decide();
      drain();
    }

    // Masked vle8.v v8,(base),v0.t: reject byte 1 once, then accept it slow.
    // Let the penultimate byte hit and accept the last byte slow.
    vl = bytes;
    vtype = 0;
    launch((8u << 7) | 0x07, 0x200);
    unsigned replay_tag = 0, last_tag = 0;
    for (unsigned lane = 0; lane < bytes; ++lane) {
      auto token = pending(0x200 + lane);
      CHECK(!token.pprecertified && !token.ppacked && !token.pstore);
      CHECK(token.penabled == ((mask >> lane) & 1));
      if (lane == 1) {
        retry = 1;
        decide();
        retry = 0;
        token = pending(0x201);
        CHECK(token.penabled && !token.ppacked && !token.pstore);
        replay_tag = token.pcompletion_utag;
        slow = 1;
      } else if (lane == bytes - 1) {
        last_tag = token.pcompletion_utag;
        CHECK(last_tag != replay_tag);
        slow = 1;
      }
      hit_data = ~Word(0) - 0x2c; // Low byte 0xd3; poison upper bytes.
      decide();
      slow = 0;
    }

    for (unsigned i = 0; i < 8; ++i) {
      CHECK(active && !resolution_out.pvalid);
      step();
    }
    // Return in reverse order. Each tag must retain its own byte offset.
    respond(last_tag, ~Word(0) - 0x3e); // Low byte 0xc1.
    step();
    CHECK(active);
    respond(replay_tag, ~Word(0) - 0xa5); // Low byte 0x5a.
    drain();

    vl = 1;
    vtype = word_sew << 3;
    launch(unmasked | (word_eew << 12) | (8u << 7) | 0x27, 0x300);
    const auto readback = pending(0x300);
    CHECK(readback.pstore && readback.penabled);
    for (unsigned lane = 0; lane < bytes; ++lane) {
      const auto expected = lane == 1 ? 0x5a : lane == bytes - 1 ? 0xc1 :
                            lane == bytes - 2 ? 0xd3 : (original >> (8 * lane)) & 0xff;
      CHECK(((readback.pstore_udata >> (8 * lane)) & 0xff) == expected);
    }
    decide();
    drain();
    for (bool split : {false, true})
      for (bool reject : {false, true})
        indexed_checkpoint(split, reject);
  });
}
