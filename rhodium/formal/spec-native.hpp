// Implements fixed-width concrete spec values and checked bounded sequence operations.
// SPDX-License-Identifier: Apache-2.0
#ifndef RHODIUM_RSPEC_NATIVE_HPP
#define RHODIUM_RSPEC_NATIVE_HPP
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <optional>
#include <type_traits>

namespace rspecsim {
// Messages refer to literals in the generated model or this runtime.
struct Error : std::exception {
  explicit Error(const char* label) : message(label) {}
  const char* what() const noexcept override { return message; }
private:
  const char* message;
};

// Only a partial operation can eliminate a candidate during relational replay.
struct Undefined : Error { using Error::Error; };

[[noreturn, gnu::cold, gnu::noinline]] inline void undefined(const char* message) {
  throw Undefined(message);
}

// Keep exception construction out of the input and sequence fast paths.
[[noreturn, gnu::cold, gnu::noinline]] inline void fail_check(const char* message) {
  throw Error(message);
}

// The index identifies the original predicate without parsing a diagnostic.
struct Assumption : Error {
  Assumption(std::uint64_t index, const char* label) : Error(label), index(index) {}
  std::uint64_t index;
};

using Byte = unsigned char;
template<std::size_t N> using Bits = std::array<Byte, N>;

// A memcpy into a native word places the head in its low byte on these hosts.
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
inline constexpr bool head_in_low_byte = true;
#else
inline constexpr bool head_in_low_byte = false;
#endif

// Read at most eight bits, including a fragment spanning two adjacent bytes.
// The caller supplies an in-range interval, excluding padding in the last byte.
template<class Word>
unsigned fragment(const Word& word, std::size_t offset, unsigned width) {
  const unsigned mask = (1u << width) - 1;
  if constexpr (std::is_integral_v<Word>) return (word >> offset) & mask;
  else {
    const auto byte = offset / 8;
    const auto shift = offset % 8;
    unsigned bits = word[byte] >> shift;
    if (shift + width > 8) bits |= unsigned(word[byte + 1]) << (8 - shift);
    return bits & mask;
  }
}

// Replace a fragment without disturbing the neighboring cells of a packed vector.
template<class Word>
void put_fragment(Word& word, std::size_t offset, unsigned width, unsigned value) {
  const unsigned mask = (1u << width) - 1;
  if constexpr (std::is_integral_v<Word>)
    word = Word((word & ~(std::uint64_t(mask) << offset)) | (std::uint64_t(value & mask) << offset));
  else {
    const auto byte = offset / 8;
    const auto shift = offset % 8;
    const unsigned field = mask << shift, bits = (value & mask) << shift;
    word[byte] = Byte((word[byte] & ~field) | bits);
    if (shift + width > 8) word[byte + 1] = Byte((word[byte + 1] & ~(field >> 8)) | (bits >> 8));
  }
}

// Both fixed projections and dynamically selected cells use little-endian bytes.
template<class Result, std::size_t Width, class Word>
Result packed_slice(const Word& word, std::size_t offset) {
  if constexpr (std::is_integral_v<Word>)
    return Result((word >> offset) & (UINT64_MAX >> (64 - Width)));
  else {
    Result result{};
    for (std::size_t i = 0; i < Width; i += 8) {
      const auto bits = fragment(word, offset + i, std::min<std::size_t>(8, Width - i));
      if constexpr (std::is_integral_v<Result>) result |= std::uint64_t(bits) << i;
      else result[i / 8] = Byte(bits);
    }
    return result;
  }
}

template<class Result, std::size_t Offset, std::size_t Width, std::size_t N>
Result wide_slice(const Bits<N>& word) {
  return packed_slice<Result, Width>(word, Offset);
}

// A lane of at most 24 bits fits a four-byte window even at bit offset seven.
// Move the window back at the end of the buffer and use unaligned-safe copies.
template<class Result, std::size_t Width, class Word>
Result packed_lane(const Word& word, std::size_t lane) {
  if constexpr (head_in_low_byte && Width <= 24 && !std::is_integral_v<Word> && sizeof(Word) >= 4) {
    const auto bit = lane * Width;
    const auto pos = std::min(bit / 8, word.size() - 4);
    std::uint32_t window;
    std::memcpy(&window, word.data() + pos, 4);
    return Result((window >> (bit - pos * 8)) & ((1u << Width) - 1));
  } else return packed_slice<Result, Width>(word, Width * lane);
}

// The vector index was checked by the enclosing guard or the fold bound.
template<std::size_t Width, class Word, class Cell>
Word replace_lane(Word word, std::size_t lane, const Cell& cell) {
  if constexpr (std::is_integral_v<Word>) {
    const auto mask = UINT64_MAX >> (64 - Width);
    const auto offset = Width * lane;
    return Word((word & ~(mask << offset)) | (std::uint64_t(cell) << offset));
  } else if constexpr (head_in_low_byte && Width <= 24 && sizeof(Word) >= 4) {
    const auto bit = lane * Width;
    const auto pos = std::min(bit / 8, word.size() - 4);
    const auto shift = bit - pos * 8;
    std::uint32_t window;
    std::memcpy(&window, word.data() + pos, 4);
    window = (window & ~(((1u << Width) - 1) << shift)) | (std::uint32_t(cell) << shift);
    std::memcpy(word.data() + pos, &window, 4);
    return word;
  }
  for (std::size_t i = 0; i < Width; i += 8) {
    const auto n = std::min<std::size_t>(8, Width - i);
    put_fragment(word, Width * lane + i, n, fragment(cell, i, n));
  }
  return word;
}

// Exchange 1-, 2- and 4-bit blocks across the diagonal of a packed 8x8 tile.
inline std::uint64_t transpose_tile(std::uint64_t x) {
  auto t = (x ^ (x >> 7)) & UINT64_C(0x00aa00aa00aa00aa);
  x ^= t ^ (t << 7);
  t = (x ^ (x >> 14)) & UINT64_C(0x0000cccc0000cccc);
  x ^= t ^ (t << 14);
  t = (x ^ (x >> 28)) & UINT64_C(0x00000000f0f0f0f0);
  return x ^ t ^ (t << 28);
}

// Rectangular edge tiles read and write only their live rows and columns.
template<std::size_t Rows, std::size_t Cols, class Word>
Word transpose(const Word& word) {
  if constexpr (Rows == 1 || Cols == 1) return word;
  if constexpr (Rows * Cols > 64) {
    if (word == Word{}) return word;
  }
  Word out{};
  auto block = [&](std::size_t i, std::size_t j) {
    const auto height = std::min<std::size_t>(8, Rows - i);
    const auto width = std::min<std::size_t>(8, Cols - j);
    std::uint64_t tile = 0;
    for (std::size_t r = 0; r < height; ++r)
      tile |= std::uint64_t(fragment(word, (i + r) * Cols + j, width)) << (8 * r);
    tile = transpose_tile(tile);
    for (std::size_t c = 0; c < width; ++c)
      put_fragment(out, (j + c) * Rows + i, height, Byte(tile >> (8 * c)));
  };
  // Expose constant fragment offsets for up to four tiles. Keep the code
  // size independent of the dimensions of larger matrices.
  if constexpr (Rows <= 16 && Cols <= 16) {
    block(0, 0);
    if constexpr (Rows > 8) block(8, 0);
    if constexpr (Cols > 8) block(0, 8);
    if constexpr (Rows > 8 && Cols > 8) block(8, 8);
  } else {
    for (std::size_t i = 0; i < Rows; i += 8)
      for (std::size_t j = 0; j < Cols; j += 8) block(i, j);
  }
  return out;
}

// Operate on canonical words. Even complement uses XOR with a width-limited literal.
template<class Op, class Word>
Word word_logic(Word left, const Word& right) {
  if constexpr (std::is_integral_v<Word>) return Op{}(left, right);
  else {
    for (std::size_t i = 0; i < left.size(); ++i) left[i] = Op{}(left[i], right[i]);
    return left;
  }
}

// Check all selector bits before shifting, including those above the host word.
template<class Result, std::size_t Width, class Index>
Result mask_from_index(const Index& index) {
  std::uint64_t lane = 0;
  if constexpr (std::is_integral_v<Index>) lane = index;
  else {
    for (std::size_t i = 8; i < index.size(); ++i) if (index[i]) return {};
    for (std::size_t i = 0; i < 8; ++i) lane |= std::uint64_t(index[i]) << (8 * i);
  }
  if (lane >= Width) return {};
  if constexpr (std::is_integral_v<Result>) return Result(UINT64_C(1) << lane);
  else {
    Result result{};
    result[lane / 8] = Byte(1u << (lane % 8));
    return result;
  }
}

// Only called with a nonempty set. Lane zero is the least significant bit.
inline unsigned first_lane(std::uint64_t live) {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_ctzll(live);
#else
  unsigned lane = 0;
  while (!(live & 1u)) { ++lane; live >>= 1; }
  return lane;
#endif
}

// Visit live lanes exactly once in ascending order. Wide masks have canonical
// padding and the same lane numbering across byte boundaries.
template<class Word, class Step>
void for_active(const Word& mask, Step step) {
  auto visit = [&](std::uint64_t live, std::size_t offset) {
    while (live) {
      step(offset + first_lane(live));
      live &= live - 1;
    }
  };
  if constexpr (std::is_integral_v<Word>) visit(mask, 0);
  else for (std::size_t i = 0; i < mask.size(); ++i) visit(mask[i], 8 * i);
}

// Prefer the suffix, then wrap. Keep the encoded index canonical on an empty set.
template<std::size_t Width, class Index, class Word>
Index circular_index(const Word& live, Index start) {
  if constexpr (Width == 1) return Index(0);
  else if constexpr (std::is_integral_v<Word>) {
    // The checked cursor has at most six bits, including unused encodings.
    const auto suffix = live & (UINT64_MAX << start);
    const auto selected = suffix ? suffix : live;
    return selected ? Index(first_lane(selected)) : Index(0);
  } else {
    for (std::size_t i = start / 8; i < live.size(); ++i) {
      const unsigned suffix = live[i] & (i == start / 8 ? 0xffu << (start % 8) : 0xffu);
      if (suffix) return Index(i * 8 + first_lane(suffix));
    }
    for (std::size_t i = 0; i < live.size(); ++i)
      if (live[i]) return Index(i * 8 + first_lane(live[i]));
    return Index(0);
  }
}

// Addition and subtraction wrap at the declared width, including a partial last byte.
template<std::size_t Width, bool Subtract, class Word>
Word word_sum(Word left, Word right) {
  if constexpr (std::is_integral_v<Word>) {
    const auto a = std::uint64_t(left), b = std::uint64_t(right);
    return Word((Subtract ? a - b : a + b) & (UINT64_MAX >> (64 - Width)));
  } else {
    unsigned carry = Subtract;
    for (std::size_t i = 0; i < left.size(); ++i) {
      const unsigned total = left[i] + (Subtract ? (0xffu ^ right[i]) : right[i]) + carry;
      left[i] = Byte(total);
      carry = total >> 8;
    }
    if constexpr (Width % 8) left.back() &= (1u << (Width % 8)) - 1;
    return left;
  }
}

// Compare wide words starting at the most significant byte.
template<class Word> bool word_ule(const Word& left, const Word& right) {
  if constexpr (std::is_integral_v<Word>) return left <= right;
  else return !std::lexicographical_compare(right.rbegin(), right.rend(), left.rbegin(), left.rend());
}

template<class Word> unsigned word_bit(const Word& word, std::size_t i) {
  if constexpr (std::is_integral_v<Word>) return (word >> i) & 1u;
  else return (word[i / 8] >> (i % 8)) & 1u;
}

// Extend from the declared sign bit, not the sign bit of the storage type.
template<class Result, std::size_t From, std::size_t To, class Word>
Result extend_signed(const Word& x) {
  static_assert(From <= To);
  if constexpr (std::is_integral_v<Result>) {
    const auto sign = UINT64_C(1) << (From - 1);
    return Result(((std::uint64_t(x) ^ sign) - sign) & (UINT64_MAX >> (64 - To)));
  } else {
    Result result{};
    for (std::size_t i = 0; i < To; ++i)
      result[i / 8] |= word_bit(x, std::min(i, From - 1)) << (i % 8);
    return result;
  }
}

// Multiply sign-extended residues modulo 2^(A+B), including a partial high byte.
template<class Result, std::size_t A, std::size_t B, class Left, class Right>
Result product_signed(const Left& left, const Right& right) {
  constexpr auto width = A + B;
  const auto a = extend_signed<Result, A, width>(left);
  const auto b = extend_signed<Result, B, width>(right);
  if constexpr (std::is_integral_v<Result>) {
    return Result((std::uint64_t(a) * b) & (UINT64_MAX >> (64 - width)));
  } else {
    Result result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
      unsigned carry = 0;
      for (std::size_t j = 0; i + j < result.size(); ++j) {
        const unsigned sum = result[i + j] + a[i] * b[j] + carry;
        result[i + j] = Byte(sum);
        carry = sum >> 8;
      }
    }
    if constexpr (width % 8) result.back() &= (1u << (width % 8)) - 1;
    return result;
  }
}

// Writes are disjoint bit ranges of a zeroed packed word. Only boundary bytes
// are shared between adjacent pieces. No source includes host padding bits.
template<std::size_t Width, std::size_t N, class Word>
void pack_piece(Bits<N>& dst, std::size_t offset, const Word& word) {
  const auto start = offset / 8;
  const auto shift = offset % 8;
  for (std::size_t i = 0; i < (Width + 7) / 8; ++i) {
    Byte byte;
    if constexpr (std::is_integral_v<Word>) byte = Byte(word >> (8 * i));
    else byte = word[i];
    dst[start + i] |= Byte(byte << shift);
    if (shift && start + i + 1 < N) dst[start + i + 1] |= byte >> (8 - shift);
  }
}

// Accumulate whole lanes where possible. A spill writes four bytes at once,
// leaving fewer than 32 pending bits before the next lane.
template<class Result, std::size_t Width, class Word, std::size_t Count>
Result pack_lanes(const std::array<Word, Count>& cells) {
  Result result{};
  if constexpr (std::is_integral_v<Result>) {
    for (std::size_t i = 0; i < Count; ++i)
      result |= std::uint64_t(cells[i]) << (Width * i);
  } else if constexpr (head_in_low_byte && Width <= 32) {
    std::uint64_t bits = 0;
    std::size_t pos = 0;
    unsigned live = 0;
    for (auto cell : cells) {
      bits |= std::uint64_t(cell) << live;
      live += Width;
      if (live >= 32) {
        std::memcpy(result.data() + pos, &bits, 4);
        pos += 4;
        bits >>= 32;
        live -= 32;
      }
    }
    if (live) std::memcpy(result.data() + pos, &bits, (live + 7) / 8);
  } else {
    for (std::size_t i = 0; i < Count; ++i) pack_piece<Width>(result, Width * i, cells[i]);
  }
  return result;
}

// Join at the low operand's exact bit width, without copying any host padding.
template<class Result, std::size_t HighWidth, std::size_t LowWidth, class High, class Low>
Result word_concat(const High& high, const Low& low) {
  if constexpr (std::is_integral_v<Result>) return Result((std::uint64_t(high) << LowWidth) | low);
  else {
    Result result{};
    pack_piece<LowWidth>(result, 0, low);
    pack_piece<HighWidth>(result, LowWidth, high);
    return result;
  }
}

// Pass cheap, total arms by value so the host compiler sees a select between ready operands.
template<class T> constexpr T select_scalar(bool test, T yes, T no) {
  return test ? yes : no;
}

// Copy through bytes so the host and native runner need no shared alignment.
template<class T> T load(const Byte* p) {
  static_assert(std::is_trivially_copyable_v<T>);
  T result;
  std::memcpy(&result, p, sizeof result);
  return result;
}
template<class T> void store(Byte* p, const T& value) {
  std::memcpy(p, &value, sizeof value);
}

// Validate the pop before checking append capacity. Both storage forms defer
// payload evaluation until these checks succeed.
template<bool PopHasItem, bool PushHasRoom, std::size_t N>
std::size_t retained_count(std::size_t used, bool pop, bool push) {
  if constexpr (!PopHasItem) {
    if (pop && !used) undefined("cannot read or remove from an empty sequence");
  }
  const auto retained = used - pop;
  if constexpr (!PushHasRoom) {
    if (push && retained == N) undefined("cannot append to a full sequence");
  }
  return retained;
}

// The count occupies eight bytes, followed by fixed-capacity scalar slots.
template<class T, std::size_t N> struct Seq {
  Bits<8> count{};
  std::array<T, N> items{};
  // A literal supplies its live prefix once. The remaining slots are zero.
  static Seq from_prefix(const std::array<T, N>& values, std::uint64_t used) {
    Seq result{};
    result.items = values;
    store(result.count.data(), used);
    return result;
  }
  std::uint64_t size() const { return load<std::uint64_t>(count.data()); }
  T slot(std::size_t i) const { return items[i]; }
  bool full() const { return size() == N; }
  T front() const {
    if (!size()) undefined("cannot read or remove from an empty sequence");
    return items[0];
  }
  Seq tail() const {
    if (!size()) undefined("cannot read or remove from an empty sequence");
    Seq result{};
    copy_tail_into(result, size() - 1);
    store(result.count.data(), size() - 1);
    return result;
  }
  // Apply a conditional tail followed by a conditional append directly to separate next state.
  // A payload may be partial: demand it only after confirming the append has room.
  template<bool PopHasItem, bool PushHasRoom, class Payload>
  void update_into(Seq& next, bool pop, bool push, Payload payload) const {
    const auto retained = retained_count<PopHasItem, PushHasRoom, N>(size(), pop, push);
    if constexpr (head_in_low_byte && std::is_same_v<T, std::uint8_t> && N <= sizeof(std::uint64_t)) {
      std::uint64_t slots = 0;
      std::memcpy(&slots, items.data(), N);
      slots >>= 8 * unsigned(pop);
      // At capacity eight a hold has retained == 8. Its zero write mask
      // leaves every slot intact, and wrapping the offset keeps the shift defined.
      const unsigned shift = 8 * unsigned(retained % sizeof(slots));
      const auto mask = std::uint64_t(push ? 0xff : 0) << shift;
      const auto item = push ? static_cast<T>(payload()) : T{};
      slots = (slots & ~mask) | (std::uint64_t(item) << shift);
      std::memcpy(next.items.data(), &slots, N);
    } else {
      if (pop) {
        copy_tail_into(next, retained);
      } else {
        next.items = items;
      }
      if (push) next.items[retained] = payload();
    }
    store(next.count.data(), retained + push);
  }
  Seq append(T value) const {
    if (full()) undefined("cannot append to a full sequence");
    auto result = *this;
    result.items[size()] = value;
    store(result.count.data(), size() + 1);
    return result;
  }
private:
  // Inactive slots are initialized and unobservable. Copy a fixed tail when it
  // fits in eight bytes so the compiler can use constant-size loads and stores.
  void copy_tail_into(Seq& next, std::size_t retained) const {
    if constexpr (N - 1 <= sizeof(std::uint64_t) / sizeof(T)) {
      std::copy_n(items.begin() + 1, N - 1, next.items.begin());
    } else {
      std::copy_n(items.begin() + 1, retained, next.items.begin());
    }
  }
};

// A single live slot needs only presence and payload, including on simultaneous replacement.
template<class T> struct Seq<T, 1> {
  Byte present{};
  std::array<T, 1> items{};
  static Seq from_prefix(const std::array<T, 1>& values, std::uint64_t used) {
    return {Byte(used), values};
  }
  std::size_t size() const { return present; }
  T slot(std::size_t) const { return items[0]; }
  bool full() const { return present != 0; }
  T front() const {
    if (!present) undefined("cannot read or remove from an empty sequence");
    return items[0];
  }
  Seq tail() const {
    if (!present) undefined("cannot read or remove from an empty sequence");
    return {};
  }
  Seq append(T value) const {
    if (present) undefined("cannot append to a full sequence");
    return {true, {value}};
  }
  template<bool PopHasItem, bool PushHasRoom, class Payload>
  void update_into(Seq& next, bool pop, bool push, Payload payload) const {
    if constexpr (!PopHasItem) {
      if (pop && !present) undefined("cannot read or remove from an empty sequence");
    }
    const bool keep = present && !pop;
    if constexpr (!PushHasRoom) {
      if (push && keep) undefined("cannot append to a full sequence");
    }
    next.items[0] = push ? payload() : items[0];
    next.present = keep || push;
  }
};

// Private FIFO storage for owned ticks. The explicit-state API still uses Seq.
// An empty edit clears the queue. A hold stages the existing head and count.
template<class T, std::size_t N> class Ring {
  std::array<T, N> items{};
  std::size_t head = 0, used = 0;
public:
  struct Edit {
    std::size_t head = 0, used = 0;
    bool push = false;
    T item{};
  };
  explicit Ring(const Seq<T, N>& initial) : items(initial.items), used(initial.size()) {}
  std::size_t size() const { return used; }
  bool full() const { return used == N; }
  T slot(std::size_t i) const { return items[(head + i) % N]; }
  T front() const {
    if (!used) undefined("cannot read or remove from an empty sequence");
    return items[head];
  }
  template<bool PopHasItem, bool PushHasRoom, class Payload>
  void update_into(Edit& next, bool pop, bool push, Payload payload) const {
    const auto retained = retained_count<PopHasItem, PushHasRoom, N>(used, pop, push);
    next.head = (head + pop) % N;
    next.used = retained + push;
    next.push = push;
    if (push) next.item = payload();
  }
  // Even a full replacement must leave the old head readable until all
  // observations and event checks have finished.
  void commit(const Edit& next) noexcept {
    if (next.push) items[(head + used) % N] = next.item;
    head = next.head;
    used = next.used;
  }
};

// Copy only the two live prefixes, in operand order. Their combined capacity is at least two.
template<class T, std::size_t N, std::size_t M>
Seq<T, N + M> concat(const Seq<T, N>& left, const Seq<T, M>& right) {
  Seq<T, N + M> result{};
  const auto n = left.size();
  const auto m = right.size();
  std::copy_n(left.items.begin(), n, result.items.begin());
  std::copy_n(right.items.begin(), m, result.items.begin() + n);
  store(result.count.data(), std::uint64_t(n + m));
  return result;
}

// Replay uses an eight-byte count at every depth, independent of native state layout.
template<class T> void read_field(const Byte* p, T& v) { v = load<T>(p); }
template<class T> void read_field(const Byte* p, Seq<T, 1>& v) {
  v.present = load<std::uint64_t>(p) != 0;
  v.items[0] = load<T>(p + 8);
}
template<class T> void store(Byte* p, const Seq<T, 1>& v) {
  store(p, std::uint64_t(v.present));
  store(p + 8, v.items[0]);
}
}
#endif
