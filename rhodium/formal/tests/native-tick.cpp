// SPDX-License-Identifier: Apache-2.0
#include "Arbitration.hpp"
#include "Feedback.hpp"
#include "Folding.hpp"
#include "Latch.hpp"
#include "Broadcast.hpp"
#include "Cascade.hpp"
#include "Composed.hpp"
#include "Dense.hpp"
#include "Join.hpp"
#include "Indexed.hpp"
#include "Matrices.hpp"
#include "Mixed.hpp"
#include "Pair.hpp"
#include "Pipeline.hpp"
#include "Products.hpp"
#include "Projections.hpp"
#include "Reader.hpp"
#include "Rotating.hpp"
#include "Routed.hpp"
#include "Seeded.hpp"
#include <cassert>
#include <deque>
#include <initializer_list>
#include <string_view>

template<class F>
void expect_error(std::string_view message, F run) {
  try {
    run();
    assert(false && "expected the edge to fail");
  } catch (const rspecsim::Error& e) {
    assert(e.what() == message);
  }
}

template<std::size_t N>
void check_byte_queue() {
  using Queue = rspecsim::Seq<std::uint8_t, N>;
  for (std::size_t used = 0; used <= N; ++used) {
    Queue old{};
    rspecsim::store(old.count.data(), std::uint64_t(used));
    for (std::size_t i = 0; i < N; ++i) old.items[i] = static_cast<std::uint8_t>(0xff - i);
    for (bool pop : {false, true}) {
      for (bool push : {false, true}) {
        Queue next{};
        unsigned demands = 0;
        auto update = [&] {
          old.template update_into<false, false>(next, pop, push, [&] { ++demands; return 0x80; });
        };
        if (pop && !used) {
          expect_error("cannot read or remove from an empty sequence", update);
        } else if (push && !pop && used == N) {
          expect_error("cannot append to a full sequence", update);
        } else {
          update();
          const auto kept = used - pop;
          assert(next.size() == kept + push);
          for (std::size_t i = 0; i < kept; ++i) assert(next.items[i] == old.items[i + pop]);
          if (push) assert(next.items[kept] == 0x80);
          assert(demands == unsigned(push));
          continue;
        }
        assert(demands == 0);
      }
    }
  }
}

void check_rotating_queue() {
  using Model = rspecsim_pRotating::Model;
  Model q;
  Model::State old{};
  q.inputs.ppush = true;
  q.inputs.pdata = 17;
  expect_error("cannot append to a full sequence", [&] { q.tick(); });
  q.inputs.ppop = true;
  expect_error("undefined event sample: item", [&] { q.tick_outputs(); });
  for (unsigned i = 0; i < 68; ++i) {
    // A rejected replacement must not overwrite the head, even at wraparound.
    q.inputs.pdata = 42;
    if (i % 2) expect_error("undefined event sample: removed", [&] { q.tick(); });
    else expect_error("undefined event sample: removed", [&] { q.tick_outputs(); });
    q.inputs.pdata = 100 + i;
    Model::State next{};
    const auto ref = Model::transition(old, q.inputs, next);
    const auto edge = q.tick();
    assert(edge.outputs.pcount == 17 && edge.outputs.phead == (i < 17 ? i : 100 + i - 17));
    assert(edge.outputs.psecond == ref.outputs.psecond);
    assert(edge.events.premoved == edge.outputs.phead && edge.events.premoved == ref.events.premoved);
    old = next;
  }
  q.inputs = {};
  q.inputs.pclear = true;
  assert(q.tick_outputs().pcount == 17);
  q.inputs.pclear = false;
  q.inputs.ppop = true;
  expect_error("cannot read or remove from an empty sequence", [&] { q.tick(); });
  q.inputs.ppop = false;
  q.inputs.pdata = 17;
  assert(!q.tick_outputs().phead); // Holding must not demand the append payload.
  q.inputs.ppush = true;
  q.inputs.pdata = 51;
  assert(q.tick().outputs.pcount == 0);
  q.inputs.ppush = false;
  const auto held = q.tick_outputs();
  assert(held.phead == 51 && !held.psecond && held.pcount == 1);
}

void check_mixed_state() {
  using Model = rspecsim_pMixed::Model;
  Model m;
  Model::State old{};
  for (unsigned i = 0; i < 80; ++i) {
    m.inputs.pshow = (i % 3 != 0);
    // Even a hold must check the event. No field may advance on failure.
    m.inputs.pdata = 42;
    if (i % 2) expect_error("undefined event sample: mixed event", [&] { m.tick(); });
    else expect_error("undefined event sample: mixed event", [&] { m.tick_outputs(); });
    m.inputs.pdata = 100 + i;
    Model::State next{};
    const auto ref = Model::transition(old, m.inputs, next);
    const auto out = (i % 2) ? m.tick().outputs : m.tick_outputs();
    assert(out.pfirst == old.pa.front() && out.psecond == old.pb.front());
    assert(out.pheld == old.pheld && ref.events.pcheck == old.pheld);
    assert(out.psnapshot && out.psnapshot->size() == 1 && out.psnapshot->front() == old.pc.front());
    assert(next.pheld == (m.inputs.pshow ? old.pb.front() : old.pheld));
    assert(next.pb.front() == (m.inputs.pshow ? old.pa.front() : old.pb.front()));
    old = next;
  }
}

void check_composed_edits() {
  rspecsim_pPipeline::Model m;
  std::deque<unsigned> a, b;
  for (unsigned i = 1; i <= 17; ++i) {
    a.push_back(i);
    b.push_back(i);
  }
  unsigned prev = 99, last = 99;
  for (unsigned i = 0; i < 100; ++i) {
    m.inputs.pdata = 100 + i;
    m.inputs.pleft = i % 4 != 0;
    m.inputs.pright = i % 5 != 0;
    // Reject each occurrence in turn so rollback is tested in either child order.
    m.inputs.paok = false;
    m.inputs.pbok = true;
    expect_error("undefined event sample: stage event", [&] { m.tick(); });
    m.inputs.paok = true;
    m.inputs.pbok = false;
    expect_error("undefined event sample: stage event", [&] { m.tick_outputs(); });
    m.inputs.pbok = true;
    const auto out = i % 2 ? m.tick_outputs() : m.tick().outputs;
    assert(out.pprev == prev && out.plast == last);
    assert(out.pfirst.has_value() == m.inputs.pleft);
    assert(out.psecond.has_value() == m.inputs.pright);
    if (m.inputs.pright) {
      assert(out.psecond == b.front());
      last = b.front();
      b.pop_front();
      b.push_back(m.inputs.pleft ? a.front() : 0);
    }
    if (m.inputs.pleft) {
      assert(out.pfirst == a.front());
      prev = a.front();
      a.pop_front();
      a.push_back(m.inputs.pdata);
    }
  }
}

template<class Bytes>
unsigned cell(const Bytes& bits, unsigned i) {
  unsigned value = 0;
  for (unsigned b = 0; b < 19; ++b) {
    const auto bit = i * 19 + b;
    value |= ((bits[bit / 8] >> (bit % 8)) & 1u) << b;
  }
  return value;
}

void check_dense() {
  using M = rspecsim_pDense::Model;
  M m;
  M::State old{};
  int sums[22];
  for (int i = 0; i < 22; ++i) sums[i] = i + 1;
  unsigned prior = 0;
  constexpr unsigned mask = (1u << 19) - 1;
  for (unsigned tick = 0; tick < 32; ++tick) {
    auto& in = m.inputs;
    in.pa = 0x7f80;
    for (int i = 0; i < 11; ++i) in.pb[i] = i * 23 + tick;
    in.pshow = tick % 5 != 1;
    in.penable = tick % 4 != 2;
    in.pclear = tick == 9;
    in.pok = false;
    expect_error("undefined event sample: matrix", [&] { m.tick_outputs(); });
    in.pok = true;
    M::State next{};
    auto ref = M::transition(old, in, next);
    auto out = tick % 2 ? m.tick_outputs() : m.tick().outputs;
    assert(out.pvalue == ref.outputs.pvalue && out.pprior == prior);
    assert(out.pvalue.has_value() == in.pshow);
    prior = unsigned(sums[3]) & mask;
    assert(ref.events.pcheck == prior);
    if (out.pvalue) assert(out.pvalue->back() < 4);
    for (int i = 0; i < 22; ++i) {
      if (out.pvalue) assert(cell(*out.pvalue, i) == (unsigned(sums[i]) & mask));
      if (in.pclear) sums[i] = 0;
      else if (in.penable) sums[i] += (i < 11 ? -128 : 127) * int(std::int8_t(in.pb[i % 11]));
    }
    old = next;
  }

  rspecsim_pBroadcast::Model shared;
  shared.tick();
  const auto out = shared.tick_outputs();
  for (unsigned i = 0; i < 22; ++i) assert(cell(*out.pvalue, i) == i + 2);

  // Only successful parent edges may commit the child's pending work.
  rspecsim_pComposed::Model pair;
  pair.inputs.pshow = pair.inputs.pok = pair.inputs.penable = true;
  pair.inputs.pa = 2;
  pair.inputs.pb[0] = 3;
  expect_error("violated spec input assumption: enabled", [&] { pair.tick(); });
  pair.inputs.paccept = true;
  assert(cell(*pair.tick_outputs().pvalue, 0) == 1);
  assert(cell(*pair.tick().outputs.pvalue, 0) == 7);
}

void check_join() {
  rspecsim_pJoin::Model join;
  assert(!join.tick().outputs.pout);
  join.inputs.pshow = true;
  expect_error("undefined event sample: high", [&] { join.tick_outputs(); });
  join.inputs.pok = true;
  expect_error("undefined event sample: low", [&] { join.tick(); });
  join.inputs.penable = true;
  join.inputs.pdata = 8191;
  join.inputs.pwide = {255, 1, 0, 0, 0, 0, 0, 0, 1};
  const std::array<unsigned char, 12> expected{255, 255, 0, 252, 7, 0, 0, 0, 0, 0, 0, 4};
  assert(join.tick_outputs().pout == expected);
}

void check_projections() {
  rspecsim_pProjections::Model model;
  unsigned prior = 0;
  for (unsigned x = 0; x < 8192; ++x) {
    model.inputs.pdata = x;
    auto out = model.tick_outputs();
    assert(!out.pmiddle && out.pprior == prior);
    prior = (7 * x + 21) & 8191;
    assert(out.psum == prior);
    auto span = (((x + 2) >> 10) & 7) | (((x + 3) & 8191) << 3) | (((x + 4) & 15) << 16);
    assert(out.pspan == span);
  }
  model.inputs.pshow = true;
  model.inputs.pdata = 1;
  expect_error("undefined event sample: high", [&] { model.tick_outputs(); });
  model.inputs.pok = true;
  expect_error("undefined event sample: low", [&] { model.tick(); });
  model.inputs.penable = true;
  auto retry = model.tick().outputs;
  assert(retry.pmiddle == 7 && retry.pprior == prior && retry.psum == 28);
}

static void check_arbitration() {
  rspecsim_pArbitration::Model model;
  for (unsigned cursor = 0; cursor < 128; ++cursor) {
    for (unsigned subset = 0; subset < 32; ++subset) {
      auto& live = model.inputs.prequests;
      live = {};
      model.inputs.pcursor = cursor;
      const unsigned positions[] = {0, 7, 8, 63, 64};
      for (unsigned i = 0; i < 5; ++i) {
        auto lane = positions[i];
        if (subset & (1u << i)) live[lane / 8] |= 1u << (lane % 8);
      }
      auto winner = [&](unsigned width, unsigned start) {
        for (unsigned i = 0; i < width; ++i) {
          auto lane = ((start < width ? start : 0) + i) % width;
          if (live[lane / 8] & (1u << (lane % 8))) return int(lane);
        }
        return -1;
      };
      auto edge = model.tick_outputs();
      int chosen = winner(65, cursor), low = winner(64, cursor % 64);
      assert(edge.pvalid == (chosen >= 0));
      assert(edge.pindex == std::max(chosen, 0));
      assert(edge.plow == (low < 0 ? 0 : UINT64_C(1) << low));
      auto grant = live, remaining = live;
      grant.fill(0);
      if (chosen >= 0) {
        grant[chosen / 8] = 1u << (chosen % 8);
        remaining[chosen / 8] ^= grant[chosen / 8];
      }
      assert(edge.pgrant == grant && edge.premaining == remaining);
    }
  }
}

static void check_folding() {
  rspecsim_pFolding::Model model;
  assert(model.tick_outputs().plast == 127);
  for (unsigned i = 0; i < 17 * 9; ++i) {
    model.inputs.prows = {};
    model.inputs.prows[i / 8] = 1u << (i % 8);
    const unsigned lane = i % 65;
    model.inputs.pmask = {};
    model.inputs.pmask[0] = 1;
    model.inputs.pmask[lane / 8] |= 1u << (lane % 8);
    // Exercise unaligned replacements at the last lane and across byte boundaries.
    model.inputs.penabled = (1u << 16) | (1u << (i % 17));
    auto inverted = model.inputs.prows;
    for (unsigned k = 0; k < 17 * 9; ++k)
      if ((model.inputs.penabled >> (k / 9)) & 1) inverted[k / 8] ^= 1u << (k % 8);
    auto out = model.tick_outputs();
    assert(out.pinverted == inverted);
    assert(out.plast == lane);
    const unsigned bit = (i % 9) * 17 + i / 9;
    std::array<unsigned char, 20> expected{};
    expected[bit / 8] = 1u << (bit % 8);
    assert(out.pcolumns == expected);
  }
}

static void check_matrices() {
  rspecsim_pMatrices::Model model;
  auto transpose_3x5 = [](unsigned rows) {
    unsigned result = 0;
    for (unsigned i = 0; i < 15; ++i)
      result |= ((rows >> i) & 1) << ((i % 5) * 3 + i / 5);
    return result;
  };
  model.inputs.pshow = model.inputs.pok = true;
  for (unsigned rows = 0; rows < (1u << 15); ++rows) {
    model.inputs.prows = rows;
    unsigned reversed = 0;
    for (unsigned i = 0; i < 15; ++i)
      reversed |= ((rows >> i) & 1) << (i / 5 * 5 + 4 - i % 5);
    auto out = model.tick_outputs();
    assert(out.pwire == transpose_3x5(rows) && out.poriginal == rows);
    assert(out.preversed == reversed && out.pdifferent == transpose_3x5(*out.pwire));
    assert(out.plast == (rows ? rows - 1 : 0));
  }
  model.inputs.pok = false;
  model.inputs.prows = 17;
  expect_error("undefined event sample: matrix", [&] { model.tick_outputs(); });
  model.inputs.pshow = false;
  auto hidden = model.tick().outputs;
  assert(!hidden.pwire && hidden.poriginal == 0 && hidden.preversed == 0);
  assert(hidden.plast == 32767 && model.tick_outputs().plast == 0);
}

static void check_routed() {
  rspecsim_pRouted::Model model;
  auto& in = model.inputs;
  in.pleft[9] = 1;
  in.psrc[2] = 42;
  in.pright[7] = 9;
  auto empty = model.tick_outputs();
  assert(empty.pout == in.pright && empty.pchecked->at(0) == 7);
  assert(empty.pdirect == in.pleft && empty.pcopy == empty.pout);
  in.preq = 7;
  in.pstart = 3;
  auto wrapped = model.tick().outputs;
  assert(wrapped.pout == in.pleft && wrapped.pchecked == in.pleft);
  assert(wrapped.pdirect == in.pright && wrapped.pcopy == wrapped.pout);
  in.pstart = 2;
  assert(model.tick_outputs().pout == in.pright);
  in.pstart = 1;
  expect_error("undefined event sample: middle lane", [&] { model.tick_outputs(); });
  in.pok = true;
  in.pshow = true;
  auto visible = model.tick().outputs;
  assert(visible.pout == in.psrc && visible.pchecked == in.psrc);
  in.pshow = false;
  auto hidden = model.tick_outputs();
  assert(hidden.pout == decltype(in.psrc){} && hidden.pchecked == hidden.pout);
  assert(hidden.pdirect == in.psrc && hidden.pbypass == in.psrc && hidden.pcopy == hidden.pout);
  in.pleft = {};
  in.psrc = {};
  assert(visible.pout->at(2) == 42 && wrapped.pout->at(9) == 1);
}

static void check_feedback() {
  rspecsim_pFeedback::Model model;
  model.inputs.pmask[8] = 1;
  auto hidden = model.tick_outputs();
  assert(!hidden.poffer && !hidden.pchanged && hidden.pheld == 127);
  model.inputs.pshow = true;
  expect_error("undefined event sample: transfer", [&] { model.tick(); });
  model.inputs.pmask[8] = 0;
  model.inputs.pmask[0] = 4;
  auto stalled = model.tick_outputs();
  assert(stalled.poffer == 2 && !stalled.pchanged && stalled.pheld == 127);
  model.inputs.pmask[8] = 1;
  expect_error("undefined event sample: transfer", [&] { model.tick_outputs(); });
  model.inputs.pok = true;
  auto accepted = model.tick().outputs;
  assert(accepted.poffer == 64 && accepted.pchanged == true && accepted.pheld == 127);
  auto repeated = model.tick_outputs();
  assert(repeated.pchanged == false && repeated.pheld == 64);
}

void check_indexed() {
  indexed::State state{};
  indexed::Inputs in{};
  state.ptable[0] = 0x101;
  state.ptable[63] = 0x107;
  state.ptable[4] = 0x102;
  const auto top = UINT64_C(1) << 63;
  assert(indexed::filter(state, in) == 0);
  in.plookup = 0x83;
  assert(indexed::filter(state, in) == (top | 1));
  assert(indexed::reverse(state, in) == (top | (top >> 4) | 1));
  in.plive = top;
  assert(indexed::guarded(state, in) == top);
  in.plive |= 2;
  expect_error("undefined event sample: disabled", [&] { indexed::guarded(state, in); });
}

int main() {
  check_indexed();
  check_matrices();
  check_routed();
  check_feedback();
  check_folding();
  check_arbitration();
  rspecsim_pCascade::Model cascade;
  cascade.inputs.ppacked[15] = 0x65; // 31 nibbles at most five
  assert(rspecsim_pCascade::Model::offer_presult({}, cascade.inputs).value());
  assert(cascade.tick_outputs().presult.value());
  assert(!cascade.tick_outputs().presult.value());
  cascade.inputs.ppacked[0] = 0xf1;
  assert(!cascade.tick_outputs().presult.value());
  check_dense();
  check_join();
  check_projections();
  check_composed_edits();
  check_mixed_state();
  check_rotating_queue();

  rspecsim_pProducts::Model products;
  products.inputs.pa = 128;
  products.inputs.pb = 127;
  products.inputs.px = {254, 255, 255, 255, 255, 255, 255, 255, 1}; // -2 in 65 bits
  products.inputs.py = 3;
  const auto first_product = products.tick_outputs();
  assert(first_product.psmall == 0);
  const std::array<std::uint8_t, 10> minus_six{250, 255, 255, 255, 255, 255, 255, 255, 255, 1};
  assert(first_product.plarge == minus_six);
  assert(products.tick().outputs.psmall == (1u << 20) - 128 * 127);
  rspecsim_pSeeded::Model seeded;
  for (unsigned i = 0; i < 512; ++i) {
    const auto sample = seeded.tick_outputs();
    assert(sample.phead == i + 1 && sample.pcount == 512 - i);
  }
  expect_error("cannot read or remove from an empty sequence", [&] { seeded.tick(); });
  check_byte_queue<2>();
  check_byte_queue<6>();
  check_byte_queue<8>(); // A full hold must not shift by the width of the word.
  check_byte_queue<9>();
  rspecsim_pLatch::Model first, second;
  first.inputs.pdata = 4097;
  first.inputs.pshow = true;
  auto edge = first.tick();
  assert(edge.outputs.pout == 5 && edge.events.paccepted == 4097);
  assert(first.tick().outputs.pout == 4097);
  second.inputs.pshow = true;
  assert(second.tick().outputs.pout == 5);

  for (bool full : {false, true}) {
    rspecsim_pLatch::Model latch;
    auto sample = [&] { return full ? latch.tick().outputs : latch.tick_outputs(); };
    latch.inputs.pdata = 17;
    expect_error("undefined event sample: accepted guard", sample);
    latch.inputs.pshow = true;
    latch.inputs.pdata = 42;
    expect_error("undefined event sample: accepted payload", sample);
    latch.inputs.pdata = 0;
    assert(sample().pout == 5);
    latch.inputs.pshow = false;
    latch.inputs.pdata = 42;
    assert(!sample().pout);
    latch.inputs.pshow = true;
    latch.inputs.pdata = 3;
    assert(latch.tick_outputs().pout == 42);
    assert(latch.tick().outputs.pout == 3);
  }

  for (bool full : {false, true}) {
    rspecsim_pReader::Model reader;
    auto sample = [&] { return full ? reader.tick().outputs : reader.tick_outputs(); };
    reader.inputs.pdisable = true;
    expect_error("undefined event sample: left operand", sample);
    reader.inputs.pok = true;
    assert(!sample().phead);
    reader.inputs.pdisable = false;
    reader.inputs.ptake = true;
    reader.inputs.pok = false;
    expect_error("undefined event sample: hidden head", sample);
    reader.inputs.pok = true;
    expect_error("cannot read or remove from an empty sequence", sample);
    reader.inputs.pq = reader.inputs.pq.append(31);
    assert(!sample().phead);
    assert(reader.tick().events.pread == 31);
    reader.inputs.pshow = true;
    reader.inputs.pok = false;
    assert(sample().phead == 31);
    auto shown = reader.tick();
    assert(shown.outputs.phead == 31 && shown.events.pread == 31 && !shown.events.pnever);
  }

  rspecsim_pPair::Model pair;
  pair.inputs = {};
  pair.inputs.pword = 4097;
  pair.inputs.pshow = true;
  expect_error("violated spec input assumption: enabled", [&] { pair.tick(); });
  expect_error("violated spec input assumption: enabled", [&] { pair.tick_outputs(); });
  pair.inputs.penabled = true;
  pair.inputs.pword = 42;
  expect_error("undefined event sample: accepted payload", [&] { pair.tick(); });
  expect_error("undefined event sample: accepted payload", [&] { pair.tick_outputs(); });
  pair.inputs.pword = 4097;
  auto start = pair.tick_outputs();
  assert(start.phead == 5 && start.pend == 7);
  pair.inputs.pshow = false;
  auto hidden = pair.tick().outputs;
  assert(!hidden.phead && hidden.pend == 5);
  pair.inputs.pshow = true;
  assert(pair.tick_outputs().pend == 0);

  pair.inputs.pword = 8192;
  expect_error("value does not fit spec bits", [&] { pair.tick(); });
  expect_error("value does not fit spec bits", [&] { pair.tick_outputs(); });
}
