<!-- Documents concrete spec execution, refinement checks, and the optional Rosette RTL equivalence engine. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Rhodium formal engine

The formal engine is an optional, solver-backed consumer of verified public
Rhodium IR. It checks combinational behavior with Rosette
fixed-width bitvectors; it does not participate in elaboration, change Rhodium
semantics, or get imported by `#lang rhodium`.
For the author-facing language and proof-driver API, start with the
[RSPECL guide](../../rspecl/README.md). This guide covers solver setup,
the detailed checking rules, RTL equivalence, and backend limits.
**rspecsim** is the [specification library](spec.rhm)'s concrete execution mode:
it runs a reference model on known inputs and state, without RTL or a solver.
By contrast, [rsim](../backend/README.md) runs the RTL implementation, and
Rosette can execute the same specification symbolically on unknown values.

The [formal examples](../../examples/formal/README.md) show how to
prove a leaf, reuse it at multiple child occurrences, and distinguish
cycle timing from transfer-only guarantees. Each proof applies to one
elaborated specialization, not every parameter value.

This README documents the implemented public contract. The
[formal plan](PLAN.md) sets out Rhodium's direction: executable specifications,
leaf refinement proofs, and parent proofs that use verified child models.
Contributors changing solver semantics, query handling, replay, or coverage
should read [`DEVELOPING.md`](DEVELOPING.md).

## Install and quick start

To simulate in C++, emit a header for a specialized spec with `emit_spec_cpp`. This depth-two FIFO
example writes `FIFO.hpp`:

```rhombus
import:
  lib("rhodium/formal/spec.rhm").emit_spec_cpp
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rhodium/frontend/foundation.rhm").Bits
  lib("flow/shift-queue.rhdl") as rtl
  lib("examples/formal/shift-queue.rspl").ShiftQueue
  lib("racket/file.rkt") as file

def fifo = ShiftQueue(elaborate(rtl.ShiftQueue(Bits(2), 2)).top)
file.#{display-to-file}(emit_spec_cpp(fifo, "FIFO"), "FIFO.hpp", ~exists: #'replace)
```

Compile a driver including this header with a C++17 compiler. A model starts
in the spec’s declared initial state. Each `tick()` samples its typed inputs,
returns pre-edge outputs and events, and commits the next state. If the edge
throws, the model retains its old state and the caller may retry. Use
`tick_outputs()` when a driver consumes only the output pins. It returns
`Outputs` and advances the same edge, including any errors from event guards
or active event payloads. The two calls can be mixed on one model. Leaf and
composed models both execute entirely in the calling C++ process.

```cpp
#include "FIFO.hpp"
#include <cassert>

int main() {
  rspecsim_pFIFO::Model fifo;
  fifo.inputs.pingress_dvalid = true;
  fifo.inputs.pingress_dbits = 2;
  auto push = fifo.tick();
  assert(push.events.paccepted == 2);
  fifo.inputs.pingress_dvalid = false;
  fifo.inputs.pegress_dready = true;
  auto pop = fifo.tick();
  assert(pop.outputs.pegress_dbits == 2 && pop.events.pretired == 2);
}
```

The header encodes names with a leading `p`, preserves ASCII letters and digits,
writes dots as `_d`, and escapes other UTF-8 bytes as `_xHH`. An observation
uses `std::optional` so a present zero or false differs from an absent field.
For replay from a supplied Rhombus state, import `step_spec`. A leaf compiles
on first use with `CXX` (default `c++`). The regression runner can compile
several leaves together and reuse code across independent traces. Replay
requires a C++17 compiler and a host that can load local shared libraries.
Reuse the model across samples to amortize compilation. For a long simulation
loop, use the standalone header to keep state and wiring in C++.

```rhombus
def edge = step_spec(fifo, {"q": [1]},
                     {"reset": #false, "ingress.valid": #true, "ingress.bits": 2, "egress.ready": #true})
// edge.outputs["egress.bits"] == 1
// edge.events == {"retired": 1, "accepted": 2}
// edge.next_state == {"q": [2]}
```

For **symbolic spec checks or RTL equivalence**, install Rosette into the active Racket installation:

```sh
raco pkg install --auto rosette
```

To prove a design from its RTL and spec, run the [QueuePair example](../../examples/formal/queue-pair.rspl)
from the repository root:

```sh
tools/rspecl-prove examples/formal/queue-pair.rhdl QueuePair 2
```

The [generic runner](../../rspecl/runner.rkt) proves the required child
definitions before checking their parent on the actual RTL wiring.
See [reusing child proofs](../../examples/formal/README.md#reuse-the-pair-as-a-verified-child)
for selecting implementations and supplying existing evidence.

Run the focused formal suite. It first probes Rosette and its solver under the
persistent isolated build cache, then runs the Rhodium formal tests:

```sh
moon run rhodium:formal-test
```

Rosette is optional for ordinary host and backend targets. The dedicated
[formal CI pool](../../tools/testing/README.md#formal-checks) runs affected
regressions and checks enrolled designs through the [RSPECL
runner](../../rspecl/README.md#check-every-discovered-goal). When CIRCT and Verilator are also available, run the independent backend
differential check:

```sh
moon run rhodium:formal-differential-test
```

## Author an executable spec

For declaration syntax, lexical bindings, output care, and a runnable leaf,
see [Write and run a leaf](../../rspecl/README.md#write-and-run-a-leaf).
The checking rules below describe how those declarations become evidence.
When supplying concrete samples, an interface input such as `ingress.valid`
has the public key `"ingress.valid"`. Outputs and events are observation
targets, not lexical input bindings.

Inside `transactions:`, a monitor describes which joint event batches are
legal and how each legal batch changes transaction history.
Each sampled event has a Boolean `.present` and typed `.data`. An ordinary
guarantee can relate otherwise independent events:

```rhombus
    sample samples as ev
    let grant = ev.issued.present
    guarantee grant-generation-pair = ev.issued_gen.present === grant
```

A false payload is still a present event. Missing either partner rejects the
edge and holds history; it does not make sampling undefined. A replay and a
proof caller use the same event names. Payload padding never means presence.

Inside `transactions:`, a `refinement:` alongside the monitor describes a
candidate relation to the implementation. At the spec boundary, declare one
`child` per RTL occurrence on the parent's clock and reset. In the refinement,
read an occurrence's public monitor history as `child_name.field`.
For example, `relate q = b.q.concat(a.q)` specifies a downstream-first
history without reading either child's registers.
Pass `prove-transaction` a map from
occurrence names to seals (empty for a register-only leaf). Each child samples
its own driven pins and has independent history, even if two entries use the
same seal. The parent sampler defines its own events: they need not be
forwarded on same-named pins. If they are forwarded, declare `forward_events rob`
after `child rob: ...`. This checks the child's complete event batch on the
same-named parent pins against the batch on its actual occurrence, before assuming
child legality. The parent can still add its own events and state.
The low-level single-seal shorthand requests the same check.
See [two independent marks](../../rspecl/tests/parallel-monitors.rspl) and
[QueuePair](../../examples/formal/README.md#capacity-is-not-readiness) for parallel and series examples.
A declaration containing only a monitor and its refinement is requested with `~transaction_view: #true`; it does not predict cycle outputs.

If the cycle spec is already proved, the spec can declare how each monitor field
relates to its own cycle state. [RegisteredLaneSelector](../../examples/formal/granted-selector.rspl)
includes this relation in `transactions:`.

```rhombus
refinement:
  relate previous = last_word
```

Call `(derive-transaction cycle-proof top RegisteredLaneSelector)` from [rspecl/proof.rkt](../../rspecl/proof.rkt).
Pass the spec constructor, not a field map. The checker proves that reset
establishes the relation and that each legal edge preserves it. On a capture,
`selected` must show the previous word, not that edge's winner. The same form
derives [ShiftQueue](../../examples/formal/shift-queue.rspl) ordering with an
inferred identity projection: both histories consist of the same typed
sequence `q`. Its capacity and element width must match.

Projection expressions, optional care conditions and auxiliary invariants may
use lexical helpers over cycle state, but not current pins. Invariants are
proved, not assumed. Stateful derivation uses a single-clock reset proof; outside its
care condition a sampled output may have any value. The generic issuer uses the
declared monitor and projection for queues as for other blocks. Its seals retain any named input premises
from the certified cycle proof. These predicates concern **physical input pins**,
not event batches. Inspect them with `transaction-input-premises`; until they
are discharged, `transaction-for?` does not authorize unconditional use, and
sampling, stepping or opening an event-only cut directly is rejected.

For a wrapper that preserves one child's entire transaction monitor, declare
the child once and use its name in the transaction refinement.

```rhombus
child queue: ArbiterQueue
transactions:
  events transfers = fifo_events(reset, ingress, egress)
  monitor = fifo_monitor(depth, ingress[0].bits.type.width, transfers)
  refinement:
    forward queue
```

`prove_design` obtains that occurrence's contract recursively or from the
supplied map. It compares the parent and child batches on the same RTL edge
for arbitrary local register values.
Their pins may differ (a closed gate masks valid and ready); the sampled
fields must agree, and the monitor's initial state, guarantees and updates
must be identical. This proves forwarding, not the parent's cycle timing.
Use `child` and a history relation instead when the parent changes the monitor.

A wrapper can retain named assumptions. Before using the wrapper,
a parent must discharge each assumption at its actual input pins.
Only already-admitted sources may justify another child's premise;
circular same-edge justifications are rejected. A projection from an
existing seal retains its premises and cannot recover information
that the source contract discards. See [conditional capture](../../examples/formal/README.md#selectors-and-conditional-capture).

For [temporal safety](../../rspecl/README.md#temporal-safety), derive a
monitor from unconditional cycle evidence. Sampled values, edge predicates
and bounded response deadlines use the same state and guarded updates as
a handwritten monitor. A consumer's private requirement
history need not be part of its public contract. A parent using `supply`
must prove the producer and consumer sample the same events before using
the guarantee. See [stalls and replacement](../../examples/formal/README.md#stalls-and-replacement).

To share behavior independently of any circuit, an ordinary RSPECL function may
return a `monitor:` value. When using `combine_transactions`, both samplers
read the same public ports. Shared events must have the same definition; state and named
guarantees must have distinct owners. One accepted batch updates both histories,
and a rejected batch updates neither. A consumer uses `transaction-step` with
the parent seal and the parent's typed events; no child occurrence name is visible.
See [retirement and logging](../../examples/formal/README.md#retirement-and-logging).

`local` reads only parent registers. `relate` gives each monitor state field an implementation
expression and optional care condition. For example, `relate saved_a = saved_a
when done_a` does not require the unreset payload bank to be zero. Auxiliary
`invariant` predicates must hold after reset and be preserved, too. Pin- and
event-dependent `check` obligations and `cover` feasibility queries cannot
restrict the inductive relation. Neither the hints nor a concrete replay
authorize substitution; only a successful proof does.

`state`, `next`, and ordinary Rhombus helpers work as in the cycle body.
Each named `guarantee` reports a Boolean for the **same pre-edge batch and
history**. The reserved output `allowed` is their conjunction. If any guarantee
fails, its diagnostic remains visible and all history holds; no `next`
expression is evaluated. An accepted batch applies all updates simultaneously.

`sample` selects the stateless pin sampler; `publish` lists the sampler
events exposed by the cycle model. The same sampler reads physical pins
at a proof boundary. Request the unproved passive sampler with
`Contract(top, ~event_view: #true)` or the unproved monitor with
`Contract(top, ~transaction_view: #true)`. Only a successful proof
authorizes substitution.

Use `Bool`, `Bits(width)` or `Seq(element, capacity)` for types. For host
configuration decisions, ordinary `if` runs at construction time. For a
sampled condition, use `mux(test, yes, no)`: a model node is a Rhombus
object, not a host Boolean. Helpers defined in `#lang rspecl` get the spec
operators automatically. A helper in an ordinary `.rhm` module can import
them from [spec-dsl.rhm](spec-dsl.rhm) or use typed IR constructors such
as `bool_and` directly; its host Boolean operators use host truthiness.
`SpecExpr` is a type
annotation for their nodes, not an unchecked constructor.

Packed comparisons, arithmetic, and `mux` infer an integer’s width from the other
packed operand or branch. Use a type descriptor such as `Bits(8)(3)` when the width is ambiguous.
Build sequence expressions with
`q.empty()`, `q.full()`, `q.front()`, `q.tail()`, `q.append(item)`, or `q.concat(other)`. Concatenation preserves
live elements in operand order and adds the two capacities. The predicate `q.at_least(n)`
compares the live count with a static integer from zero through the declared capacity.
`q.any(fun (x): predicate)` searches live elements oldest first. An empty sequence
returns false. A match returns true immediately, so a later undefined predicate
cannot fail that edge. The function builds a Boolean spec expression once and may
capture inputs, state, or an enclosing search's element. For example,
`words.any(fun (w): w[0] === 1)` tests
whether any live word is odd. `q.contains(item)` uses `any` with equality on the
sequence's element type. An empty sequence leaves the item unevaluated.
`q.all(predicate)` returns true for an empty sequence and stops at the first
live element for which the predicate is false.

`q.map(transform)` returns the transformed live elements in oldest-first order,
with the same length and capacity as `q`. For example, `words.map(fun (w): w === one)`
turns a sequence of packed words into a sequence of Boolean tags. The helper
calls the expression builder once per capacity slot. Each edge evaluates the
resulting expressions only for live slots.

`q.updated(~pop: pop, ~push: push, ~item: item)` applies the caller’s
accepted transfers. It tests the push guard, removes the head if pop is set,
and appends the item if push is set. A pop from empty fails. A push requires
room after the pop, and only then evaluates the item. To name a typed initial
constant, write e.g. `state q: Seq(Bits(width), depth) initially [] as cleared`;
using `cleared` in a reset update is explicit. All `next` clauses read the
same old state. Omitted updates hold; two updates to one field are an error.

A combinational or single-clock contract can declare named Boolean input
assumptions. They use current inputs and constants, not history. Multiple
predicates are conjoined. A clocked contract must admit both a reset and
a non-reset sample. rspecsim rejects samples outside the assumed domain.
See the [selector examples](../../examples/formal/README.md#selectors-and-conditional-capture)
for discharging these assumptions along a chain of children.

### Specify a parent without copying its implementation

Bind the spec to the completed top before simulating or solving. A
`spec for rtl.Name` constructor accepts specializations of that circuit
family, not an unrelated circuit with the same ports. Directly declared scalar inputs (including grouped declarations)
and the synchronous circuit’s implicit `reset` are lexical bindings. A clockless
`circuit` has no implicit controls. Directly declared interfaces expose sampled
input members (`ingress.bits`, `ingress[0].valid`) and output observation names
(`egress.valid`, `ingress[0].ready`). Directions and sorts come from the
elaborated interface, not from the spelling of a flattened wire.
Integer and Boolean arguments (including keyword defaults) are available
by their local binding names. Prefix a binding with `_` to keep it private.
Local helpers and imports work as in ordinary Rhombus. Ports generated only
by runtime helpers do not introduce lexical names. Declare an input on the
circuit boundary if the spec needs to reference it by name.

For a synchronous spec, `step_spec` samples one clock edge; clock is not a data
input. For a combinational spec it evaluates one input sample. An observation such
as `observe egress.bits = pending.front() when !reset && valid` supplies the expected
value and its care condition, not a port declaration. Every signature output
must have exactly one correctly typed observation or be explicitly excluded
with `ignore`. A parent cannot rely on an ignored output. Scalar `Bool` and `Bits(n)`
are supported; `Bits(1)` is not `Bool`. Events and abstract state belong to
the spec, not the physical signature. Once constructed, the model steps
without the RTL module.

For a walkthrough of the resulting contracts, see
[arbitration and buffering](../../examples/formal/README.md#arbitration-and-buffering).

Concrete composition accepts ordinary specs. For formal substitution, each
child must have a successful refinement proof for that exact elaborated definition,
sampled port layout, and contract (including initial state and observation
care). A depth-one FIFO result cannot stand in for a depth-two FIFO, even if
their ready/valid interfaces look alike. Two occurrences of one proved
specialization can reuse its result, with independent state. A refinement result
does not survive re-elaboration. It justifies substituting that child, not
assuming that the parent wired it correctly. A supported parent becomes a
verified child only after its own reset, edge, and observation obligations
pass.

## Concrete specification API

`make_spec(inputs, state, initial, outputs, events, updates)` builds an immutable
model. The first two maps declare separate namespaces of string names and
types: `SpecBool()`, `SpecBits(width)`, or `SpecSeq(scalar_type, capacity)`.
Widths and capacities are positive. Values are Booleans, unsigned naturals
that fit their width, and immutable lists of at most the declared capacity.
Cycle state can instead declare `#'arbitrary` for a Boolean or packed seed.
Replace each such marker in `model.initial` with a concrete value before
calling `step_spec`. The native tick driver and concrete regression replay
use zero for these fields. Neither that choice nor a fixed model seed
constrains pre-reset RTL state in a proof.
The optional `~assumptions` map binds names to Boolean input predicates.
When replay raises an exception, `assumption_failure_name(e)` returns the
violated predicate’s name or `#false` for any other error.

Build expressions using `literal`, `input_ref`, `state_ref`, Boolean `bool_not` /
`bool_and`, `bits_equal`, `bits_ule`, `bits_add`, or `bits_sub` for equal-width packed operands,
`bits_concat(high, low)` for a word of their combined width,
`signed_product` for a full-width signed product, `sign_extend` for widening,
deterministic `choose_if`, and `seq_empty`, `seq_full`, `seq_count`, `seq_at_least`, `seq_front`,
`seq_tail`, `seq_append`, `seq_any`, and `seq_contains`. Model construction checks the names and types of
references on both sides of conditionals, even in inactive branches. Output
and event maps contain `Observed(value, care)` fields with care defaulting to
true. A packed output can also specify `~mask: mask` with a word of the same
width. Each one bit promises equality on that bit when the output is cared.
Concrete execution returns the complete value.

`step_spec(model, state, inputs)` takes exact bindings and returns three maps:
pre-edge `outputs`, the joint `events` on that edge, and `next_state`. False care
omits the key and does not evaluate its value. An observed false or zero remains
present. Every update reads the same old state; unassigned fields hold. Reading
or removing an empty head, or appending to a full sequence, is an error on an
executed path. Reset and which events it suppresses are authored in the model,
not imposed by rspecsim. The optional [symbolic step](DEVELOPING.md#symbolic-specification-step)
has the same care and update semantics; it returns a condition for when partial
operations are defined instead of throwing on a symbolic input. For
transaction replay, see the [passive sampler example](../../examples/formal/README.md#capacity-is-not-readiness).

## RTL equivalence API

Import `rhodium/formal/main.rhm` explicitly. Each subject must be a verified
`DesignElaboration` with an explicit top or a completed core `Module` owned by
its verified design. A raw `Design` is rejected because it does not identify a
top module.

Use `check_equivalent(left, right, query = FormalQuery())` to compare every
paired top output on every permitted input. It returns a `FormalResult`.

Equivalence requires exactly the same top input and output names and mutually
equal Rhodium types. Paired inputs receive the same symbolic value, and all
outputs are compared simultaneously. Module structure, internal names,
operation order, and printed IR may differ; this is behavioral equivalence,
not a structural diff.

### Assumptions and packed patterns

`FormalQuery` contains a conjunction of explicit assumptions over named top
inputs:

| Form | Meaning |
|---|---|
| `FormalInputAssumption(port, value)` | The complete canonical packed input equals `value` |
| `FormalInputAssumption(port, value, care)` | The cared bits satisfy `input & care == value` |
| `FormalOneHotAssumption(port)` | The complete packed input has exactly one set bit |

Values and masks must fit the named port's canonical packed width, and
`value & care` must equal `value`. Omitting `care` selects the all-ones mask.
Aggregate ports use their canonical Rhodium packed representation.
No symbolic Rosette value or live
Rhodium object crosses the query boundary.

For example, this query fixes `mode`, constrains the high bits of `tag` to
`10`, and requires `grant` to be exactly one-hot:

```rhombus
def query:
  FormalQuery([FormalInputAssumption("mode", 0b0000),
               FormalInputAssumption("tag", 0b1000, 0b1100),
               FormalOneHotAssumption("grant")])
def equivalent = check_equivalent(reference, candidate, query)
```

Every reachable `rtl.onehot_mux`, including one below an instance or driven by
a derived value, creates a separate validity obligation. The engine proves
from the complete query that its selector is exactly one-hot before evaluating
the requested query. A missing or insufficient proof returns `unsupported`
with the operation path. Contradictory assumptions return `vacuous` before any
one-hot validity claim.

Every reachable `rtl.urem` likewise requires a proof that its divisor is nonzero,
including unused operations and operations beneath instances. The engine returns
`unsupported` if the query does not establish that precondition; it does not use
SMT's chosen zero-divisor value as an RTL guarantee.

### Result statuses

An `equivalent` result means the outputs agree for every permitted input and
every independent choice of synthesis don't-care bits. A `counterexample`
retains the assumptions, complete input assignment and differing outputs.
Its `choices` list records the side, module path, operation ID and packed
completion word for each free value used in replay. Contradictory assumptions
yield `vacuous`. An incompatible interface or unsupported operation yields
`unsupported`. Solver uncertainty yields
`unknown`. None of the latter three is a proof.

Inputs omitted from a partial solver model are completed with zero. The engine
then interprets the design concretely before returning a counterexample, so
reported packed values are replayable nonnegative integers.
`unsupported` includes a focused diagnostic for the first rejected reachable
operation when applicable; engine bugs are not converted into scope results.
Invalid API arguments, unknown assumption ports, out-of-width packed
patterns, and raw `Design` subjects raise errors instead of returning a formal
status.

## Supported combinational semantics

The engine validates the complete module hierarchy reachable from the selected
top, not only the backward slice of a requested output. Every value must be a
positive-width flat, record, or vector data type with a canonical packed
layout. A record's first declared field occupies the most-significant packed
bits; vector element zero occupies the least-significant element-width bits.
Frontend-defined flat types need no solver special case. Strict interface
checks still use Rhodium type equality rather than packed width alone.

The engine supports these operations.

| Category | Supported operations |
| --- | --- |
| Structure | `rtl.input_port`, `rtl.output_port`, `rtl.wire`, `rtl.drive`, `rtl.instance` |
| Constants and bitwise | `rtl.constant`, `rtl.dont_care`, `rtl.not`, `rtl.and`, `rtl.or`, `rtl.xor`, `rtl.any`, `rtl.all` |
| Modular arithmetic | `rtl.add`, `rtl.mul`, `rtl.sub` |
| Unsigned remainder | `rtl.urem` when query assumptions prove the divisor nonzero |
| Shifts | `rtl.shl`, `rtl.shru`, `rtl.shrs`, including unequal operand widths and overshifts |
| Comparisons | `rtl.eq`, `rtl.ult`, `rtl.slt` |
| Selection | total `rtl.mux_lookup`; non-overlapping `rtl.decode` with input patterns and output care masks on rows and the default; `rtl.onehot_mux` when query assumptions prove its selector exactly one-hot |
| Packing and widths | `rtl.cast`, `rtl.concat`, `rtl.extract`, `rtl.zext`, `rtl.sext`, `rtl.trunc` |
| Aggregates | `rtl.record_create`, `rtl.record_get`, `rtl.vector_create`, `rtl.vector_get` |

Shifts include Rhodium's unequal value/amount-width normalization and defined
overshift behavior. Hierarchy is interpreted compositionally through driven
instance ports. Equal-width casts preserve the packed representation.

### Synthesis don't-cares

An `rtl.dont_care` result is an arbitrary word. For `rtl.decode`, the selected
row or default fixes each bit whose output care bit is one. Other bits are
arbitrary. An input wildcard only affects which row matches.

Every use of the same result sees the same word within a sample. Separate
instances, samples and sides of an equivalence check have independent choices.
For example, XORing a free word with itself always gives zero. Comparing two
copies of a circuit that directly exposes the word can yield a counterexample.
When only part of a packed pin is specified, use an
[RSPECL output mask](../../rspecl/README.md#packed-output-masks) to state
the guarantee explicitly. The engine still checks operation domains for
every possible choice.

## Scope limits and fail-closed behavior

Structural exclusions are rejected during preflight. When assumptions are
present, their feasibility is checked first; operation validity is then proved
before the requested query.

| Unsupported category | Current stop condition |
|---|---|
| Unproved partial selection | Any `rtl.onehot_mux` whose exactly-one selector condition is not implied by the query |
| Unproved remainder domain | Any `rtl.urem` whose nonzero-divisor condition is not implied by the query |
| Sequential behavior | Registers, reset behavior, every memory form, and memory writes |
| Verification effects | Assertions, including `verif.assert` |
| External behavior | DPI calls and DPI result registers |
| Types | `Clock`, `Reset`, nonpackable values, and types without a positive canonical packed width |
| Schema coverage | Any operation not listed in the supported-semantics table |

An internal single-clock stepper also executes registers and single-writer,
asynchronous-read RAM for concrete replay and symbolic next-state calculations.
It also executes a synchronous, single shared read/write port with optional
lane masking. An enabled read samples the addressed word for the next edge;
disabled cycles and writes do not promise a read value. Reset does not clear
storage. Separate synchronous read and write ports are not supported.
The stepper also supports dynamic vector reads, injection, and unordered enabled
writes. Out-of-range accesses and colliding enabled writes produce fresh
unconstrained results; a disabled write never changes a lane. It reports clocked RTL
assertions as obligations on the sampled edge, not assumptions. It is not a public
sequential proof or refinement API. See the [transition boundary](DEVELOPING.md#register-transition-foundation).

This is not an unbounded or bounded sequential model checker, a four-state
simulator, a structural equivalence checker, or a synthesis engine. It does
not assign semantics to invalid one-hot selectors, memory collisions,
disabled memory reads, external DPI behavior, or other unspecified hardware
choices.

## Validation targets

| Command | Coverage |
|---|---|
| `moon run rhodium:formal-spec-test` | Native ticks, explicit-state replay, and FIFO steps against an independent oracle, without a solver |
| `moon run rhodium:formal-test` | Live Rosette/Z3 probe, engine and language checks, design proof suites and regressions |
| `moon run rhodium:formal-differential-test` | Independent CIRCT/Verilator replay for structurally different shifts, aggregates, hierarchy, fully cared decode, and assumption-constrained one-hot implementations, plus register traces against native and HDL simulations |

Detailed test ownership and the differential oracle matrix are in
[`DEVELOPING.md`](DEVELOPING.md#validation). Set
`CIRCT_OPT=/path/to/circt-opt` when the pinned tool is not under the current
checkout's `.tools/` directory.

## Compatibility and troubleshooting

| Component | Supported or validated evidence |
|---|---|
| Racket | Rosette declares Racket 8.1 or newer; this repository's formal target is validated with Racket 9.2 |
| Rosette | The focused targets require and are validated with Rosette 4.0 |
| Solver | The focused targets require and are validated with Rosette's pinned Z3 4.8.8 binary |

Other compatible Racket releases have not been exercised by this target.

If `moon run rhodium:formal-test` fails before running tests, first run the install command
again in the same Racket installation. The target deliberately performs a live
solver probe, so a successful package import without a working solver is still
a setup failure. The repository does not vendor Rosette or its transitive
packages.

<details>
<summary>Historical clean-install evidence</summary>

A clean catalog installation from an empty `PLTUSERHOME` was validated with
Rosette checksum `373c8c35e4a7667f38fce10cf0b74ae17de07f1d` and transitive
`rfc6455` checksum `e3a87e914e25841a6e1bb996aa001aeb178284bf`.
An earlier `rfc6455` resolution failure was caused by a restricted test
environment, not an unavailable package source.

</details>
