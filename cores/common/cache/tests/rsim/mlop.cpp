// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <optional>
#include <random>

namespace {
using Offer = std::optional<unsigned>;

// Timestamp oracle: age since the last occurrence in this region, not the
// RTL's bit shifts and recent-position masks. Time advances only on training.
struct Region {
  int number = -1;
  unsigned time = 0;
  std::array<unsigned, 64> last{};
};
struct Reference {
  std::array<Region, 16> table{};
  std::array<std::array<int, 17>, 4> scores{};
  std::array<int, 4> winners{};
  unsigned samples = 0;
  struct Cursor {
    unsigned base = 0, level = 0, age = 64;
    std::array<unsigned, 64> history{};
  };
  std::array<Cursor, 2> cursors{};
  unsigned victim = 0, turn = 0;

  static unsigned slot(unsigned page) { return (page ^ (page >> 4)) % 16; }

  void step(Offer input, bool held) {
    const auto selected = choose();
    const bool armed = std::any_of(winners.begin(), winners.end(), [](int d) { return d != 0; });
    unsigned slot_id = victim;
    if (input) {
      for (int i = 1; i >= 0; --i)
        if (cursors[i].age == 64) slot_id = i;
      for (unsigned i = 0; i < 2; ++i)
        if (cursors[i].age < 64 && cursors[i].base / 64 == *input / 64) slot_id = i;
    }
    for (unsigned i = 0; i < 2; ++i) {
      auto &c = cursors[i];
      if (c.age == 64) continue;
      if (!prediction(c) || (!held && selected == i)) c.level = (c.level + 1) % 4;
      ++c.age;
    }
    if (!held && selected) turn = 1 - *selected;
    if (!input) return;
    const unsigned base = *input;
    const int n = base / 64, pos = base % 64;
    auto &r = table[slot(n)];
    if (r.number != n) { r = {}; r.number = n; }
    ++r.time;
    for (int off = -8; off <= 8; ++off) {
      const int src = pos - off;
      if (!off || src < 0 || src >= 64 || !r.last[src]) continue;
      for (unsigned l = 0; l < scores.size(); ++l)
        scores[l][off + 8] += (r.time - r.last[src] >= (1u << l));
    }
    r.last[pos] = r.time;
    ++samples;
    if (armed || samples == 32 || samples % 256 == 0) {
      cursors[slot_id] = {base, 0, 0, r.last};
      victim = 1 - slot_id;
    }
    if (samples != 32 && samples % 256) return;
    for (unsigned l = 0; l < scores.size(); ++l) {
      int best = (samples == 32 ? 24 : 64) - 1;
      winners[l] = 0;
      for (int m = 1; m <= 8; ++m)
        for (auto off : {m, -m})
          if (scores[l][off + 8] > best) {
            best = scores[l][off + 8]; winners[l] = off;
          }
    }
    if (samples % 256 == 0) scores = {};
  }
  Offer prediction(const Cursor &c) const {
    if (c.age >= 64) return {};
    const unsigned l = c.level;
    const int d = winners[l], pos = int(c.base % 64) + d;
    if (!d || pos < 0 || pos >= 64 || c.history[pos]) return {};
    if (std::find(winners.begin(), winners.begin() + l, d) != winners.begin() + l) return {};
    return c.base + d;
  }
  Offer choose() const {
    for (auto i : {turn, 1-turn})
      if (prediction(cursors[i])) return i;
    return {};
  }
  Offer offer() const {
    auto i = choose();
    return i ? prediction(cursors[*i]) : Offer{};
  }
};
struct Driver {
  Reference ref;
  Offer held;
  void clear() {
    port_in.ptrain.pvalid = 0; reset = 1; tick_model(); reset = 0;
    ref = {}; held = {}; port_in.pcandidate.pready = 1; eval(); CHECK(!port_out.pcandidate.pvalid);
  }
  Offer step(Offer input = {}, bool ready = true) {
    port_in.pcandidate.pready = ready;
    const bool blocked = held.has_value();
    if (!blocked) held = ref.offer();
    if (ready) held = {};
    port_in.ptrain.pvalid = input.has_value();
    port_in.ptrain.pbits = input.value_or(0);
    tick_model(); eval(); ref.step(input, blocked);
    const auto expected = held ? held : ref.offer();
    CHECK(bool(port_out.pcandidate.pvalid) == expected.has_value());
    if (expected) CHECK(port_out.pcandidate.pbits == *expected);
    return expected;
  }
};
}

int main() {
  return run_test([] {
    Driver d;
    // An unconsumed offer crosses both an epoch boundary and the 64-cycle
    // prediction window while training changes the learned stride.
    d.clear();
    for (unsigned i=0; i<32; ++i) d.step(i);
    for (unsigned i=0; i<224; ++i)
      CHECK(d.step(4096 + 64*(i/64) + 63-i%64, false) == 32);
    for (unsigned i=0; i<65; ++i) CHECK(d.step({}, false) == 32);
    CHECK(d.step(8192+32) == 8192+31);
    // Interleave the verifier's 128 KiB-separated pages at different offsets.
    // Both streams must keep predicting in their own physical page, including
    // after the first steady-state decision at sample 256.
    d.clear();
    for (unsigned pair = 0; pair < 5; ++pair) {
      const unsigned src = (0x80005 + pair) * 64, dst = (0x80025 + pair) * 64;
      for (unsigned i = 0; i < 32; ++i) {
        const Offer source = d.step(src+i);
        const Offer dest = d.step(dst+32+i);
        if (pair || i >= 16) CHECK(source == src+i+1);
        if (i == 31) {
          // The destination cannot cross its page. The source can still issue.
          if (dest) CHECK(*dest > src+31 && *dest < src+64);
        } else if (pair || i >= 15) CHECK(dest == dst+33+i);
      }
      for (unsigned i = 0; i < 64; ++i) d.step();
    }
    // Keep A's first line stalled while B trains. On release, B gets
    // the next turn and A continues at +2, not +1 or the current clock phase.
    d.clear();
    for (unsigned i = 0; i < 256; ++i) d.step(i);
    constexpr unsigned a = 16*64+16, b = 18*64+16;
    CHECK(d.step(a) == a+1);
    CHECK(d.step(b, false) == a+1);
    for (unsigned i = 0; i < 5; ++i) CHECK(d.step({}, false) == a+1);
    CHECK(d.step() == b+1);
    CHECK(d.step() == a+2);
    CHECK(d.step() == b+2);
    CHECK(d.step() == a+4);
    CHECK(d.step() == b+4);
    CHECK(d.step() == a+8);
    // Refresh B and replace A while its irrevocable address is still held.
    constexpr unsigned c = 20*64+16;
    CHECK(d.step(b+1, false) == a+8);
    CHECK(d.step(c, false) == a+8);
    CHECK(d.step() == b+2);
    CHECK(d.step() == c+1);
    // These two distinct pages still collide *after* folding: 5^0 == 7^2.
    d.clear();
    for (unsigned i = 0; i < 256; ++i)
      CHECK(!d.step(((i%2 ? 0x80027u : 0x80005u) * 64) + (i/2)%64));
    // Include sample 32's vote; neither idle clocks nor sample 31 may select.
    for (unsigned votes : {23u, 24u}) {
      d.clear();
      for (unsigned i = 0; i < 31-votes; ++i) CHECK(!d.step((i+1)*64));
      for (unsigned i = 0; i < votes; ++i) { CHECK(!d.step(i)); CHECK(!d.step()); }
      CHECK(d.step(votes) == (votes == 24 ? Offer(25) : Offer{}));
      CHECK(!d.step()); // The second lookahead has fewer than 24 votes.
    }
    // Reset on the edge after a cold or full-epoch decision. The forwarded
    // winner was already visible, but neither it nor its final vote may
    // leak into the following sparse stream.
    for (unsigned boundary : {32u, 256u}) {
      d.clear();
      for (unsigned i = 0; i < boundary; ++i) d.step(i % 32 + 64 * (i / 32));
      CHECK(d.ref.winners[0] == 1);
      d.clear();
      for (unsigned i = 0; i < 32; ++i) CHECK(!d.step(i * 64 + 12));
    }
    // At 256, +1 needs its 24 cold votes as well as 40 later votes to qualify.
    // At 288, a strong reverse stream must not trigger another cold decision.
    d.clear();
    unsigned region = 1;
    for (unsigned i = 0; i < 7; ++i) d.step(64*region++);
    for (unsigned i = 0; i <= 24; ++i) d.step(i);
    for (unsigned i = 0; i < 144; ++i) d.step(64*region++);
    for (unsigned i = 0; i < 40; ++i, ++region) {
      d.step(64*region); d.step(64*region + 1);
    }
    CHECK(d.ref.winners[0] == 1);
    for (unsigned i = 0; i < 32; ++i) d.step(64*region + 60-i);
    CHECK(d.step(64*(region+1) + 10) == 64*(region+1) + 11);
    for (bool backwards : {false, true}) {
      d.clear();
      for (unsigned i = 0; i < 256; ++i) d.step(backwards ? 255-i : i);
      constexpr unsigned start = 1024 + 32;
      const int sign = backwards ? -1 : 1;
      CHECK(d.step(start) == start + sign);
      CHECK(d.step() == start + 2*sign);
      CHECK(d.step() == start + 4*sign);
      CHECK(d.step() == start + 8*sign);
      for (unsigned i = 4; i < 64; ++i) CHECK(d.step().has_value());
      CHECK(!d.step()); // No repeated offers after the bounded window.
      const unsigned edge = backwards ? 2048 : 2048+63;
      CHECK(!d.step(edge)); CHECK(!d.step()); CHECK(!d.step()); CHECK(!d.step());
    }
    // Exactly one score lies on the 25% boundary; the epoch's last sample decides.
    for (unsigned pairs : {63u, 64u}) {
      d.clear(); unsigned n = 0;
      for (unsigned i = 0; i < 256-2*pairs; ++i) d.step(64*n++ + 30);
      for (unsigned i = 0; i < pairs; ++i, ++n) {
        d.step(64*n + 30); d.step(64*n + 31);
      }
      CHECK(d.step(64*n + 4).has_value() == (pairs == 64));
    }
    // Four interleaved streams in one region: +1 wins the first three levels,
    // but only the shortest-lookahead slot should present that address.
    d.clear();
    for (unsigned i = 0; i < 256; ++i)
      d.step(64*(i/64) + 16*(i%4) + (i%64)/4);
    CHECK(d.step(4096 + 20) == 4096+21);
    CHECK(!d.step()); CHECK(!d.step());
    // With eight streams, even the farthest level learns +1. Offer it only once per rotation.
    d.clear();
    for (unsigned i = 0; i < 256; ++i)
      d.step(64*(i/64) + 8*(i%8) + (i%64)/8);
    CHECK(d.step(4096+20) == 4096+21);
    CHECK(!d.step()); CHECK(!d.step()); CHECK(!d.step());
    CHECK(d.step() == 4096+21);
    // Every sample replaces the same AMT slot with a different region.
    // Apparent neighbors across tags must not reinforce the old winners.
    for (unsigned i = 0; i < 255; ++i)
      d.step((200+i)*256*64 + 10 + (i%2));
    CHECK(!d.step(4096+32)); CHECK(!d.step()); CHECK(!d.step());
    // Keep learning through a phase change without reset; include aliases,
    // revisits, idle gaps and back-to-back samples.
    std::mt19937 rng(2026);
    for (unsigned i = 0; i < 4096; ++i) {
      if (i % 7 == 0) d.step();
      const auto region = rng() % 4 + ((i/512) % 2) * 16;
      d.step(region*64 + (i < 2048 ? rng()%64 : 63 - (i%64)), i % 5 != 0);
    }
    d.clear();
  });
}
