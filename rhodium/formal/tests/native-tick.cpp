// SPDX-License-Identifier: Apache-2.0
#include "Latch.hpp"
#include "Pair.hpp"
#include "Reader.hpp"
#include "Seeded.hpp"
#include <cassert>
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

int main() {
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
