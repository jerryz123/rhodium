// SPDX-License-Identifier: Apache-2.0
#include "Latch.hpp"
#include "Mixed.hpp"
#include "Pair.hpp"
#include "Pipeline.hpp"
#include "Products.hpp"
#include "Reader.hpp"
#include "Rotating.hpp"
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

int main() {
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
