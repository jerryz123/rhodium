// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"

using Word = decltype(commit_in.pbits.pdata);
constexpr unsigned bytes = sizeof(Word);
constexpr unsigned slots = std::tuple_size_v<std::remove_reference_t<decltype(accepted_slots)>>;
constexpr unsigned all_bytes = (1u << bytes) - 1;
std::array<Word, slots> slot_words{};
unsigned writes = 0, releases = 0;

Word byte_mask(unsigned enabled) {
  Word result = 0;
  for (unsigned byte = 0; byte < bytes; ++byte)
    if (enabled & (1u << byte)) result |= Word(0xff) << (byte * 8);
  return result;
}

Word pattern(unsigned seed) {
  Word result = 0;
  for (unsigned byte = 0; byte < bytes; ++byte)
    result |= Word((seed + 37 * byte) & 0xff) << (byte * 8);
  return result;
}

void settle() {
  head_word = slot_words[head];
  eval();
  // Independent byte rotation supplies the shared alignment service.
  const unsigned shift = alignment_out.pbits.pbytes;
  const Word data = alignment_out.pbits.pdata;
  aligned = shift ? Word((data >> (shift * 8)) |
                         (data << ((bytes - shift) * 8))) : data;
  eval();
}

struct Expected {
  bool write = false;
  unsigned row = 0;
  Word data = 0;
  unsigned mask = 0;
  bool release = false;
};

void step(Expected expected = {}) {
  settle();
  CHECK(bool(write_out.pvalid) == expected.write);
  CHECK(bool(released_out.pvalid) == expected.release);
  if (expected.write) {
    CHECK(write_out.pbits.paddress == expected.row);
    CHECK(write_out.pbits.pmask == byte_mask(expected.mask));
    CHECK((write_out.pbits.pdata & byte_mask(expected.mask)) ==
          (expected.data & byte_mask(expected.mask)));
    ++writes;
  }
  if (expected.release) {
    CHECK(released_out.pbits == head);
    ++releases;
  }
  if (retain_hit_out.pvalid)
    slot_words[retain_hit_out.pbits.ptag] = retain_hit_out.pbits.pdata;
  if (retain_return_out.pvalid)
    slot_words[retain_return_out.pbits.ptag] = retain_return_out.pbits.pdata;
  auto accepted = accepted_slots;
  if (commit_in.pvalid) accepted[commit_in.pbits.ptag] = 1;
  if (expected.release) accepted[head] = 0;
  const unsigned next_head = expected.release ? (head + 1) % slots : unsigned(head);
  tick_model();
  accepted_slots = accepted;
  head = next_head;
}

void reserve_row(unsigned row, unsigned enabled, unsigned instruction_owner,
                 unsigned split = 0) {
  CHECK(!accepted_slots[head]);
  reserve_in = {};
  reserve_in.pvalid = 1;
  reserve_in.pbits.ptag = head;
  auto &entry = reserve_in.pbits.pentry;
  auto &placement = entry.pplacement;
  placement.pmask = enabled;
  placement.pgeometry.pbase = row;
  placement.pdirect = !split && enabled == all_bytes;
  entry.pcheckpoint.pbefore.pelement = split ? bytes - split : 0;
  for (unsigned lane = 0; lane < bytes; ++lane)
    if (enabled & (1u << lane))
      placement.pclaims |= 1u << (split && lane >= split ? 8 : 0);
  step();
  slot_owners[reserve_in.pbits.ptag] = instruction_owner;
  reserve_in.pvalid = 0;
}

void accept(Word data, bool delayed = false) {
  commit_in = {};
  commit_in.pvalid = 1;
  commit_in.pbits.ptag = head;
  commit_in.pbits.pdata = data;
  commit_in.pbits.pslow = delayed;
  step();
  commit_in.pvalid = 0;
}

void claim(unsigned row, unsigned query_owner, bool foreign) {
  owner = query_owner;
  settle();
  CHECK(active);
  for (unsigned index = 0; index < busy_rows.size(); ++index) {
    CHECK(bool(busy_rows[index]) == (index == row));
    CHECK(bool(foreign_rows[index]) == (foreign && index == row));
  }
}

void handoff(unsigned old_owner, unsigned row) {
  const unsigned young_owner = old_owner ^ 1;
  const unsigned old_mask = (1u << 1) | (1u << (bytes - 1));
  const unsigned young_mask = 1u | (1u << 1);
  const Word old_data = pattern(21 + row), young_data = pattern(167 + row);
  const unsigned start_writes = writes, start_releases = releases;
  closed_owners = {};
  owner = old_owner;
  const unsigned old_tag = head;
  write_available = 0;
  reserve_row(row, old_mask, old_owner);
  accept(old_data, true);
  completion_in.pvalid = 1;
  completion_in.pbits.ptag = head;
  completion_in.pbits.pdata = old_data;
  settle();
  CHECK(completion_out.pready);
  step();
  completion_in.pvalid = 0;
  for (unsigned cycle = 0; cycle < 4; ++cycle) step();
  write_available = 1;
  step({false, 0, 0, 0, true}); // Capture a partial row and reclaim its slot.
  claim(row, old_owner, false);
  claim(row, young_owner, true);
  closed_owners[old_owner] = 1;
  write_available = 0;
  // Accept the next owner's overlapping row while the old suffix is blocked.
  // Its slot may retain a result, but it cannot merge into the older carry.
  reserve_row(row, young_mask, young_owner);
  if (slots == 1) CHECK(head == old_tag && slot_owners[old_tag] == young_owner);
  claim(row, young_owner, true); // Reassignment cannot change the carry's owner.
  accept(young_data);
  for (unsigned cycle = 0; cycle < 5; ++cycle) {
    // Live younger payloads must not replace the accepted old carry.
    commit_in.pbits.pdata = pattern(cycle + 200);
    settle();
    CHECK(drain_blocked);
    CHECK(!alignment_out.pvalid);
    claim(row, young_owner, true);
    claim(row, old_owner, true); // The overlapping younger slot is also visible.
    owner = young_owner;
    step();
  }
  write_available = 1;
  step({true, row, old_data, old_mask, false});
  settle();
  CHECK(active && busy_rows[row] && !foreign_rows[row]);

  // Reuse the same row under the next owner, with an overlapping byte and a
  // different mask. Bytes from the prior owner must not leak into this write.
  step({false, 0, 0, 0, true}); // Capture the successor; no duplicate old flush.
  claim(row, young_owner, false);
  claim(row, old_owner, true);
  closed_owners[young_owner] = 1;
  write_available = 0;
  for (unsigned cycle = 0; cycle < 3; ++cycle) step();
  write_available = 1;
  step({true, row, young_data, young_mask, false});
  step();
  settle();
  CHECK(!active && !busy_rows[row]);
  CHECK(writes == start_writes + 2 && releases == start_releases + 2);
}

void split_merge(unsigned count, unsigned row) {
  closed_owners = {};
  owner = count % 2;
  const Word first = pattern(count + 7), second = pattern(count + 93);
  const unsigned prefix_mask = ((1u << count) - 1) << (bytes - count);
  const unsigned suffix_mask = (1u << (bytes - count)) - 1;
  write_available = 0;
  reserve_row(row, all_bytes, owner, count);
  accept(first);
  for (unsigned cycle = 0; cycle < 3; ++cycle) step();
  write_available = 1;
  step({true, row, Word(first << ((bytes - count) * 8)), prefix_mask, true});
  claim(row + 1, owner, false);
  settle();
  CHECK(!busy_rows[row]);

  // The next beat completes the carried suffix. Stall before its read and
  // ensure a full row writes and releases on the same edge once granted.
  write_available = 0;
  reserve_row(row + 1, all_bytes ^ suffix_mask, owner);
  accept(second);
  for (unsigned cycle = 0; cycle < 4; ++cycle) step();
  write_available = 1;
  const Word combined = (first >> (count * 8)) |
                        (second & byte_mask(all_bytes ^ suffix_mask));
  step({true, row + 1, combined, all_bytes, true});
  step();
  settle();
  CHECK(!active && !busy_rows[row + 1]);
}

// Start on the last byte of the last field at a row or register boundary. The
// remaining bytes wrap to field zero, with holes and EMUL-spaced destinations.
void segmented_claims(unsigned fields, unsigned shift) {
  dut.inputs = {};
  reset = 1;
  tick_model();
  reset = 0;
  drain_enable = alignment_available = direct_write_available = 1;
  constexpr unsigned register_bytes = 16;
  constexpr unsigned base = 8 * register_bytes;
  const unsigned stride = register_bytes << shift;
  const unsigned boundary = shift ? register_bytes : bytes;
  reserve_in.pvalid = 1;
  auto &entry = reserve_in.pbits.pentry;
  auto &placement = entry.pplacement;
  placement.pgeometry.pbase = (base + boundary - 1) / bytes;
  placement.pgeometry.pnf = fields - 1;
  placement.pgeometry.pgroup_ushift = shift;
  placement.pgeometry.peew = 1;
  entry.pcheckpoint.pbefore.pelement = boundary / 2 - 1;
  entry.pcheckpoint.pbefore.pfield = fields - 1;
  entry.pcheckpoint.pbefore.pbyte = 1;
  placement.pmask = all_bytes & ~6u;
  std::decay_t<decltype(busy_rows)> expected{};
  for (unsigned lane = 0; lane < bytes; ++lane) {
    const unsigned stream = (boundary * fields - 1) + lane;
    const unsigned field = (stream / 2) % fields;
    const unsigned byte = base + field * stride + (stream / (fields * 2)) * 2 + stream % 2;
    if (placement.pmask & (1u << lane)) {
      const unsigned row = stream / (fields * 2) == boundary / 2 - 1 ? 0 : 1;
      placement.pclaims |= 1u << (8 * row + (field << shift));
      expected[byte / bytes] = 1;
    }
  }
  step();
  reserve_in = {};
  accept(pattern(42));
  for (unsigned cycle = 0; cycle < 4; ++cycle) {
    owner = cycle & 1;
    settle();
    CHECK(busy_rows == expected);
    for (unsigned row = 0; row < expected.size(); ++row)
      CHECK(bool(foreign_rows[row]) == (owner && expected[row]));
    step();
  }
}

// Distinct positions and masks make a live input, stale slot, or wrong tag observable.
void arrive(unsigned tag, unsigned element) {
  checked_in.pvalid = 1;
  checked_in.pbits.ptag = tag;
  auto &pos = checked_in.pbits.pmetadata.pcheckpoint;
  auto &m = checked_in.pbits.pmetadata.pplacement;
  pos.psequence = 256 + element;
  pos.pbefore.pelement = element;
  pos.pend = element + 1;
  pos.plast = element & 1;
  m.psplat = (element >> 1) & 1;
  m.pdestination = 8 + element;
  m.pstore = (element >> 2) & 1;
  m.prow = 16 + element;
  m.poffset = element % bytes;
  m.penables = m.pstore ? 0 : 1u << m.poffset;
}

void resolve(unsigned tag, unsigned element) {
  decide_in.pvalid = 1;
  decide_in.pbits = tag;
  settle();
  CHECK(matched_out.pvalid);
  const auto &pos = matched_out.pbits.pcheckpoint;
  const auto &m = matched_out.pbits.pplacement;
  CHECK(pos.psequence == 256 + element && pos.pbefore.pelement == element && pos.pend == element + 1);
  CHECK(pos.plast == (element & 1) && m.psplat == ((element >> 1) & 1));
  CHECK(m.pdestination == 8 + element && m.pstore == ((element >> 2) & 1));
  CHECK(m.prow == 16 + element && m.poffset == element % bytes);
  CHECK(m.penables == (m.pstore ? 0 : 1u << (element % bytes)));
  step();
  decide_in = {};
  checked_in = {};
}

void mixed_metadata() {
  dut.inputs = {};
  reset = 1;
  tick_model();
  reset = 0;
  drain_enable = alignment_available = direct_write_available = 1;
  arrive(0, 1);
  resolve(0, 1); // Same-cycle decision bypass.
  arrive(0, 2);
  step();
  checked_in = {};
  for (unsigned i = 0; i < 5; ++i) step();
  if (slots > 1) arrive(1, 4);
  resolve(0, 2); // Older decision must not consume the younger arrival.
  if (slots > 1) resolve(1, 4);

  if (slots > 1) {
    // Simultaneous writes to different slots. A retry must leave the older
    // packed slot intact and drop both the held and the returning suffix.
    arrive(1, 3);
    reserve_row(12, all_bytes, 0);
    checked_in = {};
    accept(pattern(81), true);
    claim(12, 1, true);
    arrive(2, 4);
    step();
    arrive(3, 5);
    replay = 1;
    resolve(1, 3);
    replay = 0;
    claim(12, 1, true);
    for (unsigned tag = 1; tag <= 3; ++tag) {
      arrive(tag, 8 + tag);
      resolve(tag, 8 + tag);
    }
    completion_in.pvalid = 1;
    completion_in.pbits.ptag = head;
    completion_in.pbits.pdata = pattern(81);
    step({true, 12, pattern(81), all_bytes, true});
    completion_in = {};
  }

  // Reassign the same slot after a rejected checked attempt, even at depth one.
  arrive(head, 6);
  step();
  checked_in = {};
  replay = 1;
  resolve(head, 6);
  replay = 0;
  reserve_row(14, all_bytes, 0);
  commit_in = {};
  commit_in.pvalid = 1;
  commit_in.pbits.ptag = head;
  commit_in.pbits.pdata = pattern(99);
  step({true, 14, pattern(99), all_bytes, true});
  commit_in = {};
  settle();
  CHECK(!active && !matched_out.pvalid);
}

int main() {
  return run_test([] {
    reset = 1;
    tick_model();
    reset = 0;
    drain_enable = alignment_available = direct_write_available = 1;
    for (unsigned repeat = 0; repeat < 8; ++repeat)
      handoff(repeat % 2, 8 + repeat);
    for (unsigned count = 1; count < bytes; ++count)
      split_merge(count, 24 + count * 2);
    for (unsigned fields = 2; fields <= 8; ++fields)
      for (unsigned shift = 0; (fields << shift) <= 8; ++shift)
        segmented_claims(fields, shift);
    mixed_metadata();
  });
}
