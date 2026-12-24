<!-- Documents the independently selectable Rhodium frontend layers and their authoring semantics. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Rhodium frontend layers

Frontend layers add author-facing notation, types, static information, and
policy over Rhodium's shared core semantics. This document owns the contracts
of those independently selectable layers. It is a reference rather than a
start-to-finish tutorial. Contributors adding or changing a layer should read
[`DEVELOPING.md`](DEVELOPING.md).

## Using this reference

Start with the layer map below, then follow the contract links for the feature
you are using. The surrounding documentation has narrower ownership:

| Need | Owning document |
|---|---|
| Language profiles, circuit generators, elaboration, and host parameters | [Frontend guide](../README.md) |
| Layer implementation, extension machinery, and validation | [Layer contributor guide](DEVELOPING.md) |
| Package boundaries and authoritative direct-dependency inventories | [Rhodium contributor guide](../../DEVELOPING.md) |
| Ready-valid protocols and reusable hardware components | [Standard library](../../std/README.md) |
| Executable feature programs | [Examples](../../../examples/README.md) |

`#lang rhodium` imports the curated layer set, including clocking;
`#lang rhodium/base` programs can import only the layers they need.

### Layer map

| Area | Layer | Contract |
|---|---|---|
| Data and expressions | [`comb.rhm`](comb.rhm) | [Literals, combinational operators, muxes, and typed don't-cares](#literals-and-combinational-expressions) |
| Data and expressions | [`signed.rhm`](signed.rhm) | [Explicit-width signed integers](#signed-integers) |
| Data and expressions | [`expanding-arithmetic.rhm`](expanding-arithmetic.rhm) | [Lossless `+&` and `*&`](#literals-and-combinational-expressions) |
| Data and expressions | [`bool.rhm`](bool.rhm) | [Booleans, masks, reductions, ordering, and optional one-hot values](#boolean-reductions-and-ordering) |
| Data and expressions | [`enum.rhm`](enum.rhm) | [Nominal hardware enums](#hardware-enums) |
| Data and expressions | [`tagged-union.rhm`](tagged-union.rhm) | [Nominal tagged unions](#tagged-unions) |
| Data and expressions | [`one-hot.rhm`](one-hot.rhm) | [Exact one-hot selection](#one-hot-values) |
| Aggregates | [`bundle.rhm`](bundle.rhm) | [Named records and fields](#bundles-and-records) |
| Aggregates | [`vector.rhm`](vector.rhm) | [Fixed-length vectors](#fixed-length-vectors) |
| State and effects | [`wire.rhm`](wire.rhm) | [Internal single-driver wires](#wires) |
| State and effects | [`sequential.rhm`](sequential.rhm) | [Explicit and ambient registers](#registers-and-synchronous-circuits) |
| State and effects | [`memory.rhm`](memory.rhm) | [Asynchronous-read memories](#asynchronous-read-memories) |
| State and effects | [`sync-memory.rhm`](sync-memory.rhm) | [Fixed-port synchronous memories](#synchronous-memories) |
| State and effects | [`assertion.rhm`](assertion.rhm) | [Clocked assertions](#clocked-assertions) |
| State and effects | [`dpi.rhm`](dpi.rhm) | [Clocked DPI](#clocked-dpi) |
| Passive observation | [`statistics.rhm`](statistics.rhm) | [Optional cycle counters](../../statistics/README.md); import explicitly |
| Control and hierarchy | [`conditional.rhm`](conditional.rhm) | [`when`, `switch`, and guarded effects](#conditional-assignment-and-effects) |
| Control and hierarchy | [`hierarchy.rhm`](hierarchy.rhm) | [Instances and child access](#hierarchy) |
| Clock domains | [`sync.rhm`](sync.rhm) | [Ambient clocks and reset derivation](#registers-and-synchronous-circuits) |
| Clock domains | [`clocking.rhm`](clocking.rhm) | [Timing contracts and CDC enforcement](#clocking-environments-and-cdc-enforcement) |
| Interfaces | [`interface.rhm`](interface.rhm) | [Directional protocols and topology](#interfaces-and-topology) |

## Shared extension surface

### Hardware types

Extension libraries can define a scalar descriptor and its hardware annotation
with one declaration:

```rhombus
hardware_type Token(width :: PosInt):
  width: width
  describe: "token<" ++ to_string(width) ++ ">"

fun pass(value :: Token(8)) :~ Token(8):
  value

fun pass_any_width(value :: Token) :~ Token(value.type.width):
  value

circuit TokenPass():
  input source: Token(8)
  output result: Token(8)
  result <== source.pass_any_width()
```

The generated descriptor implements `ScalarDataType` by default and defines
`packed_width()` from the required `width:` clause. The width must be a positive
host integer. An optional single `implements` clause selects an explicit
capability (for example an imported `BitwiseType`); width alone never enables operators.
`describe:` is also required.

The generated descriptor is nominal by declaration. Its parameters form the
default equality key; `type_key:` can instead provide a canonical host value
when parameter objects need semantic rather than identity equality. The bare
type name annotates any member of the nominal family, while `value.type`
projects the concrete descriptor and its original host parameters.
`Hardware.of(type_expression)` remains available when the descriptor itself is
dynamic or generic, but a named extension type should normally expose its own
annotation through `hardware_type`.

### Hardware methods

An ordinary visible function can be called as an import-scoped hardware
extension method. When a hardware dot call is not a built-in or a type-owned
method, `receiver.operation(arguments...)` resolves directly to
`operation(receiver, arguments...)`. Bare dot names remain hardware field
projections. Because the expansion is a direct function call, receiver checks
and dependent result annotations come from the function declaration, and an
extension exists only where its function binding is in lexical scope.
Receiver-owned methods take precedence, followed by built-ins and compatible
receiver-first functions; specialized field providers fall through to that
same common resolution path. The static-information and dispatch machinery is
described in the [layer contributor guide](DEVELOPING.md#static-information-and-hardware-surfaces).

## Clock domains and CDC analysis

### Clocking environments and CDC enforcement

The clocking layer records timing declarations during ordinary elaboration.
Select the clock-analysis target to resolve them and produce findings:

```rhombus
import:
  lib("rhodium/frontend/layers/clocking.rhm") open
  lib("rhodium/analysis/clocking.rhm").clocking_target
  lib("rhodium/compile/program.rhm").compile_program

circuit Top():
  input clock: Clock
  input data: Bits(8)
  synchronous_input(data, clock)

def compiled = compile_program(elaborate(Top()), clocking_target())
def findings = compiled.report.summary
```

`synchronous_input`, `asynchronous_input`, and `unknown_input_timing` attach a
contract to a top data input or aggregate subtree. `identical_clocks`,
`derived_clock`, `asynchronous_clocks`, and `exclusive_clocks` describe pairs
of top `Clock` inputs. Hardware-conditional declarations are rejected during
construction; child-owned declarations and environment conflicts are rejected
by the clock-analysis target. Timing metadata survives portable materialization.

`clocking_target()` reports errors under the conservative policy: static,
exact-clock, and declared-identical inputs are safe; other sampled data requires
recognized crossing evidence. Register reset pins remain inventory-only pending RDC
semantics. Findings are returned in `compiled.report.summary`, readable text in
`compiled.artifacts`, and generic errors/warnings in `compiled.diagnostics`.
The complete report remains available on CDC errors; verification callers check
`compiled.has_errors` before dependent work.

The retained summary also diagnoses distinct verified crossing identities
that later reach one clocked sink through `summary.reconvergences`. These
findings preserve source and hierarchy lineage and produce warning diagnostics
without setting `has_errors` on otherwise clean designs.

The low-level `sync_level_crossing(source, stages)` hook records a stable-level
promise around an ordinary resetless register chain using the certified
ambient `sync_circuit` clock. An explicit destination clock may be supplied as
`sync_level_crossing(source, destination_clock, stages)` outside that ambient
context. Core verification requires `Bits(1)`, at least two direct
destination-clock stages, and no functional fanout from intermediate stages.
Most authors should instantiate
[`../../std/cdc/level.rhdl`](../../std/cdc/level.rhdl) rather than calling the
evidence hook directly.

The [standard CDC library](../../std/README.md#clock-domain-crossings)
defines `Gray(n)` and `sync_gray`. The clocking layer's low-level
`sync_gray_crossing` hook creates two zero-reset destination registers
of the launch register's type and records the sampling chain.
`memory_capture_crossing` ties a guarded read capture to the final stages
of reciprocal pointers. See [`AsyncQueue`](../../../flow/README.md#asynchronous-queue)
for the reset and ownership obligations. Declare `synchronous_input(reset, clock)`
when a top-level synchronous reset is also used as data or handshake gating.

## Data types and expressions

### Literals and combinational expressions

Integer hardware literals always state their width:

```rhombus
def zero = Bits(width)(0)
def one = Bits(width)(1)
```

These are immutable host-side `HardwareLiteral` shadows. They allocate IR only
when consumed by hardware. `Bits(width)` is a reusable type descriptor and
literal constructor, like `Bool` and `Mask(width)`:

```rhombus
def Byte = Bits(8)
def initial_byte = Byte(0xA5)
def named_byte = Byte(0, "initial_byte")
```

Widths must be positive host integers; literal values must be nonnegative host
integers that fit the declared width. The optional second argument names the
constant when it is materialized. Frontend and core `Bits` descriptors compare
with `type_equal` and retain identical packing and arithmetic semantics.

The generic `literal(T, packed_value)` form covers
every bit image of a packable `DataType`, including frontend-defined types,
records, and vectors. Materialization creates a canonical `Bits` constant and,
for non-`Bits` data, an explicit equal-width cast. `Clock`, `Reset`, and other
non-data types are not literal domains.

`dont_care(T)` is the corresponding typed synthesis-freedom source for any
packable `DataType`. It materializes a `Bits(T.packed_width())` core don't-care
and casts it to `T` when needed. It is not a literal, cannot be inspected as a
host packed value, and gives Rhodium no runtime X-propagation semantics. A backend
may expose an X carrier to downstream tools, so use it only where every
synthesized bit choice is legal and do not rely on backend simulation of it.

`hw_decode(selector, input_type, output_type, cases, default_value,
default_care)` is the low-level authoring bridge to the core decode relation.
Its cases use packed integer value/care images. Ordinary designs should prefer
the typed `DecodeGen` standard-library wrapper, which constructs those images
from `Pattern` values.

The standard combinational surface includes modular `+`, `-`, `*`, unsigned `%`, shifts,
and the hardware-only bitwise operators `&`, `|||`, and `^`. Prefix `-`
performs fixed-width two's-complement arithmetic negation on `Bits` and `SInt`
and ordinary numeric negation on host values. Prefix `!` is a width-preserving
hardware inversion for both `Bool` and `Bits`; on host values it retains
Rhombus negation. The three-character OR spelling avoids conflicting with
Rhombus's use of bare `|` for block alternatives. Host bit manipulation remains
available explicitly through `rhombus.bits`. `Bits` arithmetic is unsigned.
Rhombus `&&` and `||` remain host short-circuit operators; hardware conjunction
and disjunction use `&` and `|||`.
`SInt` arithmetic uses a signed interpretation where the operation depends on
it. Both remain fixed-width. Arithmetic and shift operators keep their ordinary
Rhombus meaning on host values; the symbolic bitwise family requires hardware
operands. A hardware value may be shifted by either an unsigned hardware `Bits`
amount or a nonnegative host `Int`; a host amount becomes a minimally wide
constant during elaboration. Negative host amounts are rejected.
Bitwise and shift expressions retain the left operand's authoring surface, so
type-owned indexing and methods remain available on their results. `mux` and
`mux_lookup` likewise retain the selected value surface.

Unsigned remainder accepts equal-width hardware `Bits` operands, or a hardware
`Bits` dividend and a positive host-integer divisor:

```rhombus
def residue = value % divisor
def constant_residue = value % 3
def unchanged = value % (1 << width)
```

The result preserves the dividend width and `%` has multiplication precedence.
A host divisor at or above `2^width` leaves the dividend unchanged; it is never
silently truncated to fit the hardware width. Nonpositive host divisors are
elaboration errors. A hardware zero divisor has an unspecified result: callers
must exclude it or select a defined fallback. Signed, mask, mixed-width, and
host-dividend/hardware-divisor combinations are rejected. With two host integers,
`%` uses Rhombus `rem` semantics, including the dividend's sign for negative values.
Addition still wraps at its declared width *before* a following remainder;
use explicit widening when that carry is required. General `%` does not carry
the range invariant of a bounded circular index or guarantee compare/add hardware.

Expanding arithmetic is explicit:

```rhombus
sum <== a +& b
product <== a *& b
```

For unsigned `Bits`, `+&` widens both operands to
`max(width(a), width(b)) + 1`; `*&` widens them to the sum of their widths.
Signed arithmetic values also support `*&`: both operands are sign-extended to
the summed width, and the result preserves their compatible signed type.
Mixed signed/unsigned multiplication is rejected. Each form then uses the
existing modular core operation. Expanding subtraction and signed expanding
addition remain undefined because their result-width policies are not implied.

The canonical selection form is N-way lookup:

```rhombus
result <== mux_lookup(op, ~default: !a):
  0: a & b
  1: a ||| b
  2: a ^ b
```

Cases may come from a host list. Keys are checked and normalized during
elaboration. Binary `mux(sel, when_true, when_false)` is a `Bool` specialization
of the same core `rtl.mux_lookup`; there is no separate core mux operation.

For an enum selector, omit `~default` to require every declared member exactly
once:

```rhombus
result <== mux_lookup(operation):
  Operation.Add: a + b
  Operation.Xor: a ^ b
  Operation.And: a & b
```

The equivalent host-list form is `mux_lookup(operation, cases)`. Missing,
duplicate, foreign-enum, and undeclared keys are rejected during elaboration.
Coverage uses declared encodings, including sparse and one-hot enums, rather
than enumerating the whole packed bit space. Results must have exactly the same
hardware type. The result retains the first arm's value surface when that arm
is available syntactically. Unused selector encodings have no defined result;
use an explicit default when recovery or reserved-encoding behavior matters.
Non-enum selectors still require `~default`.

Ordered predicate selection uses `priority_mux`:

```rhombus
result <== priority_mux(~default: fallback):
  first_valid: first_value
  second_valid: second_value
```

Cases are considered in source order and the first true hardware `Bool` wins.
The case list must be nonempty and the explicit default is selected when no
condition is true. The equivalent host-list form is
`priority_mux([[condition, value], ...], ~default: fallback)`. Results must
have one common hardware type. The frontend lowers the construct to the
existing `rtl.mux_lookup` representation rather than adding a priority-mux core
operation.

### Boolean, reductions, and ordering

`Bool` is a nominal one-bit frontend `BitwiseType`, not a core special case:

```rhombus
output ready: Bool
ready <== Bool(#true)
equal <== a === b
different <== a =/= b
less <== a < b
active <== state.is_one_of(State.Refill, State.Respond)
encoding_valid <== enum_valid(state)
nonzero <== any(value)
all_set <== all(value)
set_count <== popcount(value)
first_index <== priority_encoder(value)
first_mask <== priority_encoder_oh(value)
```

`Bool(#true)` lowers to a one-bit constant plus an explicit cast. Equality
and inequality work on exactly equal flat types and return `Bool`; `=/=` is
the Boolean complement of `===` and lowers to equality followed by negation.
`value.is_one_of(alternative, ...)` accepts alternatives of the same exact flat
type either variadically or as one host list. It returns whether any alternative
equals the receiver; duplicates do not change the result. Membership in an
empty host list is false. Constant alternatives remain a compact decode relation
for target-specific implementation; dynamic alternatives use typed comparisons.
Membership is receiver-only; there is no parallel free-function form.
`enum_valid(value)` derives the complete runtime membership test from a
hardware enum's declared encodings. This matters at ports and cast boundaries:
the enum type prevents unrelated typed operations, but its physical wire can
still carry an unused packed encoding. The predicate works for sequential,
explicit, and one-hot enums; a non-enum operand is rejected.
`any(value)` and `all(value)` accept any packable hardware
`DataType` or a host list of packable hardware values, reduce the canonical
packed representation, and return `Bool`. Empty host lists use the Boolean
identities: `any([])` is false and `all([])` is true. Nonempty
operands remain explicit any/all core reductions, with list elements kept
separate so each backend can choose its implementation. No zero-width
hardware type is introduced. Method syntax is also supported: `value.any()`
and `value.all()`. The host loop reducers `for any` and `for all` retain their
ordinary Rhombus behavior.
`popcount(value)` counts asserted bits in the same canonical packed
representation. For an `n`-bit representation it returns
`Bits(index_width(n + 1))`; an empty host list returns one-bit zero. Population
count lowers to a balanced tree of capacity-sized additions, keeping
logarithmic depth without widening small subtrees beyond the values they can
represent.
`priority_encoder(value)` returns the index of the lowest asserted bit in the
canonical packed representation, while `priority_encoder_oh(value)` returns a
`MaybeOneHot(n)` containing only that bit. Both use packed zero for an all-zero
operand; `MaybeOneHot.valid` distinguishes absence and `MaybeOneHot.index`
returns the same zero-defaulted binary index. A `Vec`'s logical element zero is
its lowest packed lane, so the same lower-index-first rule applies directly to
vectors.
Host code continues to use `!=`. `<`, `>`, `<=`, and `>=` require equal-width
operands with the same numeric type and return `Bool`. `Bits` uses unsigned
ordering while `SInt` uses signed ordering; the layer derives all forms from
the corresponding core less-than operation.

`Mask(n)` is a nominal `n`-lane set whose every packed encoding is legal.
`Mask(n)(value)` constructs a host-known packed lane set; the value is not a
lane index. Mask intersection, union, symmetric difference, and complement use
`&`, `|||`, `^`, and `!`, and `mask[index]` returns `Bool`. The index can be a
host natural number or a hardware `Bits(k)` value. Host indices must be in
range; hardware indices at or above the lane count return false, using the
entire unsigned index without truncation. For example, `busy[register_index]`
selects a lane directly from a busy mask. Generic reductions,
population count, and priority encoding accept masks through their canonical
packed representation. `Mask` implements `BitwiseType`, but deliberately does
not implement `ArithmeticType`: addition, subtraction, multiplication, and
both shifts are rejected.

`Mask(n).from_index(index, ~valid: enable)` constructs a lane set from a
hardware unsigned `Bits(k)` index. Exactly lane `index` is set when `enable`
is true and `index < n`; otherwise the mask is empty. `valid` must be `Bool`
and defaults to true. The full index is used without truncation, so unused
encodings and wide indices cannot wrap onto a valid lane. The index width is
independent of the mask width, including one-lane and non-power-of-two masks:

```rhombus
def reservation = Mask(17).from_index(destination, ~valid: admitted)
def reserved = reservation[source]
```

The result retains the `Mask` indexing and set-operation surface; it does not
refine to `OneHot` or `MaybeOneHot`. This construction uses ordinary numeric
operations internally and does not enable shifting a mask.

`Mask(n).prefix(count)` selects exactly the lanes `i < count`.
`Mask(n).range(first, end)` selects the half-open interval `first <= i < end`.
Each bound may independently be a host natural number or an unsigned hardware
`Bits(k)` value; hardware bounds need not have the same width. The full bounds
are used without truncation or wrapping. Membership clips to the physical
lanes: a prefix at or above `n` is full, a zero prefix is empty, and reversed,
equal, or wholly out-of-range intervals are empty. Negative host bounds, signed
hardware, Bool, and Mask bounds are rejected.

```rhombus
def active = Mask(8).prefix(count)
def window = Mask(8).range(first, end)
def at_or_above = Mask(8).range(start, 8)
def lane_active = active[index]
```

Both constructors return ordinary Mask values with Bool-valued indexing and
set operations. They add no state, assertions, or permission to shift a Mask;
callers retain any policy requiring bounds to be in range.

Equal-width representation changes remain explicit. `Bits`, `OneHot`, and
`MaybeOneHot` values widen to an unrestricted lane set with `.into(Mask(n))`.
A `Mask` does not safely refine to an exactly-one or optional-one selector;
such a cast is an explicit unchecked representation assertion rather than a
validation operation. See [`../../../examples/rtl/masks.rhdl`](../../../examples/rtl/masks.rhdl).

### Signed integers

`SInt(width)` is a nominal frontend `SignedArithmeticType` with an explicit
positive width. Signed literals accept only the two's-complement range for that
width and retain a canonical packed image:

```rhombus
input(a, b): SInt(8)
output result: SInt(8)

result <== (a + sint(-3, 8)) >> 1
```

Fixed-width `+`, `-`, and `*` wrap modulo `2^width`, just as their packed
two's-complement representations do. `>>` is arithmetic for `SInt`; `<<`
preserves the signed type. Dynamic shift amounts remain unsigned `Bits`;
constant amounts may be nonnegative host `Int` values. Mixed widths and mixed
`Bits`/`SInt` arithmetic are rejected rather than coerced.

`value.sext(target_width)` explicitly sign-extends and preserves the receiver's
signed arithmetic type family (or `Bits` for a `Bits` receiver). An equal target
width returns the original value; a smaller width is rejected.
`strunc(value, target_width)` explicitly retains
the low bits and returns the same signed type at the narrower width. Equal-width
representation changes between `Bits` and `SInt` continue to use `cast` or
`.into`. Signed expanding multiplication uses `*&`; expanding signed addition,
division, remainder, and implicit width inference are not part of this layer.

See [`../../../examples/rtl/signed-integers.rhdl`](../../../examples/rtl/signed-integers.rhdl).

### Hardware enums

```rhombus
hardware_enum Opcode(~width: 4):
  Add = 0
  Sub = 1
  Load = 8
```

Hardware enums are nominal `ScalarDataType`s without arithmetic or bitwise
capability. Automatic encodings use declaration order and the minimum positive
width. Explicit encodings require a stable width, unique names and values, and
all-or-none explicit values.

The same `hardware_enum` is available to pure host modules from
[`support/hardware-enum.rhm`](../../../support/hardware-enum.rhm). Its descriptors
and member constants require no elaboration and retain the same identity when
imported into RTL. Host code can enumerate members, inspect `.packed_value()`,
and use nominal equality or map/set keys. No host-to-hardware enum conversion is
needed. In host code an enum annotation accepts its member constants; in the
Rhodium profile it also accepts live values of that type.

An enum may own multiple hardware methods:

```rhombus
hardware_enum CacheState:
  Invalid
  SharedClean
  SharedDirty
  UniqueClean
  method is_shared(state) :: Bool:
    state.is_one_of(CacheState.SharedClean, CacheState.SharedDirty)
  method is_invalid(state) :: Bool:
    state.is_one_of(CacheState.Invalid)

input state: CacheState
output shared: Bool

shared <== state.is_shared()
```

The first method parameter is the receiver and is omitted at the call site.
The remaining parameters keep their positional or keyword syntax, annotations,
and defaults. Extracting a method (`def check_state = state.is_shared`) binds
the receiver and preserves the same call signature.
Method bodies use ordinary Rhodium operations and return hardware. An optional
result type preserves the exact authoring surface for chained calls; an
unannotated result remains generic `Hardware`. Methods are supported on
automatic, explicit-width, explicit-value, and one-hot enums.
The exact enum authoring surface follows members through typed ports and
wires, explicit or inferred registers, `mux`, parameterized bundle fields,
vector elements, asynchronous memory reads, interface members, child-instance
ports, and explicit `cast` or `.into` representation changes. Generic hardware methods
such as `.into` remain available on the same values.

A declaration can instead make its encoding policy explicit and derive one
selector bit per member:

```rhombus
hardware_enum ResultKind(~encoding: one_hot):
  Arithmetic
  Shift
  Compare
  Xor
  Or
  And

result <== select.mux({
  ResultKind.Arithmetic: arithmetic_result,
  ResultKind.Shift: shift_result,
  ResultKind.Compare: compare_result,
  ResultKind.Xor: xor_result,
  ResultKind.Or: or_result,
  ResultKind.And: and_result
})
```

This produces a six-bit nominal enum with encodings `1`, `2`, `4`, `8`, `16`,
and `32`. It is distinct from both `OneHot(6)` and every other enum declaration,
but its packed representation can directly drive `.mux`. Typed-key map arms
are checked against that nominal enum and must cover each member exactly once. See
[`../../../examples/rtl/one-hot-enum.rhdl`](../../../examples/rtl/one-hot-enum.rhdl).

Each evaluated declaration has distinct nominal identity. Members lower to
`Bits(width)` constants plus casts. Enum-selected `mux_lookup` requires keys
from exactly the selector's enum. Omitting `~default` requires all declared
members exactly once, with unused encodings uncared. An explicit default
supports partial lookups and defined recovery from unused encodings. See
[`../../../examples/rtl/enum-state.rhdl`](../../../examples/rtl/enum-state.rhdl).

Enum definitions also support host-side enumeration:

```rhombus
State.names()  // ["Idle", "Running", "Done"]
State.values() // equivalent to [State.Idle, State.Running, State.Done]
```

Both return immutable host lists in declaration order, not encoding order.
`values()` returns typed member literals and allocates no IR until those
literals are consumed by hardware. It supports automatic, explicitly encoded,
and one-hot enums, and preserves the declared enum's value surface when called
on its definition. Use it to generate complete mux/decode tables or per-member
hardware without maintaining a second member list.

`enum_names(State)` and `enum_values(State)` provide function equivalents,
including for a dynamically obtained enum descriptor such as a union's tag
type. Declared members take precedence over descriptor methods: if an enum
declares `names` or `values`, use the function form to enumerate it.
`enum_members(State)` remains the existing name-list API; the `.members`
property remains schema metadata. Neither enumeration helper includes unused
encodings or changes an enum's nominal identity.

### Tagged unions

Tagged unions are nominal packed `DataType`s whose leading tag uses the same
encoding machinery as hardware enums. Variants may be nullary or carry one
typed payload:

```rhombus
bundle WritePayload():
  address: Bits(8)
  data: Bits(8)

tagged_union Request:
  Idle
  Read(Bits(8))
  Write(WritePayload())

def request = Request.Read(Bits(8)(0x5A))
def read = request.view(Request.Read)
```

`value.tag` returns the union's nominal `tag_type`. `value.is(Variant)` tests
the tag, while `value.view(Variant)` returns a view with `.valid` and, for a
payload variant, a typed `.payload`. The payload is meaningful only when
`.valid` is true. Both `.is(Variant)` and `.view(Variant).valid` return `Bool`,
including when `.is` is extracted as a receiver-bound function. Variants must
belong to the viewed union. Payload constructors require the declared payload type, and nullary variants are
reusable hardware literals.

Automatic tags use declaration order and the minimum positive width. As with
hardware enums, `~width` supports all-or-none explicit encodings and
`~encoding: one_hot` derives one tag bit per variant. The packed union reserves
enough payload bits for its widest variant; shorter payloads are zero-extended
and nullary variants use an all-zero payload image. Nested tagged unions,
bundles, vectors, ports, and state retain the exact union authoring surface.

See [`../../../examples/rtl/tagged-union.rhdl`](../../../examples/rtl/tagged-union.rhdl)
and [`../../../examples/rtl/nested-tagged-union.rhdl`](../../../examples/rtl/nested-tagged-union.rhdl).

### One-hot values

`OneHot(n)` is a structurally sized `ScalarDataType`. Calling the type with a
host index produces the corresponding power-of-two literal. A one-hot encoded
hardware enum provides the same selector contract while retaining named,
nominal members:

```rhombus
def Grant = OneHot(4)
next_grant <== current.mux([
  Grant(1),
  Grant(2),
  Grant(3),
  Grant(0)
])
```

`one_hot(index)` converts a hardware `Bits(n)` index to `OneHot(2^n)`. Inferring
the result width makes the conversion total: every index encoding selects
exactly one lane. Use `one_hot(index).as_bits()` when subsequent mask operations
may produce zero or multiple asserted bits.

One-hot values deliberately do not implement `BitwiseType`, because bitwise
operations do not preserve the exactly-one invariant. Equality, aggregates,
ports, state, and explicit casts work normally. `.mux` lowers exact selectors
to the partial `rtl.onehot_mux` operation. Exactly one selector bit must be set;
zero-hot and multi-hot results are unspecified. This contract needs no default
value and allows the backend to use selector-bit gating and a balanced OR tree.
Structural values use `selector.mux(choices)`. One-hot enums use typed-key map
arms so member-to-lane mappings stay explicit and independent of call order.

`MaybeOneHot(n)` is the compact optional counterpart: zero represents no
selection and every present value has exactly one asserted bit. Calling the
type without an argument constructs absence; calling it with a host index
constructs that lane. Native values support lane indexing, `.valid`, `.index`,
and `.mask(mask)`, where the operand must be an equal-width `Mask`. Masking may
turn a present selection into absence but cannot create a second selected lane.

Because absence does not satisfy the partial exact-one-hot contract,
`selector.mux(choices, ~default: value)` requires an explicit default and is
total for every legal `MaybeOneHot` encoding. Exact and optional selectors
share the `.mux` method name while the selector type and presence of a default
determine the contract. `MaybeOneHot` does not implement
`BitwiseType`; arbitrary bitwise OR could violate its at-most-one invariant.
External ports remain contracts and can still require a formal assumption when
their environment could physically drive a multi-hot encoding.

### Packing and width operations

- `a ++ b` concatenates packable hardware values and places `a` in the
  most-significant bits; chains such as `a ++ b ++ c` retain that ordering.
  Ordinary host strings, lists, maps, and sets keep Rhombus's append behavior.
- `concat(a, b, ...)` is the variadic form and also accepts a host-generated
  list, making it suitable when the operands are constructed programmatically.
- `bits_value[index]` produces `Bits(1)`.
- `value[low..high]` uses a half-open host range; `low..=high` is inclusive.
  Both forms lower to the core's fixed bit-extraction operation.
- `bits_value.zext(target_width)` adds most-significant zeroes and returns
  `Bits`; use `.as_bits()` to expose other packable data first.
- `value.sext(target_width)` replicates the most-significant bit of `Bits` or
  any `SignedArithmeticType`, preserving the receiver's type family.
  `Bits.sext` returns `Bits`; it does not change subsequent arithmetic to signed.
- Both extension methods accept an equal target width as a no-op and reject
  narrowing. Equal-width calls return the original value without emitting an
  operation or renaming it, even when an optional result name is supplied.
- `trunc` retains low bits.
- `value.into(TargetType)` preserves packed width and bit pattern while
  changing the hardware type.
- `value.as_bits()` exposes any packable data value as
  `Bits(value.type.packed_width())`; an existing `Bits` value is unchanged.
- `value.as_vec(ElementType)` splits any packable data representation into a
  `Vec` whose inferred length exactly covers the source width. Element zero
  receives the least-significant element-width chunk, and an existing vector
  of the inferred type is unchanged.

Indices and ranges are host values known during elaboration. Width changes are
always explicit. Width extension is receiver-only; there are no parallel
author-facing `zext(value, width)` or `sext(value, width)` free functions.

## State and clocked effects

### Registers and synchronous circuits

A register reads as its current state and drives as its next state:

```rhombus
reg state(Bits(width), ~clock: clk, ~reset: reset, ~init: zero)
state <== state + one
```

The same rule follows statically selected aggregate paths. Reading
`state.field` or `state[index]` selects current state, while using that path as
the direct target of `<==` selects the corresponding next-state place.
Author-level RTL should always use this direct form. Hardware-selected dynamic
indices are values rather than places; express those updates as a
whole-register drive with `.updated`.

The type can be inferred from `~init` or `~next`. Supplying `~next` drives the
register immediately; another drive is an error. `~init` is an active-high
synchronous reset value, not power-up initialization. Register state may be
any `DataType`. Register keyword options follow ordinary Rhombus calling rules
and may appear in any order; their existing legal combinations are unchanged.

`sync_circuit` supplies real `clock: Clock` and `reset: Reset` inputs plus an
ambient domain. Those ports are present in the core IR and emitted RTL, but
`clock` and `reset` are not source bindings inside the body:

```rhombus
sync_circuit Counter(width):
  output count: Bits(width)
  reg state(~init: Bits(width)(0))
  state <== state + Bits(width)(1)
  count <== state
```

A resetless ambient register uses the clock only. An initializer is never
invented merely because ambient reset exists. Explicit `~clock` and `~reset`
controls are rejected while a sync domain is active; use an ordinary `circuit`
for an explicit clock boundary.

To share port names, directions, and types without elaborating a module, import
`sync_signature` from [port-signature.rhm](../port-signature.rhm). For example:

```rhombus
sync_signature EchoIO(width :: PosInt):
  input payload: Bits(width)
  output echo: Bits(width)

sync_circuit Echo(width :: PosInt) using EchoIO(width):
  echo <== payload
```

`EchoIO(8)` is a detached `ModuleSignature`; its physical inputs start with
`clock` and `reset`. The circuit body gets lexical bindings for the declared
data ports, and its finished boundary must match exactly. A [behavioral
specification](../../formal/README.md#specify-a-parent-without-copying-its-implementation)
binds to the elaborated circuit declaration, which exposes these input names.

`reset_when(condition)` creates a nested domain whose reset is the active
ambient reset OR a readable one-bit data or `Reset` condition. Nested scopes
compose by ORing each added condition:

```rhombus
reset_when(flush):
  reg pending(~init: Bool(#false))
  pending <== next_pending
```

A sync child that needs the derived reset but remains in use after the scoped
expression uses the equivalent instance option:

```rhombus
inst responses(Queue(Response(), 2), ~reset_when: flush)
```

The child's clock remains ambient; `~reset_when` is not an explicit control
override and is valid only for a `sync_circuit` child. When hardware or a
simulation boundary must observe the active reset as data, `reset_active()`
returns it as `Bits(1)` and respects the innermost reset scope. There is no
corresponding clock-value escape hatch.

### Asynchronous-read memories

```rhombus
mem storage(depth, Bits(width))
read_data <== storage[read_address]
storage.write(write_address, write_data,
              ~enable: write_enable, ~clock: clock)
```

Inside a `sync_circuit`, the clock is omitted. Memory depth is a positive
host integer; elements may be any `DataType`; addresses are exactly
`Bits(index_width(depth))`. Reads are asynchronous physical ports. Writes are
independent rising-edge synchronous ports and share one clock per memory.

Initial contents, dynamic out-of-range addresses, read-during-write results,
and simultaneous writes to one address are unspecified. Resets, masks,
initialization, and combined read/write ports are not part of the current
contract.

### Synchronous memories

Synchronous memories are separate circuit-shaped primitives with declared,
fixed ports:

```rhombus
sync_mem storage(depth, Bits(width)):
  read
  write

storage.read.address <== read_address
storage.read.enable <== read_enable
read_data <== storage.read.data

storage.write.address <== write_address
storage.write.data <== write_data
storage.write.enable <== write_enable
```

Alternatively, one shared physical port performs either a read or a write per
cycle:

```rhombus
sync_mem storage(depth, Bits(width)):
  read_write

storage.read_write.address <== address
storage.read_write.enable <== enable
storage.read_write.write <== write
storage.read_write.write_data <== write_data
read_data <== storage.read_write.read_data
```

Write-capable memories can opt into uniform packed-lane masks:

```rhombus
sync_mem storage(depth, Bits(32), ~mask_granularity: 8):
  read_write

storage.read_write.address <== address
storage.read_write.enable <== enable
storage.read_write.write <== write
storage.read_write.write_data <== write_data
storage.read_write.write_mask <== byte_mask
read_data <== storage.read_write.read_data
```

The granularity is a positive host `Int` that divides the packed element
width. The mask is `Bits(packed_width / granularity)` and may select any subset
of the fixed lanes on each write. Separate write ports expose `.mask`; shared
ports expose `.write_mask`. Bit zero controls the least-significant packed
lane. Omitting `~mask_granularity` preserves the unmasked port shape.

The supported shapes are 1R, 1W, 1R1W, and 1RW. A `read_write` declaration
cannot yet be combined with separate `read` or `write` declarations. Port
declarations are not inferred from use, the primitive cannot be indexed, and
the fixed port names cannot be renamed. Address fields are
`Bits(index_width(depth))`, data fields use the element `DataType`, and
`enable` and `write` are `Bits(1)`.

Inside a `sync_circuit`, `sync_mem` uses the ambient clock and rejects
`~clock`. An ordinary `circuit` supplies `~clock: clock` in the declaration. `~clock` and
`~mask_granularity` may appear in either order. An enabled read samples
its address on a rising edge and presents the corresponding data after that
edge. Data while read enable is false is unspecified. The primitive has no
reset or initialization; out-of-range addresses and same-cycle read/write
collisions between separate ports are also unspecified. On an enabled shared
port, `write = 0` reads and `write = 1` writes; `read_data` after a write or
while disabled is unspecified. An all-zero write mask preserves storage but
does not turn a shared write-mode cycle into a read. Port arrays remain outside
this contract.

### Clocked assertions

```rhombus
sync_circuit CheckedQueue():
  input invariant: Bool
  input request: Bits(1)

  assert(invariant, "queue_invariant")
  when request:
    assert(invariant, "request_invariant")
```

An assertion samples a readable one-bit `ScalarDataType` on each rising clock
edge. It is disabled while the active-high reset is asserted. `sync_circuit`
supplies the ambient clock and reset and rejects explicit controls. An ordinary
circuit must supply both `~clock` and `~reset`; supplying only one is an error.
Host Booleans are not hardware conditions.

The optional second positional argument is an ASCII identifier label. The
current form has no formatted message operands or temporal-property syntax.
Inside `when`, an assertion is active only when its effective priority branch
is selected. `elsewhen` guards exclude earlier conditions, `otherwise` covers
the unmatched case, and nested chains combine their guards. The public
assertion form has no `~enable` option.

### Clocked DPI

```rhombus
dpi_import procedure rhodium_trace(value: Bits(8))
dpi_import function rhodium_step(value: Bits(8)) -> result: Bits(8)
dpi_import function rhodium_step_pair(value: Bits(8)) -> (
  out doubled: Bits(8),
  return incremented: Bits(8)
)

rhodium_trace.call(value, ~enable: enable)
dpi_reg step_result = rhodium_step(value, ~enable: enable)
dpi_reg (doubled_result, incremented_result) = rhodium_step_pair(value, ~enable: enable)
```

A procedure is a clocked side effect with no result. A DPI function has one C
return and may place `out` results before it; every input and result must be a
flat hardware type. A single-result function uses one `dpi_reg` binding. A
multi-result function uses parenthesized `dpi_reg` bindings in declaration
order. The bindings are separate hardware values rather than a packed bundle.
Each result is visible state: it holds while disabled, has unspecified initial
value, and has no reset. A `sync_circuit` supplies the ambient clock and
rejects `~clock`, while ordinary circuits pass it explicitly. `dpi_reg` accepts
`~clock` and `~enable` in either order. There is no unclocked DPI form,
`inout`, or `ref` support.

## Control and structural composition

### Conditional assignment and effects

`when` accepts only a readable one-bit `ScalarDataType`. Host values are rejected:

```rhombus
when load:
  state <== data_in
elsewhen clear:
  state <== zero
otherwise:
  state <== fallback
```

The first true branch wins. Nested chains lower each destination to priority
mux lookups plus one final drive. Register-next destinations may omit
`otherwise` and implicitly hold current state. Outputs, wires, and instance
inputs require exhaustive assignment.

`switch` selects unordered, unique exact keys from one hardware selector:

```rhombus
switch state:
  case State.Idle:
    state <== State.Running
  case State.Running:
    state <== State.Done
  otherwise:
    state <== State.Idle
```

Bits selectors use nonnegative host `Int` keys. Typed mux-key selectors such as
hardware enums and `OneHot` require keys from that selector's own type. Case
order carries no priority, fallthrough is unsupported, and keys must be unique
and fit the selector width. Each assigned destination lowers directly to one
`rtl.mux_lookup`. As with `when`, outputs, wires, and instance inputs require
`otherwise`, while register-next destinations may omit it and hold.

Conditional memory writes are effects rather than place assignments. Branch
guards combine with explicit local enables, and corresponding write positions
across mutually exclusive branches share one physical port with muxed address
and data. Independent chains remain independent ports.

Assertions participate in conditional-body lowering: each assertion receives
the effective priority or exact-match branch as a derived activation guard.
Clocked DPI calls and DPI result registers do not participate; put those effects
outside `when` or `switch` and pass the hardware condition through `~enable`.

A destination may appear once per branch, and separate chains do not implement
last-connect semantics. Primitive register reset remains expressed through
`~reset` and `~init`.

### Hierarchy

Equivalent circuit calls reuse one elaboration-local module specialization, so
instances can call a generator directly:

```rhombus
inst u0(Adder(8))
inst u1(Adder(8))
```

Different stable parameters create distinct definitions. Binding the result
once remains valid but is not required for reuse.

An `inst` binding supplies a suggested name; collisions receive deterministic
suffixes. Child inputs are places, child outputs are values, and all
communication uses ports. Collect generated children in a host list with
`List.of(InstancePorts)` to check every element and retain indexed port access:

```rhombus
def adders :: List.of(InstancePorts) = for List (_ in 0..n):
  inst adder(FullAdder())
adders[0].a <== A[0].into(Bool)
```

A marked sync child instantiated inside a sync parent receives the ambient
clock and reset. Ordinary children never participate implicitly. Outside a
sync parent, both signals must be supplied explicitly.

### Bundles and records

The bundle layer gives concise declarations and fields over core structural
records:

```rhombus
bundle Pair(T):
  left: T
  right: T

def swapped = Pair(Bits(8)):
  left: source.right
  right: source.left

result.left <== source.right
result.right <== source.left
```

A bundle may also own multiple hardware methods:

```rhombus
bundle CacheEnvelope():
  state: CacheState
  valid: Bool
  method is_shared(envelope) :: Bool:
    envelope.valid & envelope.state.is_shared()
  method state_value(envelope) :: CacheState:
    envelope.state

shared <== envelope.is_shared()
state_shared <== envelope.state_value().is_shared()
```

The receiver is omitted at the call site, just as for enum methods. Exact
bundle methods follow values through typed ports, literals, wires, explicit
and inferred registers, `mux`, vectors, memories, and child-instance ports. A
typed method result retains enum or bundle methods for further dot calls.
Field and method names share one dot namespace and must be distinct.
Declared fields still take precedence over generic operations with the same
name, such as a record field named `lookup`.

Both fixed and parameterized bundle methods accept positional and keyword
arguments, including defaults. Extracting a method with `def f = value.method_name`
preserves the same call signature as calling it directly.

Parameterized methods use the receiver's concrete specialization. Parameters
are in scope in the body, argument annotations/defaults, and result annotation:

```rhombus
bundle Counter(width :: PosInt):
  value: Bits(width)

  method plus(counter, other :: Bits(width), ~bias: bias :: Nat = 0) :: Bits(width):
    counter.value + other + Bits(width)(bias)

def add = counter.plus
result <== add(increment, ~bias: 1)
```

Extraction captures the receiver once; positional and keyword arguments keep
their declared checks and defaults. Host conditionals can select fields that
exist only in a particular specialization. A type parameter can itself be used
as an argument or result annotation (`:: T`). Chained calls retain the result
surface known at the call site; they cannot recover a nominal surface already
erased by a generic host annotation. Method binding checks declaration identity,
even when another bundle has the same structural hardware layout.

Methods can also return a specialization selected by an explicit type argument.
For an authored retagging method, `request.with_tag(NewTag, tag)` retains the new
tag's field and method surface, including after extracting
`def retag = request.with_tag`.
Runtime annotations still check the supplied tag and the complete result type.

Calling the declared name with its parameters and no field block produces a
`RecordType`; attaching a field block constructs a value of that type. Fields
are named, order-independent, and must be supplied exactly once with matching
hardware types. The bare type family remains an ordinary host value, so it can
be passed to a function and called later. The declaration also supplies a
preferred emitted type name without changing structural type equality. When
multiple concrete specializations request that name, the backend retains the
first and adds numeric suffixes to the rest.

A bundle can conditionally include one or more fields using a host `if` group:

```rhombus
bundle TaggedPayload(T, include_tag):
  payload: T
  if include_tag:
    tag: Bits(4)
```

The condition is evaluated during elaboration and must produce a host
`Boolean`; a hardware `Bool` is rejected. `TaggedPayload(Bits(8), #false)` is
an eight-bit record containing only `payload`, while the `#true`
specialization is a twelve-bit record that also requires `tag`. An absent
field is not evaluated, consumes no width, cannot be projected, and must not be
supplied during construction. Remaining fields retain source order, duplicate
realized names are rejected, and every concrete specialization must contain at
least one field. Structural equality continues to compare the resulting
record fields rather than the conditions that produced them.

Complete field-wise drives canonicalize to nested record construction and one
whole-record drive. Partial assignment and mixing whole with field-wise drives
are errors. When every field of a named bundle construction is a
`HardwareLiteral`, the form creates a reusable recursive `RecordLiteral`;
otherwise it creates runtime `rtl.record_create` hardware. The lower-level
`record(type_value): fields` form remains available when the `RecordType` is a
dynamically computed host value instead of a directly named bundle family.

Use named `.updated` arguments for immutable field replacement:

```rhombus
def relocated = request.updated(~address: new_address)
def resized = request.updated(~address: new_address, ~size: new_size)
def nested = envelope.updated(~payload: envelope.payload.updated(~data: new_data))
```

An update constructs a new hardware value during elaboration; it neither drives
nor mutates the receiver. It preserves the concrete record/bundle descriptor,
specialization arguments, and field and method surface. Omitted fields retain
their values, including any conditional fields present in that specialization.
Names must identify present fields, each name may appear only once, and values
must match the declared hardware types without implicit casts. An empty
`.updated()` copies the value. Nested replacement is explicit, as above.
Record updates take only named arguments; vector updates retain the positional
`.updated(selector, replacement)` form below.

### Fixed-length vectors

`Vec(n, T)` constructs the public structural `VectorType` descriptor, while
`vec(...)` layers concise construction over it. Literal-only construction
produces a reusable `VectorLiteral`; live elements produce a runtime vector
value. Element zero occupies the least-significant packed slot.

Static host indexing works for readable values and driveable places. A hardware
`Bits(index_width(n))` index may read a `Vec(n, T)` with ordinary brackets; an
out-of-range encoding is undefined and makes the result unconstrained.
Complete element-wise drives canonicalize to one vector construction and whole
drive. Total dynamic read and functional replacement remain explicit:

```rhombus
chosen <== values.lookup(selector, ~default: fallback)
next_value <== current.updated(selector, replacement)
```

Bracket selection lowers to core `rtl.vector_index`. Lookup projects all
elements and builds a mux with its explicit default. `updated` reconstructs the
vector with per-element muxes, and an out-of-range selector leaves the original
vector unchanged.

A direct `Reg<Vec(n, T)>` is the one dynamically assignable exception:

```rhombus
state[selector] <== replacement
```

Repeated assignments describe independent write ports without tuple syntax:

```rhombus
when write_enable_0:
  state[address_0] <== data_0
when write_enable_1:
  state[address_1] <== data_1
```

All writes to one register lower together to core `rtl.vector_write_set` and
one whole next-state driver. Writes in mutually exclusive branches share a
port; writes in independent conditionals remain independent ports. Enabled
indices must be in range and pairwise distinct. A collision has undefined
behavior and no port priority, allowing symmetric decode and merge logic.
Multiple total functional replacements may still be composed explicitly with
chained `updated` calls. Dynamically selected ordinary vector places remain
read-only.

#### Fixed-vector collections

A collection callback builds hardware during elaboration. Every fixed lane
participates, even when a hardware condition will discard its result.
The examples below use the standard profile. In a custom profile import
`vector.rhm` for construction, mapping and reductions, and `bool.rhm` for
masks, queries, conditional replacement and transposition.

```rhombus
def Word = Bits(8)
def words = Vec(4, Word).tabulate(i => Word(i + 1))
def zeros = vec.fill(4, Word(0))
def requests = Mask(4).tabulate(i => ingress[i].valid)
def offsets = entries.map(entry => entry.offset)
def vacant = entries.where(entry => !entry.valid)
def winner = vacant.argmin(i => offsets[i])
```

`Vec(n, T).fill(value)` evaluates the value once. `Vec(n, T).tabulate(build)`
calls `build` with host indices from zero through `n - 1`. The inferred forms
`vec.fill(n, value)` and `vec.tabulate(n, build)` derive the element type.
All lanes must have the same hardware type. Literal-only construction works
outside a circuit, including `Mask(n).tabulate(build)` with hardware `Bool`
literals. Lane zero always occupies the low end.

| Operation on `v: Vec(n, T)` | Hardware or elaboration result |
|---|---|
| `v.enumerate()` | Host list of `[index, lane]` pairs in ascending order |
| `v.map(f)`, `v.map_indexed(f)` | Uniform vector of `f(lane)` or `f(index, lane)` |
| `v.zip_with(w, f)` | Pointwise `f(left, right)` for equal lengths. Lane types may differ |
| `v.where(p)` | `Mask(n)` of matching lanes at their original positions |
| `v.any(p)`, `v.all(p)` | Boolean reductions of one predicate per lane. Without a predicate these reduce all packed bits |
| `v.contains(value)` | Any lane equal to the given scalar using the same type rules as `===` |
| `v.count(p)` | Balanced population count of the predicates in `Bits(index_width(n + 1))` |
| `v.find(p, ~default: fallback)` | Priority mux choosing the lowest matching lane or the same-typed fallback |
| `v.update_where(p, f)` | Each matching lane becomes `f(lane)`. All reads use the original vector |
| `v.fold(init, f)` | Ordered `f(accumulator, lane)` from low to high, retaining the initial type |
| `v.reduce_tree(f)` | Balanced adjacent pairs with an odd tail carried forward, retaining the lane type |
| `v.transpose()` | Swap the axes of a rectangular `Vec(n, Vec(m, T))` or `Vec(n, Mask(m))`, preserving the row representation |

Predicates return hardware `Bool`. Use an ordinary function for multi-argument
operations, for example `v.zip_with(w, fun (x, y): x + y)`. The unary arrow
form binds the lane with its known field and method information. When using
an ordinary function, annotate bundle arguments that need their methods.

`v.argmin(key)` ranks elements, while `mask.argmin(key)` ranks host indices
and considers only enabled lanes. Both build a balanced comparison tree over
equal-width unsigned `Bits` keys. Ties favor the lowest index. The result
exposes `.valid` and `.index`. An empty mask yields false and index zero.
Use `priority_encoder_oh` for simple lowest-lane priority.

### Wires

`wire temporary: T` creates an internal single-driver connection. Its value is
readable before its one driver is declared, so wiring order does not impose
dataflow order. Verification still requires one complete effective driver.
Aggregates may be assembled leaf by leaf;
all leaves must be driven, and whole and projected drive modes cannot mix.
Conditional assignment may synthesize one exhaustive priority driver.

Core retains `rtl.wire` for inspection. CIRCT lowering aliases the read value
to its driver, so a SystemVerilog wire is not necessarily emitted.

## Interfaces and topology

### Declaring and connecting interfaces

Interfaces are frontend protocol descriptors over directional record ports,
not core `DataType`s:

```rhombus
interface ingress(Decoupled(T), ~role: consumer)
interface egress(Decoupled(T), ~role: producer)
egress <=> ingress
```

Each root direction becomes one record-typed core port. `<=>` atomically
connects exact flows or compatible provider-to-peer contracts; operand order
is irrelevant. Individual fields remain accessible, and frontend metadata
reconstructs endpoints through instances without guessing from port names.

### Detached interface declarations

`InterfaceDeclaration(name, type, role, ~count: count)` describes a grouped
boundary independently of a module body. Omit `~count` for a scalar endpoint;
a positive count describes an array, including a singleton array. Nested
interfaces come from the supplied nominal `InterfaceType`.

```rhombus
import lib("flow/main.rhdl") open

circuit Pass():
  interface ingress(Decoupled(Bits(8)), ~role: consumer)
  interface egress(Decoupled(Bits(8)), ~role: producer)
  ingress |> egress

def boundaries = [InterfaceDeclaration("ingress", Decoupled(Bits(8)), "consumer"),
                  InterfaceDeclaration("egress", Decoupled(Bits(8)), "producer")]
def signature = interface_signature(boundaries)
def reference = CircuitReference(CircuitIdentity("Pass"), signature,
                                 fun (): Pass(), ~declarations: boundaries)
```

`interface_signature` constructs the corresponding core `ModuleSignature`.
Optional `~inputs` and `~outputs` lists of `PortSignature` prepend ordinary
ports, allowing scalar signals or explicit clock/reset ports alongside groups.
Each declaration exposes flat `input_ports()` and `output_ports()` lists.
Directions use the same `<name>_in`/`<name>_out` mapping as ordinary interface
syntax; arrays use `<name>_<index>_in`/`<name>_<index>_out`. Nested interfaces
remain fields in those direction records. This API does not introduce port
aliases or infer protocols from physical port names.

Reference construction checks port direction/type compatibility, member-name
collisions, and overlapping declarations. Connections use existing nominal
compatibility and role checks immediately. When an ordinary reference is
realized, its actual interface metadata must
match the declaration's specialization, role, physical bindings, and array
membership/order. Equal wire widths alone do not satisfy this check. Failed
validation is an error, with no fallback to guessed interfaces.

Declarations contain no module, value, place, or instance objects. Recipes
retain their existing [elaboration lifetime](../README.md#circuits-and-elaboration).
Register-state references use the explicit [single-clock contract](../README.md#circuits-and-elaboration). Contributor ownership and
validation live in [DEVELOPING.md](DEVELOPING.md).

### Read-only observations

Interfaces describe connectivity and do not carry monitor factories or
instrumentation policy. `endpoint.observe()` explicitly creates a read-only view
containing fields from both directions, so ordinary library functions can
correlate a forward `valid` with a backward `ready`:

```rhombus
interface Stream(T):
  role producer
  role consumer
  producer -> consumer:
    valid: Bool
    bits: T
  consumer -> producer:
    ready: Bool

fun monitor_stream(link :: Observation):
  assert(!(link.ready & !link.valid), "ready_requires_valid")

sync_circuit Producer():
  interface stream(Stream(Bits(8)), ~role: producer)
  stream.valid <== false
  stream.bits <== 0
  monitor_stream(stream.observe())
```

The observation capability prevents instrumentation from becoming another
driver. Protocol packages can offer several independent monitor functions, and
an implementation or verification wrapper chooses which ones to elaborate at a
specific endpoint. A monitor that uses `assert`, registers, or other ambient
sequential operations must be called in a `sync_circuit`.

### Identity and connection compatibility

Each root interface declaration has a stable nominal identity. By default,
repeated calls to one parameterized declaration compare that identity plus
their realized member structure; independently declared same-named interfaces
remain distinct. A declaration with a custom connection rule also preserves
its arguments as part of exact-specialization matching. `Endpoint.of(protocol)`
checks one exact nominal specialization.
`Endpoint.supports(protocol)` accepts that protocol, a transitive refinement,
or a declared supported contract while retaining endpoint static information.
Ordinary libraries can apply the same nominal relation to type descriptors
with `interface_type_supports(type, protocol)`; interface display names are not
part of either check.

A parameterized root interface may explicitly define a directional connection
rule after its provider declaration:

```rhombus
interface CapacityLink(capacity, width):
  role producer
  role consumer
  provider producer
  connection_compatible producer (provided, required):
    provided[0] >= required[0]

  producer -> consumer:
    payload: Bits(width)
```

`provided` and `required` are Lists containing the corresponding declaration
arguments. The provider-owned predicate runs at elaboration time, must return a
host `Boolean`, and is directional; `<=>` operand order does not affect which
specialization is provided. The predicate governs every connection, including
two endpoints with equal arguments. `Endpoint.supports(protocol)` uses the
rule, while `Endpoint.of(protocol)` remains exact. A rule applies only within
one nominal interface family. It may relax semantic parameter compatibility,
but member names, directions, and recursively realized hardware types must
still match exactly. Width conversion or field translation therefore requires
an explicit adapter. Nested interface members and endpoint arrays apply the
same rule recursively.

The first declared role is the compatibility provider by default. A root
interface whose provider is the other role declares it explicitly after its
roles, for example `provider sender`. Endpoint provenance records whether the
connected component is a module peer or an instance, so compatible connection
does not infer orientation from the presence of a particular member.

### Forwarding, refinement, and nesting

Bulk connection also forwards one endpoint through a hierarchy boundary when
the boundary and child endpoint have the same declared role, complementary
represented roles, and the same nominal interface family. Forwarding requires
the same specialization and recursively wires its complete shape; it does not
apply the peer compatibility predicate or permit specialization relaxation.
Different nominal contracts continue to use their declared refinement or
support compatibility. The ordinary `outer <=> child.port` spelling therefore
works for interfaces with custom connection policies as well as structurally
exact interfaces without them.

An interface can declare one nominal parent with `refines` and additional,
role-specific, structurally checked contracts such as
`supports producer: Decoupled(T)`. The support role must be the interface's
provider role. Parenthesized `<=>` forms
merge a parent endpoint with its refinement delta or split a richer source
into parent and delta destinations. The frontend checks the parent, complete
field set, types, and directions.

Interface members may themselves be interfaces. Composition, field access,
bulk connection, and instance reconstruction work recursively. Nested
directions lower to nested `RecordType` fields and then CIRCT `hw.struct`
without core or backend interface cases.

### Endpoint arrays

Declared endpoint arrays bulk-connect directly. Use an ordinary host `Array`
to group individual endpoints on either side:

```rhombus
egress <=> Array(first_ingress, second_ingress)
```

The arrays must have the same length. Each pair receives the ordinary
protocol, type, and direction checks. Extra positional or named bindings on
the right of `<=>` are for scalar interface refinement merge and split only.

### Links, transforms, and pipelines

A configured transform may name its implementation instance. Materialization
remaps that link and its trace controls to the copied design, then rechecks
interface contracts. A child-bound `interface_trace_queue(instance, ~name: ...)`
resolves storage owned by that child; missing storage remains an error.

`interface_link(protocol)` creates a local pair of complementary endpoint
views over forward-readable, exactly-one-driver wires. An `InterfaceHandle`
owns a left endpoint shape and a right endpoint shape. Endpoint shapes are an
`Endpoint` or recursively matching `Array`s of endpoints.

`interface_transform(input_links, output_links)` adopts already-wired local
links as one generic transform. Its input can be one link or an array-shaped
product of links, and its output can independently be one link or an array.
The transform exposes input links' left sides and output links' right sides,
supporting 1-to-1 protocol conversion as well as N-to-M topology without
adding a protocol concept to core IR. Protocol libraries implement the wiring
between the internal link ends before constructing the transform.

`interface_link` returns a `Handle`, so its result exposes `.left` and `.right`
without a caller-side annotation. A `Handle` exposes those sides as endpoint
shapes: either one `Endpoint` or a recursively matching endpoint `Array`.
Static information preserves field access on scalar sides and indexing on
array sides. This supports named local links such as `Valid(T)` sidebands:
drive the fields on `.left` and read the corresponding fields on `.right`
without materializing a circuit instance.

Preserve that information at host collection boundaries too: use
`List.of(Handle)` or `Array.later_of(Handle)` for generated link collections, and
`List.of(Endpoint)` or `Array.later_of(Endpoint)` for generated scalar endpoints.
Typed collections retain element field access through indexing and iteration;
an ordinary unannotated `for List` result does not promise that surface.
Conservative topology results also preserve endpoint method dispatch, including
receiver-first methods such as `.fire()` and the `.observe()` view operation.

- `endpoint |> handle` connects the endpoint to the left end and returns the
  right end while preserving endpoint-shape static information.
- `endpoint |> endpoint` connects the source to the terminal endpoint and
  returns `#void`, allowing a complete topology to remain one pipeline.
- `first_handle |> second_handle` connects their adjacent ends and returns a
  handle owning the two outside ends.
- `handle |> endpoint` performs the same partial termination and returns its
  `InterfaceSink`, so a detached topology can be assembled from right to left.
- `endpoint |> sink` completes the topology and returns `#void`; an earlier
  `handle |> sink` retains that handle's left end in a new sink.
- `parallel_handles(Array(...))` creates one array-shaped handle or sink from
  a homogeneous collection. Handles and sinks cannot be mixed.

Handles and sinks are interface-generic: they contain no ready-valid policy,
buffering, or new core IR. They are linear host objects because consuming one
twice would attempt to drive an interface destination twice. `<=>` between
concrete endpoint shapes performs the hardware wiring effect and returns
`#void`; piping a handle into an endpoint performs partial termination and
returns a sink.

Configured standard flow stages use the interface topology static-information
key through `InterfaceTransformResult` to select a dependent result. A known
endpoint or endpoint array exposes the connected transform's exact result
shape, a handle remains a handle, and a generic expression receives a
conservative topology annotation that permits endpoint fields, array indexing,
and handle-side access until elaboration chooses the concrete shape. This is
frontend information only; it creates no protocol-specific runtime graph or
core IR type.

Inspection consumers can require explicit transaction-flow semantics through
`InterfaceTraceModel`. Its routes map top-level transform input indices to
possible output indices independently of the transform's display `kind`.
`describe_interface_event` additionally records a labeled one-to-one event
checkpoint. These records are nonsemantic module metadata: they do not modify
hardware, verification, or backend lowering. A compiler analysis must reject an
unmodeled transform instead of inferring routes from its label.

The same model can be owned by a module or by an inline connection adapter:

```rhombus
// Inside the module that implements the storage:
describe_interface_elastic_stages(advances, valids, ~name: "data")
describe_interface_contract(ingress, egress, "data", ~trace_model: interface_trace_elastic(~name: "data"))

// Inside an adapter that implements its own wiring/storage:
describe_interface_transform(handle, "my-stage", ~trace_model: model)

// A configured adapter around an already-described child delegates:
describe_interface_transform(InterfaceHandle(stage.ingress, stage.egress), "my-stage", {}, stage)
```

`describe_interface_contract` binds a nonempty, module-local name to a relation
between input and output endpoints (or endpoint arrays). Endpoints may be module
ports, immediate-child ports, or local link endpoints. It adds metadata-only
attachment views, not functional connections or storage. Optional `~kind`
selects a display label, not semantics. Contracts describe only the missing
relationship between their endpoints, not the containing module.
Control declarations and their model builders accept `~name` (default `"data"`)
so independent storage/selection regions can coexist. Omit the model builder's
instance argument for local controls; pass an immediate child instance only
when an adapter owns the contract for an otherwise undescribed implementation.

`describe_interface_observation(channel, events)` describes a passive side
output that copies each transfer on a flat channel. Supply the produced event
endpoint after wiring its valid and payload. The original receiver still owns
readiness. Topology extraction models the copy as a synchronous fork with one
functional continuation and one observer, so each can be traced independently.

A transform with an implementation and no model delegates through that child's
actual topology, including internal checkpoints. It must expose the child's
interface endpoints. Direct instances use the same contracts automatically.
There is no override precedence: duplicate regions, competing implementation
descriptions, and summaries over already-contracted children are errors.
Contracts compose with upstream/downstream Flow and unrelated traced regions.
Extraction rejects a contract whose input is already consumed or whose output
is already produced by another transform/checkpoint through interface wiring
and hierarchy forwarding. Adjacent contracts may share an output-to-input
attachment; two contracts cannot claim the same input or output ownership.
Opaque state still needs explicit semantics; arbitrary payload dataflow is not
evidence of a transaction relationship.

For example, a retrying engine can declare only its retained relationship and
leave request construction visible to normal Flow traversal:

```rhombus
describe_interface_retained_storage(command.fire(), completion.fire(), control.active)
describe_interface_contract(command, control.attempt, "transaction-attempts", ~trace_model: interface_trace_retained())
control.attempt |> map_flow(attempt => make_request(attempt)) |> requests
```

Event observations use `~fields: [event_field("pc", value), ...]` with unique
ASCII names and local scalar values; `cycle`, `sequence`, `ancestry_unknown`, and
`duration_cycles` are reserved for built-in event arguments. `event_field` infers Bool/SInt/bitvector
encoding and accepts `~format` overrides. Named fields and explicit raw
`~payload` are mutually exclusive. See the owning
[capture contract](../../event/README.md#capture-fields) for formats and transport.
The `riscv` format additionally requires `~isa` and `~pc`; the PC reference must
name a same-site hex/unsigned capture of matching XLEN. The layer checks metadata
shape without importing an ISA decoder; disassembly remains host-side export.
The `enum` format derives symbols from the captured hardware enum via shared
variant-schema support. `~label: #true` explicitly selects at most one enum
capture as the exported event name. Revalidate directly constructed field
descriptors against the original enum type; see the linked capture contract.

Static routes alone do not authorize runtime instrumentation. The optional
`InterfaceTraceCombinational` contract certifies zero-storage, non-inventing,
one-to-one transfer; `interface_trace_combinational(~guard: predicate)` retains
the original local one-bit filter or gate predicate.
`interface_trace_fixed_latency(cycles)` constructs an
`InterfaceTraceFixedLatency` contract with a positive, unconditional cycle
delay, one-to-one non-inventing transfers, and synchronous reset flushing.
Its optional `~flush: signal` records a local one-bit synchronous cancellation
control. Flush clears all pipeline stages at the edge and discards simultaneous
input capture; outputs before that edge are unaffected. Surviving transfers
retain their fixed latency. The model's `fixed_latency_flush()` exposes this
control. Declare flushable models inside the implementation; wrappers delegate
through its contract. Flush controls are validated again when attaching a model.
It must not describe stalls, clock enables, or variable latency. Storage and
combinational passthrough contracts require exactly one input and output route.
The trace model's
`latency_cycles()` returns zero for combinational transfer, selection, routing, or atomic replication, the declared delay
for fixed latency, or false for elastic, queue, or uncertified route-only models.

An elastic implementation calls
`describe_interface_elastic_stages(advances, valids)` for each named region, with
equally sized nonempty lists of its actual local one-bit stage-load and
input-valid signals in input-to-output order. The contract promises stage
holding when disabled and synchronous reset flushing. Bind local controls with
`interface_trace_elastic()`, or use `interface_trace_elastic(instance)` for an
adapter-owned contract with that same implementation. `InterfaceTraceElastic` never
infers enables from a stage count or signal name. Its `elastic_stages()` and
`elastic_instance()` model accessors let compiler consumers recover the typed
controls and their owner without treating variable latency as fixed latency.

For a retained transaction owner instead of a consuming FIFO, declare
`describe_interface_retained_storage(capture, release, active, ~name: "data")`
and bind `interface_trace_retained(~name: "data")`, or its optional immediate-child
instance argument. Controls must be local one-bit values. Capture accepts a new
input owner; any number of output transfers may refer to it while active.
Release ends ownership, not an output transfer. Reset flushes ownership.
Simultaneous release/capture replaces the owner after the edge; same-cycle
outputs still refer to the old owner. There is no input-to-output bypass.
Capture while active requires release, and release requires active ownership.
The model exposes `retained_storage()` and `retained_instance()`; latency is unknown.
Use `~outputs: N` (positive, default 1) for one retained input owner serving an
array of N output routes, including routes with different payload types. Each
output can transfer independently or repeatedly while the owner is active;
this is not an atomic fork or an exactly-once broadcast. Declare one contract
over the whole output array, not competing contracts over the same input.
The model requires exactly one input and an ordered route to every output.

For independently allocated owners, declare
`describe_interface_retained_bank(captures, releases, actives, ~grants: grants, ~name: "owners")`
and bind `interface_trace_retained_bank(~name: "owners")` (or pass the immediate
child instance, just like scalar retained storage). The three nonempty lists
have one local one-bit control per entry. Allocation is exclusive for the one
input; entries may release independently and concurrently. `grants` has one
nonempty row per output and one one-bit selection per entry in each row.
Use the functional owner's actual grants, gated for that output, not a
reconstructed priority policy. At most one entry may be selected per output;
different outputs may simultaneously read different entries or the same entry.
Outputs do not consume ownership. Capture after simultaneous release replaces
the old owner, while same-cycle outputs still read the old one. The contract
supports named local relations and immediate-child adapters without rewiring
the functional payload. `retained_bank()` exposes its storage and owner.

For a retained relationship that is not expressible as one input/output Flow
transform, use `describe_interface_trace_edge(parent, child, ~scope: "data")`.
`parent` and `child` must be distinct annotated event output endpoints in the
same module. The named scope must resolve to exactly one local retained-storage
declaration. This adds metadata only: it draws a possible parent-to-child edge
and lets instrumentation carry one retained reference through the declared
capture/release/active lifetime; it does not connect, gate, or otherwise modify
the functional endpoints. A scope has one parent route and may name multiple
child routes. Use `trace_edge` from `flow/event.rhdl` for the common public
surface. Normal Flow ancestry remains compiler-inferred, so explicit edges are
reserved for opaque FSM/register boundaries.

An in-order asynchronous-read queue calls
`describe_interface_queue_storage(depth, enqueue, dequeue, read_address, write_address, stored_valid, bypass)`
for each named region inside its implementation. The positive depth fixes metadata capacity;
addresses are local scalar data of width `index_width(depth)`, and the remaining
controls are local one-bit data. `enqueue` and `dequeue` describe actual storage
operations, excluding empty flow-through transfers. Addresses identify the
pre-edge storage slots; a simultaneous read and write observes the old item.
`stored_valid` means a resident head exists, while `bypass` selects the live
input instead. The contract promises in-order, non-inventing transfers and
synchronous reset flushing of occupancy. `interface_trace_queue()` binds local
controls; its optional instance argument binds an adapter-owned implementation.
The `InterfaceTraceQueue` model exposes
`queue_storage()` and `queue_instance()` accessors. Duplicate declarations,
wrong control widths/ownership, missing declarations, and mismatched instances
are rejected. Consumers observe existing pointers and policy rather than
reconstructing them from names or configuration properties.
For a compacting, retained window, use
`describe_interface_window_storage(depth, enqueue, release_count, count, flush, selected)`
and `interface_trace_window()`. Both accept a region `~name`; the model builder
also accepts an immediate implementation instance, like the queue model.
`enqueue` and `flush` are local one-bit controls; `count` and `release_count`
have `index_width(depth + 1)` bits. `selected` is a nonempty list of local
one-bit predicates for consecutive head slots, no longer than `depth`.

At each edge, release a prefix of `release_count` entries, then append the
accepted input at the remaining occupancy. Flush takes priority over both;
global reset empties storage. Output transfers read pre-edge entries, without
bypass or implicit consumption. Every selected entry contributes its lineage;
unselected entries contribute no edge. At least one occupied entry must be
selected for a transfer. Entries may contribute repeatedly until released,
including multiple occurrences from the same upstream event site. Occupancy,
selection, and release policy remain functional controls, not trace state.
Declare this contract at the boundary that owns both storage control and
assembly selection; it need not change the payload or expose trace ports.

An optional `~append_count: count` uses the same width as occupancy and appends
that many copies of the accepted input's lineage. This models expansion of one
packet into several ordered entries, not independent input transactions. When
enqueue is enabled the count must be positive and fit the remaining space.
Omitting it retains the single-entry append. Release and output selection still
operate on individual entries, and simultaneous output observes old ownership.

The optional `~live: predicate` adds the current input as an independently
selected contributor. The predicate must be local one-bit data. An output may
select retained entries, the live input, or both; live selection does not imply
enqueue and may bypass empty storage. If selected, the input must have valid
lineage for that output transfer. Same-cycle release/replacement still reads
the old retained entries, and flush suppresses both retained and live output
ancestry. Omitting `~live` preserves the no-bypass contract and its capacity.

Other stateful transforms keep route-only models.

A zero-storage selector calls `describe_interface_selection(grants)` per region with
a nonempty ordered list of actual local one-bit input grants. The contract
promises at most one grant, no output offer when no grant is asserted, and
that the output transfer consumes only the selected input. It does not promise
stable selection while stalled. `interface_trace_selection()` binds local
controls, with an optional instance for an adapter-owned implementation, producing `InterfaceTraceSelection`
with one input-to-output route per grant. Grant count must match the flattened
input count, with exactly one output. Its `selection_grants()` and
`selection_instance()` accessors expose controls and ownership to consumers.
Missing or duplicate declarations, incorrect widths, mismatched implementations,
and incomplete route sets are rejected. Instrumentation checks that observed
grants are mutually exclusive rather than treating an overlapping mask as
priority-ordered selection.

`interface_trace_selection(~pending: #true)` additionally certifies that the
grants identify the currently offered payload even without an output transfer.
This enables exact ancestry on stall observations, including after buffering.
It does not promise stability: a Decoupled selector may choose a different
offered input on the next cycle. The default remains transfer-only; do not opt
in when grants become meaningful only on a handshake.

An inline zero-storage router uses `interface_trace_routing(predicates)` with
the actual local one-bit output-selection predicates in output order. The
`InterfaceTraceRouting` contract promises at most one selected output, input
consumption only when that output transfers, and blocking (not discarding) when
none is selected. It does not promise stable selection while stalled. The
model requires exactly one input and one ordered route and predicate per
output; `routing_predicates()` exposes the original controls. Instrumentation
checks mutual exclusion and masks lineage before downstream storage. This
contract is distinct from broadcast: separate child sites are legal only when
their routes prove mutually exclusive choices of a shared routing occurrence.

`interface_trace_atomic_fork(output_count)` constructs an
`InterfaceTraceAtomicFork` contract for zero-storage, one-to-many replication.
Every output transfers exactly once in the same cycle as the input, or no
endpoint transfers. Output offers need not be identical: peer readiness may
gate each output's validity. The model validates one input, the positive
declared output count, and a complete ordered route per output;
`atomic_fork_outputs()` exposes that count. This is an explicit semantic
certification, not a circuit-level proof of arbitrary user implementations.
It must not describe selective forks, dropping, or independently accepted
broadcasts. Compiler consumers may replicate the live parent reference without
new state or reconstructed handshake logic; branch storage uses its own
functional transfer controls.

`describe_interface_broadcast_storage(accept, pending)` declares a one-slot
buffer's actual input-acceptance signal and ordered per-recipient pending bits.
`interface_trace_buffered_broadcast()` binds local controls; its optional
instance binds an adapter-owned implementation as `InterfaceTraceBufferedBroadcast`. The model validates one
input, one ordered route and pending bit per output, local one-bit controls,
and exact implementation binding. `broadcast_storage()` and
`broadcast_instance()` expose the declaration and owner; latency is unknown.
Each accepted item is delivered exactly once to every recipient, independently.
Outputs observe the old resident item when the last recipients complete on the
same edge that accepts a replacement. There is no empty bypass; synchronous
reset flushes pending delivery. This is a trusted adapter contract, not a proof
of arbitrary RTL. The older `interface_trace_broadcast(count)` remains route-only.

`interface_trace_atomic_join(input_count)` constructs an
`InterfaceTraceAtomicJoin` contract for a zero-storage all-input rendezvous.
All inputs transfer exactly when its single output transfers; no input can be
consumed independently. The model validates a positive count and one ordered
route per input. `atomic_join_inputs()` exposes the count and latency is zero.
Compiler consumers combine all contributing lineages, unlike selection, which
chooses one input. This trusted adapter contract does not cover selective joins
or partial consumption. `interface_trace_merge(count)` remains route-only.

`describe_interface_event` accepts explicit local one-bit
`~valid` and optional `~ready` values for the event transfer predicate; `~ready`
requires `~valid`. Clock/reset selection belongs to the instrumenter, not to
interface metadata.

`~parents: [endpoint, ...]` optionally selects earlier local checkpoint outputs
instead of nearest checkpoints. Metadata stores their site indices; event analysis
verifies upstream reachability and infers transport through ordinary Flow contracts.
`describe_interface_event_parents(child, [endpoint, ...])` binds the same selection
after both checkpoints exist, regardless of declaration order. Parent selection
is single-assignment during the declaring module's construction, outside hardware
conditionals; neither form changes wiring. Binding twice, including mixing inline
and late binding, is rejected.
The list must be nonempty and contain distinct annotated local endpoints. See the
[event contract](../../event/README.md#annotate-events) for multi-parent completeness.

`~stalls: #true` additionally requests blocked-offer observations and requires
both `~valid` and `~ready`. It reserves the companion label `<label>.stall` in
the same module-local namespace. This remains metadata on a transparent
checkpoint; [event instrumentation](../../event/README.md#stall-observations)
owns its runtime meaning.

`~residency: "owner"` names a local retained-storage declaration, resolved after
elaboration. A retained bank expands it into `label[0]`, `label[1]`, and so on,
with exclusive admission and independent durations/lineage. A scalar scope
retains the unsuffixed label. Residency cannot be combined with `~stalls`. The
[event residency contract](../../event/README.md#retained-owner-residency)
defines the capture/release checks and duration instrumentation; the interface
layer only records the association.

`describe_interface_event` records a checkpoint, not a lineage cut. The consumer
infers available parents from its inputs. See the
[event contract](../../event/README.md#annotate-events) for naturally parentless
sources and partial ancestry.

### Injection and ejection boundaries

`inject_interface(protocol, ...)` creates an endpoint from ordinary hardware,
and `eject_interface(...)` terminates an endpoint back into ordinary hardware.
Every declared member is supplied by name; `interface_fields(...)` groups the
bindings of a nested interface member. These boundaries derive direction only
from the interface roles and provider declaration. They do not inspect names
such as `valid`, `ready`, `bits`, or `credit`.

The interface layer therefore owns composition, topology, and generic circuit
boundaries. `Valid`, `Decoupled`, `Irrevocable`, and `Credited` are optional
standard-library protocols above it. User libraries can declare unrelated
bidirectional protocols and configured transforms without importing those
standard protocols.

Ready-valid protocols and reusable flow circuits are documented in
[`../../std/README.md`](../../std/README.md). Canonical feature programs live
in [`../../../examples/`](../../../examples/README.md). See
[`DEVELOPING.md`](DEVELOPING.md) to change or add a frontend layer.
