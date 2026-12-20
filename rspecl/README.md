<!-- Introduces the RSPECL authoring language, concrete execution, and public hierarchical proof driver. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# RSPECL: executable hardware contracts

Use `#lang rspecl` in a `.rspl` file to describe what a client may observe
from a Rhodium circuit. A spec takes its ports and parameters from the RTL
declaration but defines its own behavior. **Simulating** it tells you what
the spec says about one input trace. **Proving** it checks the RTL against the
contract and returns evidence another module can use. Only proof needs Rosette.
Import reusable protocol monitors from [`rspecl/contracts/`](contracts/);
the generic proof driver lives at [`rspecl/runner.rkt`](runner.rkt).
For contributors, see [Developing the formal engine](../rhodium/formal/DEVELOPING.md).

## Write and run a leaf

This selector remembers a two-bit word. On a capture edge the caller reads
the **previous** word, not the word being captured. Save this as `selector.rspl`
and run `PLTCOLLECTS="$PWD": tools/run-racket.sh selector.rspl` from a
[configured checkout](../README.md#requirements).

```rhombus
#lang rspecl
import:
  lib("examples/formal/granted-selector.rhdl") as rtl
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rhodium/formal/spec.rhm").step_spec

spec for rtl.RegisteredLaneSelector:
  state saved: word_a.type initially 0 as cleared
  assume exclusive = reset || !(enable_a && enable_b)
  observe selected = saved when !reset
  event captured = mux(enable_a, word_a, word_b) when !reset && (enable_a || enable_b)
  when (reset):
    next saved = cleared
  elsewhen (enable_a):
    next saved = word_a
  elsewhen (enable_b):
    next saved = word_b

module main:
  def model = RegisteredLaneSelector(elaborate(rtl.RegisteredLaneSelector()).top)
  def edge = step_spec(model, model.initial,
                       {"reset": #false, "enable_a": #true, "word_a": 2,
                        "enable_b": #false, "word_b": 0})
  println([edge.outputs["selected"], edge.events["captured"], edge.next_state["saved"]])
```

The result is `[0, 2, 2]`: pre-edge readback, capture payload, successor state.
`model.initial` initializes the **spec**; it is not evidence that an RTL
register powers up with that value. This example executes a cycle contract.
The [proof-ready selector](../examples/formal/granted-selector.rspl) also
declares a transaction monitor and a checked relation to the RTL register.
With [Rosette installed](../rhodium/formal/README.md#install-and-quick-start),
run its leaf proof with
`tools/rspecl-prove examples/formal/granted-selector.rhdl RegisteredLaneSelector`.

### Check an elaborated design

With Rosette installed, use `list` to find contracts and named theorems, and
`prove` to check one of them. A design file can export an already elaborated
`program` built with ordinary Rhombus configuration code. Alternatively,
use `--entry` to construct the design with the arguments described below.

```sh
tools/rspecl-prove list --design socs/configs/single-core-rv5stage-soc.rhdl --module Queue
tools/rspecl-prove list --design examples/formal/queue-pair-series.rhdl --entry QueuePairSeries --json 1 2
tools/rspecl-prove prove --design examples/formal/queue-pair-series.rhdl --entry QueuePairSeries
tools/rspecl-prove prove --design examples/formal/queue-pair-series.rhdl --entry QueuePairSeries --instance front
```

Without a selector, `list` walks the hierarchy and `prove` checks the root.
Use `--instance front/a` for one occurrence (`.` is the root), or
`--module QueuePair` for every specialization of that declared family.
Each distinct elaborated definition is reported once with all matching paths.
`--json` includes the detached public parameters, not arbitrary host objects.
An instance proof checks the selected definition **in isolation**. It does
not assume its enclosing design supplies legal inputs. To check that a parent
discharges a child's requirements, prove the parent's contract.

Discovery looks next to the declaring RTL file for a same-stem `.rspl`.
It matches top-level declarations by circuit identity. Use `--spec FILE`
for a contract located elsewhere, or `--theorem NAME` for a named theorem.
Concrete child bindings are followed directly. At a shared contract cut,
discovery tries the actual child's adjacent contract unless you supply
`--child PATH FILE EXPORT` relative to the proof root. In either case the
issuer must check the resulting evidence against the required contract.

Listing reports discovered declarations as `available`, cycle-only specs without
a proof plan as `unsupported`, and missing declarations as `unspecified`.
These are not proof results. A proof exits 0 for `proved`, 2 for `conditional` with outstanding input requirements,
and 1 for a failed, unsupported or unspecified target. A theorem proves only
its declared cases; it is not an unrestricted seal. Proofs are shared only
within a query for the same definition, spec and child choices.

### Check every discovered goal

```sh
tools/rspecl-prove check --design examples/formal/queue-pair-series.rhdl --entry QueuePairSeries
tools/rspecl-prove check --suite flow/formal.json --case queue
tools/rspecl-prove check --suite socs/configs/formal.json --case simple-rv5stage-rva23 --json
```

`check` elaborates once per configuration and checks **all** discovered
contracts and named theorems with one run-local proof cache. Unspecified
definitions are gaps, not successes. An empty proof set, unresolved shared
cut, unsupported goal, missing required declaration, proof failure, or
unapproved assumption fails the check. The JSON result distinguishes
occurrences with a spec from successful proofs. Goal times include dependencies
that have not already been proved.

A [suite](../flow/formal.json) provides configurations, not proof code.
Each case has a unique `id`, a repository-relative `design`, optional
`entry`, argument list `args`, and nonempty `required` list of
`relative/file.rspl:export` names (or inherits `required` from the suite).
Each argument is a CLI string or a
nonempty array of alternatives. Arrays form a Cartesian product; use
`String:TEXT` to pass a configuration key to an ordinary host factory.
New adjacent declarations run automatically in every case that reaches
them. Add them to the reviewed coverage floor to prevent silent removal.

`allow` maps qualified goals to their exact reported condition lists.
A case's map replaces the suite default. This admits a *conditional*
result, never an unconditional proof. A suite can set `limits` for a
specific goal by public integer parameter. For example, the
[SoC inventory](../socs/configs/formal.json) explicitly defers large RAMs
before proof expansion. A deferral cannot satisfy a required goal or
supply child evidence. A parent still has to prove its dependencies.
Standalone RAM cases do not inherit SoC limits.

### Prove one specialization

Run `tools/rspecl-prove [options] RTL-FILE CONSTRUCTOR [arguments ...]` from the
repository root. By default it loads the sibling `.rspl` file and the spec
export with the constructor's name. Arguments can be integers, `true`,
`false`, or a hardware type such as `Bits:8`; use `name=value` for keywords.
No third file is required. For example:

```sh
tools/rspecl-prove examples/formal/completion-system.rhdl CompletionSystem 2 true depth=3 response_width=8
tools/rspecl-prove --spec examples/formal/arbiter.rspl --view arbitrated_transfers flow/arbiter.rhdl Arbiter Bits:8 3
```

The runner follows concrete child specs automatically. When a parent declares
only a shared behavioral contract, choose its implementation with
`--child OCCURRENCE SPEC-FILE EXPORT`. A slash separates nested occurrences.
This selects **what to prove**, not a trusted assumption. The resulting seal
must still match the parent’s declared contract and actual RTL occurrence:

```sh
tools/rspecl-prove --child fanout examples/formal/queued-fork.rspl QueuedFork \
  examples/formal/broadcast-receipt.rhdl BroadcastReceipt 3 8 queued=true
```

Use `--help` for the options. A successful exit certifies that specialization
for this run; it does not save a seal. Use `prove-design` directly to reuse a
seal in the same process. Regression sweeps and mutant replays run under
`moon run rhodium:formal-test`.

## Describe the contract

`spec for rtl.Name:` binds a constructor named `Name`. A top-level declaration
exports it automatically. Helpers and locally declared specs follow ordinary
Rhombus scope; export helpers explicitly to share them. Call `Name(top)` on
the matching elaborated specialization to get its cycle model. Port names,
interface members and supported integer and Boolean parameters are lexical
bindings. Read a structured parameter with the same field names as in RTL,
for example `config.size_bytes` or `config.flit.data_width`. Fields exposed by `CircuitParameterFields`
are specialization constants, not pins: a Boolean stays a Boolean and a
width can be passed directly to `Bits`. A misspelled or unexposed field is
an error when the spec or theorem binds; host config methods are not available.
Use ordinary Rhombus functions to build expressions; the solver does
not invoke those functions on each hardware edge.

For an interface array, a Rhombus `for (i in 0..n):` can generate
`observe egress[i].bits = ...` in a cycle model and `pin`/`care` declarations
in its RTL refinement. Within a monitor loop, read an indexed event just
like a scalar: `ev.delivery[i].present` and `ev.delivery[i].data`.
`guarantee (label) = ...` names a verdict for that iteration. These expressions
run at specialization time; generated names must be unique within their schema.
A loop can also declare a named cycle or physical transfer with `event (name) = value when guard`.
See the [AtomicFork spec](../examples/formal/atomic-fork.rspl) for a complete example.

A monitor that also needs to run without an RTL instance can write
`specialize w = word_a.type.width ~default: 2`. With an elaborated top,
the RTL expression always sets `w`; the default applies only to a detached
`~transaction_view: #true` request. This describes a monitor, not proof
evidence. A monitor with a bound `events` reader already specializes to
the actual top and needs no default.

`state slots[names]: T initially value` declares one ordinary state field per
name and binds `slots` to their references in list order. Use `next slots[i] = ...`
in a loop; all updates still read the old state. In a cycle or RTL projection,
`relate (name) = ...` names the target field for that iteration. The proof must
still cover each field with the correct type.

A forwarding wrapper can call `def rob = use_cycle("rob", TwoTagROB)` inside
its cycle declaration. The ordinary function binds the spec to that direct RTL
instance and includes its state, observations, events, updates and input
assumptions. Inputs must match parent pins by name and sort. The wrapper
can read `rob.events["retired"]` and declare just its extra state, outputs
and updates. Both sets of updates sample the same pre-edge state. Each
declaration can reuse one base. Local field names must be distinct, except
that a public event may be republished with identical care and payload
expressions. Specify the RTL proof separately in `refinement`.
[LoggedTwoTagROB](../examples/formal/logged-two-tag-rob.rspl)

| Inside a spec | Meaning |
|---|---|
| `state`, `next` | Declare reference state and its update. All updates read old state and commit together. An unassigned field holds. |
| `observe`, `ignore` | In a cycle spec, account for an output or explicitly leave it unspecified. A false `when` guard means **not observed**, not zero. |
| `event`, `events` | Name a payload and when it occurs, or bind a reusable event sampler. A present false or zero payload is still an event. |
| `assume` | Name a predicate on current input pins. rspecsim rejects a violating sample. A parent must establish the predicate on the child's actual pins before using its guarantee. |
| `monitor:`, `transactions` | Describe legal joint event batches and their history. A named `guarantee` must be proved, not assumed. |

Values include `Bool`, fixed-width `Bits(w)`, and bounded `Seq(element, capacity)`.
Call the type descriptor to construct a literal, as in `Bool(#true)`, `Bits(8)(3)`,
or `Seq(Bits(8), 2)([])`. A type alias such as `def Word8 = Bits(8)` supports `Word8(3)`.
Use `signed_product(a, b)` to multiply two packed words as two's-complement
integers. The result width is the sum of the operand widths. Use
`sign_extend(word, width)` to preserve the signed value at an equal or larger
width. Both return packed words; comparisons remain unsigned. See the
[signed matrix product](../examples/rtl/systolic-array.rspl).

Use `===` and `=/=` to compare two predicates or two equal-width packed words.
`Bool` and `Bits(1)` are distinct. On equal-width packed words, `<`, `<=`, `>`,
and `>=` compare unsigned. Addition, subtraction, and unary negation wrap at the
word width. With a packed operand, write `count - 1`, `0 < count`, or
`count <= depth`: a host integer on either side must fit that width, even
though the arithmetic result may wrap. `mux(reset, 0, data)` likewise uses
`data`’s width. Integers do not coerce to `Bool` or inherit record field names.
With no packed peer, give the width explicitly, e.g. `mux(flag, Bits(w)(0), 1)`
or `concat(tag, Bits(4)(0))`.
`word[i]` returns `Bits(1)`; `word[low..high]` excludes the high endpoint and
`word[low..=high]` includes it. Indices are host naturals, and ranges must be
bounded, nonempty, and inside the word. A sampled index is not a static slice.

Use the RHDL spelling `Vec(n, T)` for fixed-length vectors, including sampled
RTL ports and vectors nested in record fields. For example,
`state words: Vec(depth, Bits(8)) initially 0` places word zero in the low bits.
`words[i]` returns one element, not one bit. A host index is checked at
elaboration. A sampled bracket index must be `Bits(index_width(depth))`; if a
read is observed or otherwise needed, the proof must establish that it is in
range. An unused encoding is **not** a zero or an implicit assumption.
For a total read use `words.lookup(i, ~default: 0)`; a wider packed selector
is also accepted for lookup. An explicit range still slices the packed bits.
Unlike a `Seq`, a vector has no live length. See the
[RHDL vector contract](../rhodium/frontend/layers/README.md#fixed-length-vectors).

With only host operands these operators keep their Rhombus meaning
(`=/=` negates identity). When inspecting the IR itself, use `a host.(===) b`
with `import rhombus as host` to test node identity rather than build a predicate.
Use `mux(condition, yes, no)` on sampled conditions. Like RHDL, `concat(high, ..., low)`
or `concat(parts)` joins at least two packed values, most significant first.
Inside a sampler, `port.fire()` means `port.valid && port.ready`; add a reset guard
if the protocol requires one. Cycle expressions cannot use it to read back DUT outputs.
For a sampler helper that records payloads, bind the port as `port :: SampledReadyValid`
and write `event sent = port.bits when port.fire()`. The binding checks that
`bits` travels with `valid`, opposite `ready`; a bare `.fire()` needs no payload.
An ordinary Rhombus helper used by **both languages** can import
[`rspecl/packed.rhm`](packed.rhm) for `mux` and `concat`: one call builds either
RTL or spec expressions, without mixing the two domains.

In a cycle or monitor, use `when (guard): next ...` with optional `elsewhen`
arms and a final `else:` for state updates. All right-hand sides read pre-edge
state. The first matching arm wins **as a whole**; an omitted target holds,
even if a lower-priority arm would write it. If no arm matches, all targets
hold. Two separate writers for the same state are an error. A rejected monitor
batch still holds the entire history.

For sequences use `front`, `tail`, `append`,
`seq_concat`, or `seq_count` (the live length, wide enough for capacity). Guard partial
operations such as reading an empty sequence. See the [capture monitor](../examples/formal/capture-history.rspl)
for a complete `sample` / `publish` / `guarantee` example, and the
[ordinary FIFO helper](contracts/fifo.rspl) for a sequence monitor that different modules reuse.

An inline `monitor:` in a `spec for` can read the circuit's pins directly,
including DUT outputs. For example, [Queue](../flow/queue.rspl) checks
`guarantee "oldest" = egress.bits === front(q) when egress.valid`.
The check still applies while stalled: `valid` is an offer, not a transfer.
Use `egress.fire()` for an update that requires both `valid` and `ready`.
With no named events there is no need for an `events:` or `publish []` clause.
Cycle expressions remain input-only.

For a reusable pin-level monitor, pass the endpoints to an ordinary helper
and attach its result with `monitor helper(...)`, as
[CompletionQueue](../flow/completion-queue.rspl) does. Use
`requires monitor helper(...)` for an input requirement. Both forms bind
the helper's arguments to the current occurrence; a call does not share
sampled pins with another contract. A local `monitor name(args...):` can
instead read the enclosing ports directly.

If a primary `events:` block precedes the monitor, its declared
events are lexical values: `.present` is Boolean and `.data` has the payload
type, including any record fields. Pass either to an ordinary helper.
`publish` separately chooses which events are also exposed by the cycle model.

Use `monitor as ev:` to read computed or included events such as
`ev.delivery[i]`, or to avoid a name collision. A secondary `sampler name:`
does not change the default. Helpers that operate on a named event contract
select their source with `sample sampler as ev`; explicit selection also works inline.

When monitors share pin observations but expose different contracts, declare
them once in `observations name:` and use `sample name as ev` in each monitor.
Each monitor keeps only the events it reads or publishes and the pins those
events need. Reading an event does not publish it in the cycle model.

```rhombus
guarantee "deliver-oldest" = !empty(q) && (delivered.data === front(q)) when delivered.present
```

On an absent edge the dense monitor input pads data with false, zero, or an
empty sequence. Never use the data to decide whether a transfer happened:
a present zero is a real word. If any guarantee rejects the batch, monitor
history holds. Co-presence is an ordinary guarantee, for example
`guarantee "grant-generation-pair" = ev.issued.present === ev.issued_gen.present`.

In the Rosette proof API, `transaction-step` accepts a map from sampler event names
to `(event-value present data)`. Omitting a name means absent. `sample-transaction`
returns such a map from physical pins; `fresh-transaction-events` supplies independent
symbolic events for theorem callers. Use `event-present` and `event-data` to read them.
For direct monitor reads, prefer sampling the pins with `sample-transaction`.
In a hand-built batch, `@pin/<physical name>` encodes a Boolean wire by presence
and a data wire by its always-present payload. Omitting a required data wire
rejects the batch; it does not supply zero. These fields are not published cycle events.
Unknown events and mistyped values are errors. In concrete rspecsim replay,
`step_events(view, old, events)` from `rspecl/rtl-boundary.rhm` accepts the
sparse event map returned by `step_spec`: a present false payload is a key
whose value is false, and an absent event has no key. For a spec with a transaction
monitor, `Name(top, ~transaction_view: #true)` returns its description,
**not** a proof. A monitor-only spec need not predict cycle outputs.

A guarded guarantee still returns a verdict on **every** sample:
`guarantee "left-payload" = incoming === left_word when take && send_left`
passes when the guard is false without evaluating the body. It does not assume
that the two events coincide; that needs its own guarantee. Group checks with a
common guard in a monitor. Each check keeps its own name and any narrower guard:

```rhombus
when (!reset.present):
  guarantee "response-valid" = valid === !empty(responses)
  guarantee "response-payload" = word === front(responses) when valid
```

This is shorthand for guarding each guarantee individually. A false outer guard
disables all verdict bodies in the group; it does not guard unrelated updates or
imply a reset policy. Use separate guarded blocks for state updates.

For custom transfers, declare an `events` block inside `spec for`. Within
that block, scalar ports and interface members in either direction refer to
the sampled boundary. Their sorts come from the elaborated RTL. Only the
ports actually read enter the sampler:

```rhombus
events samples:
  def active = !reset
  event installed = update.bits when active && update.valid
  event delivered = egress.bits when active && egress.valid && egress.ready
```

In the inline monitor, use `publish [installed, delivered]` and refer directly to either event.
On a physical trace, `egress.bits` reads the actual output; only cycle
simulation substitutes the spec's predicted output. Both use the same event
definitions. Outside the sampler, cycle expressions can still read only inputs.
The [OfferRegister spec](../examples/formal/offer-register.rspl)
also samples stalled offers without publishing them as deliveries. This form
requires an elaborated top, including when requesting a transaction view.

Write `event reset when reset` for a pulse and `event occupancy = count` for
a value present on every edge. `event offered = ingress.bits when ingress.valid`
is different: it carries the offered word, including zero, only while valid.
The reset pulse does not guard other events. A loop
can likewise bind an indexed event: `event grant[i] when ingress[i].ready`. The index selects
both the event reference and the physical port at elaboration. Static and
indexed events share one name space; duplicate labels are rejected.
The [Arbiter spec](../examples/formal/arbiter.rspl) samples requests and
grant outputs separately so its priority check can detect a spurious grant.

Pass sampled ports into ordinary helpers. For example, the ROB and its logger both
use the [ordered-retirement helper](../examples/formal/ordered-retirement.rspl);
neither passes readers, spells pin paths, or repeats the payload width:

```rhombus
fun retirement_events(rst, retire :: Endpoint, result):
  def take = !rst && retire.valid && retire.ready
  events:
    event retired = retire.bits when take
    event retired_value = result when take
```

Call it inside `events transfers:` with `include retirement_events(reset, retire, retire_result)`.
Use `sampler name:` for an additional event set used by another monitor, such
as an input assumption; it does not publish events or replace the primary set.
A consumer without an RTL instance can use
`sampler_from_signature(SampledPorts(inputs, outputs), build)` instead. The
builder receives typed scalar and endpoint references from the supplied public
signature; pass those to the same helper. No RTL outputs become cycle inputs.

An ordinary helper can return an `events:` expression. It collects declarations
using the same rules as a named sampler but does not bind new ports: the helper
uses its arguments and lexical scope. For example:

```rhombus
fun reset_epoch(rst, transfers):
  events:
    include transfers when !rst
    event reset when rst
```

`include` adds every event from another set. Its optional `when` guards
the whole set **before** each event's own presence condition and payload.
Included, local, and indexed names share a namespace; collisions are errors.
A plain `event pulse = #false when fire` emits a present false payload on
`fire`, and no event otherwise.
When a shared contract receives a map of elaborated endpoints instead of a
reader, `port_ref(ports, ingress)` looks up the endpoint by its declared RTL
name. It does not sample a value.

In an RTL-bound `events:` or `sampler name:` block, a nested interface can be sampled
by its logical RTL path even when its members occupy opposite physical
directions. For example, use
`event sent = bus.command.bits when bus.command.fire()` to record the payload only
on a handshake (`valid && ready`). To check an offer before it transfers,
read `bus.command.bits` under `bus.command.valid` in the monitor. Give the offer
its own event only if a contract consumer needs it. Neither form implicitly
suppresses transfers during reset. This logical view
uses RTL interface metadata; a detached flat pin schema alone does not supply it.

For independent ready/valid handshakes, name the endpoints directly:

```rhombus
events transfers = rv_transfers(~accepted: ingress, ~delivery: egress)
```

Use `sample transfers` and `publish [accepted, delivery[0..n]]` inside the monitor.
The keywords name events; the endpoint expressions use ordinary lexical bindings.
A list of identifiers in `publish` names sampler fields, not local variables.
Unknown or duplicate names are rejected when the monitor binds its sampler.
Helpers can still pass a string-keyed map to `rv_transfers` or a computed list
of strings to `publish`. Both forms produce the same public event names.
A computed endpoint map and static endpoints can be combined in one call:
`rv_transfers(outputs, ~accepted: ingress)`. Duplicate names are rejected.

For a port list, the keyword is the family name: the three-output form above
samples `delivery[0]`, `delivery[1]`, and `delivery[2]`. There are no special
two-lane aliases. The publication range `0..n` is end-exclusive and preserves
numeric lane order. Both events and state use the same zero-based spelling:

```rhombus
sample transfers as ev
state owed[n]: Seq(word, 1) initially []
for (i in 0..n):
  let sent = ev.delivery[i]
  guarantee ("oldest-" ++ to_string(i)) = !empty(owed[i]) && (sent.data === front(owed[i])) when sent.present
```

`sent` names the event locally; it does not introduce a second trace field. Use
`owed[i]` in expressions, `relate owed[i] = ...` in the refinement, and
`history pending from fanout.owed[i]: ...` to read a sealed child's cell.
All references are checked against the actual specialized schema.

Each event carries its own endpoint's
payload exactly when its valid and ready are both high. Pin direction and payload
type come from the elaborated ports. For three scalar pins use
`rv_ports(valid, ready, data)`, in that order. The descriptor is checked on
each boundary where it is bound. There is no implicit reset or choice of winner. Even a
one-sided transfer remains visible. The [atomic fork](../examples/formal/atomic-fork.rspl)
uses `rv_transfers(~accepted: ingress, ~delivery: egress)` to bind these events, then checks
that they occur together and carry the accepted word. This sampler reads no
reset pin and tracks no outstanding copies. For FIFO-style reset, accepted and retired events use
`ready_valid_events`; add [`fifo_monitor`](contracts/fifo.rspl) to promise ordering and a bound.
For a buffered broadcast, pass the same reader and output count to
[`broadcast_monitor(n, width, transfers)`](contracts/broadcast.rspl). It samples
the reset input and tracks which recipients still need the old word.
The last recipient may take that word on the edge accepting its replacement;
the monitor promises neither when a recipient is ready nor that it ever retires.
Compare [Broadcast](../examples/formal/broadcast.rspl), which can accept on that
edge, with [QueuedFork](../examples/formal/queued-fork.rspl), which waits for
every branch queue to have space. Both use the same monitor.
An observer can reuse `broadcast_events(reset, ingress, outputs)` to sample the same
reset-qualified transfers alongside its own pins, as in
[BroadcastReceipt](../examples/formal/broadcast-receipt.rspl).

## Prove a synchronous cycle model

Use `cycle_refinement:` when the contract is a clock-by-clock function of
registers and inputs, without a transaction monitor. The
[systolic array](../examples/rtl/systolic-array.rspl) uses both proof forms.

For an exact transition, map **every** reference field to an RTL register
or a certified direct child's state. For example, a resetless delay uses:

```rhombus
state saved_word: Bits(4) initially arbitrary
observe prior = saved_word
next saved_word = data
cycle_refinement:
  relate saved_word = "saved"
```

The checker compares outputs and simultaneous updates from arbitrary register
values. It also proves that sampling reset establishes every concrete seed.
`initially arbitrary` makes no reset claim for that Boolean or packed field.
Concrete execution needs an explicit value in its place.
This also works with `rtl_refinement:`. For example, the
[offer register](../examples/formal/offer-register.rspl) resets validity but
relates the stored word to the register only `when occupied`. Its transaction
monitor still has a fixed initial history. Reset must establish that history
for **every** choice of the uninitialized word.

Bind a direct instance with `child mesh: OutputStationaryMesh`, or a list of
instance names with `children (sites): OutputStationaryRow`. Fields such as
`"mesh.sums[0]"` refer to the child's **proved reference state**. Each
occurrence has independent state. Child outputs must be unconditional and
computable from old state alone. This form supports one synchronous domain,
Boolean and packed pins and state, complete output coverage, and no `assume`.

For a repeatable burst, use an interval instead of a field-by-field mapping:

```rhombus
interval valid(latency) under legal
invariant remaining = 0
invariant ("phase") = 0
history sums[n] delayed (i + j) = member("mesh", "sums", n)
```

Here `remaining` is reference state and `"phase"` is an implementation
register. Reset from arbitrary state, one idle edge and a complete burst
must each establish the invariants. At a boundary either control value is
legal; high starts the burst. On each interior edge exactly one value must
be legal, independently of symbolic data. The checker compares the event's
**presence** with RTL assertion validity for both choices. Operation domains
must hold independently. Reset may interrupt any burst.

The proof compares every cared output after each admitted edge, including
the last edge before an immediate restart. A history delay of zero compares
the two post-edge values directly; delay `d` checks sample one after edge
`1 + d` and each following sample through completion. Earlier stale values
are unconstrained. Delays must be nonnegative and shorter than the interval.
Histories are proof obligations, not additional RTL or executable model state.
The result is a theorem for any repetition of legal intervals after reset,
not a transaction seal or an unconditional child transition.

## Prove a leaf or a parent

Proof hints say **how to check** the contract; they cannot grant it:

- A standalone cycle spec can use `rtl_refinement:` without a transaction
  monitor. For a combinational leaf, give the care of each observed output.
  A clocked parent can bind direct children and read their proved cycle
  state, as in [RegisteredRoutedSelector](../examples/formal/granted-selector.rspl):

  ```rhombus
  rtl_refinement:
    child arb: Arbiter
    child router: LaneRouter
    child lanes: RegisteredLaneSelector
    history previous from lanes.last_word: word_a.type
    relate retained = previous
    care selected = !reset
  ```

  Run `tools/rspecl-prove examples/formal/granted-selector.rhdl RegisteredRoutedSelector`.
  The leaf alone is conditional on exclusive enables. The parent must prove
  this on the actual wires before relying on the leaf. Each child needs its
  own cycle contract; a transaction seal cannot predict the cycle pins.
- In a parent's `rtl_refinement:`, `local (payload): Bits(w)` reads a local
  register and `successor after from payload` reads its next value. Use
  `check name = predicate when guard` for edge obligations, and
  `cover name = predicate` for feasibility, including on reset. Only these
  edge clauses can use successor bindings. The state relation may use
  neither pins nor next values. A reset edge can expose the projected old
  record, but must establish the new relation without assuming the old one.
- A nested `reference:` block checks the cycle model alone over all legal
  states, independently of the physical relation. Bind an `output` or
  `event` to read its `.care` and `.value`, or a `successor` to read a
  state update. In [TwoTagROB](../examples/formal/two-tag-rob.rspl),
  `inert complete_a when stale_a` proves that dropping that Boolean pulse
  changes no cared output, event, or next state, holding every other
  input fixed. The trigger must be feasible.
- When a parent declares both `rtl_refinement:` and a transaction
  `refinement:`, a default root proof checks both independently. Supplying
  transaction evidence or overriding implementations requests only the
  transaction path. In Racket, `prove-design-cycle` requests just the
  inductive pin proof. A monitor can use `adjacent_samples from` with a
  proved parent or leaf to compare successive observations.
- A leaf's `rtl_refinement:` relates physical registers to cycle state and
  identifies which physical outputs or events to check. Its `refinement:`
  can relate monitor history to cycle state. For a clocked leaf whose entire
  cycle and monitor histories have the same names and types, omit that second
  block to propose the identity relation. The runner still proves reset and
  preservation. Different histories require an explicit projection.
- A private `refinement:` can bind a directly owned RTL `mem` or `sync_mem` with
  `local memory storage`. Its value is a `Vec` whose depth and element
  layout come from the elaborated memory. The binding is resolved when
  checking the implementation, not by a consumer of its public seal.
  Index the bound storage as `storage[i]`.
- A parent's `refinement:` names direct RTL occurrences with `child`, reads
  their public history directly, and proposes a `relate` expression. For example,
  `relate saved_a = rob.saved_a when has_a && rob.done_a` takes its types from
  the child’s specialized public monitor, never its RTL registers or private
  requirements. Each occurrence
  has independent history even when two instances reuse one proof. The runner
  follows the elaborated RTL wiring and checks the relation at reset and across
  steps, as in [QueuePair](../examples/formal/queue-pair.rspl). Use `forward`
  when the obligation is that a wrapper preserves a child's event batch.
  A parent adding its own history can use `forward_events rob` to check the
  forwarded child observations. In an edge check or cover, read a primary
  sampler's declared events directly: `req.present` is the handshake and
  `req.data` has the public payload sort. For events supplied by helpers or
  combined monitors, use `refinement as ev:` and read `ev.retired.present`
  or `ev.retired.data`. Both forms read the public monitor's existing event
  fields, not raw RTL pins. They cannot be used as state relations. Private
  implementation signals still require explicit witnesses.
  In a parent's edge checks and covers, a named child also exposes its actual
  RTL interface. For example, a parent can read
  `transaction_slots.allocated.fire()` and `transaction_slots.allocated.bits.slot`.
  The elaborated occurrence supplies the directions, record layout, and widths.
  Reading a pin adds no guarantee about its value and does not add it to the
  parent's public events. Pins cannot appear in `relate` or `invariant`; those
  clauses describe state. A name shared by a pin and a public history is
  ambiguous; use an explicit `history h from child.field: T` for the history.
  For a repeated child, `children (sites): ChildSpec` declares one checked
  occurrence per name. `history h from (site).q: T` reads public cell `q`
  on the selected occurrence; inside a loop use `(site, field)` when the
  history reference also varies. `local bit(name): Bool` reads a parent
  register. Neither construct grants access to a child's registers.
- An alternate monitor can use `under` to retain a declaration's input
  **assumptions**, not its guarantees. See [GatedCapture](../examples/formal/gated-capture.rspl).
  For an assumption spanning samples, see [stalled-offer requirements and suppliers](../examples/formal/stalled-offer.rspl).
- Use `requires exchange monitor` when legality depends on **both directions**
  of a clocked boundary. In [CompletionQueue](../flow/completion-queue.rspl)
  a completion may spend an earlier issue or one on the same edge. The issue
  is an actual RTL output, not an input assumption or the spec's prediction.
  The seal remains conditional until `supply bridge from producer` proves the
  same batches on the actual connected pins from an unconditional producer seal,
  or a conditional parent proves the child's premise from its own exchange contract.
  A conditional bridge may use unconditional child seals: its relation reads its
  own registers, private requirement history, and declared public child histories.
  Input-only `requires` and exact forwarding retain their original restrictions.
  In the [CHI scheduler](../examples/formal/chi-ram-scheduler.rspl),
  `requirement.read_due` reads the scheduler's own premise history and
  `read_completions.requirement.unpaid` reads the read queue's premise history.
  Both take their types from the corresponding monitor. Neither is a register
  or an unconditional guarantee. Reset and the old
  relation must establish each child premise before using that child's guarantees.
  An unconditional sibling is available immediately on its actual pins. Once
  a conditional sibling's entire premise is independently proved, its verdict
  is available to discharge another sibling. Mutually supporting premises
  without an independent starting point do not qualify.
  The resulting parent seal still requires its declared external exchange.
- Use `monitor exchange:` when a premise and a guarantee track **the same
  history**.
  Write the `state` and `next` clauses once. Use `assume "name" = ...` for
  caller obligations and `guarantee "name" = ...` for hardware obligations.
  Both read the old state and actual pins. The checker verifies that the
  histories start together and advance together on every jointly legal edge.
  The parent must still prove admission without using that child's current
  guarantees. Use separate monitors if the histories differ.
- For bidirectional interfaces whose incoming and outgoing records use the same
  member name, `directional (port_in, port_out) from port` exposes each
  directional record separately. For example, `port_in.dat.request` carries an
  incoming write; `port_out.dat.response` carries an outgoing read response.
- Use `choice sample_read: Bool` inside a monitor when the pins do not
  determine the order of overlapping transactions. A pin trace is legal if
  **one coherent history** satisfies the monitor on every edge. The choice is
  neither an RTL pin nor an event a parent can supply. In `refinement:`,
  `witness issued from memory_operations.issue` binds the actual child
  endpoint and `resolve sample_read = issued.valid && !issued.bits.write`
  proves the implementation takes an allowed transition. Each choice must be
  resolved; an environment premise cannot make choices. In a transaction refinement,
  write `invariant issued_read = storage.pending === !empty(history.due)` directly.
  Reading `history.due` carries the enclosing monitor’s pre-edge prediction through
  the relation unless an explicit `relate due = ...` supplies a different mapping.
  The invariant must still hold at reset and be preserved on each step.
  Only the cells actually read through `history` get this default: a child’s
  field or a same-named register does not map an otherwise unmapped monitor field.
- At a child cut, proof ranges over **all** admitted choices, fresh at each
  occurrence and edge. For a trace client, `transaction-pin-machine` takes
  the seal, its exact RTL definition and public view. It returns an initial
  cursor and a step on directional pin maps. Prove the returned requester
  premise independently, then check the client conclusion for every allowed
  successor. In concrete rspecsim replay, `event_successors` advances a set
  of whole histories; an empty set rejects the trace.
- Declare a named trace theorem alongside the contract it uses. A top-level
  `theorem` exports its own name; a theorem inside a function stays local.
  The [delivery trace regression](../rhodium/formal/tests/delivery-trace.rspl) checks a terminal handshake and a parent output. The direct form has this shape:

  ```rhombus
  theorem delivered_word from Broadcast:
    traces (...):
      // Build the symbolic transactions, then return a list of cases.
      [trace_case(~start: reset_edge, ~idle_between: idle_edge, ~steps: transfers,
                  ~terminal: response_edge, ~expect: returned === expected,
                  ~feasible_with: fields(~returned: expected))]
  ```

  `from Broadcast` selects the public contract and the RTL declaration bound by
  its `spec for`; the trace can use specialization parameters such as `width`
  without importing the RTL again. `(prove-design top delivered_word)` first
  proves `Broadcast` for that specialization, then checks the theorem using its seal.
  If you already have that seal, `(prove-design top delivered_word #:from seal)`
  reuses it. A mismatched seal is rejected without attempting a new proof. The theorem checks the
  terminal edge without stepping RTL. Each `trace_row` supplies public inputs and candidate outputs; nested
  `fields` use the elaborated RTL layout, with omitted pins driven to zero.
  The start edge must reset the subject. Any number of idle edges can precede
  each prefix or terminal edge. The predicate must hold for **every** allowed
  terminal response. The witness separately proves at least one such response for **every** input,
  without forcing the response used for safety.
  When testing an actual parent register or output, use `theorem name for rtl.Parent:` with `refinement: child`,
  `traces (name: sort, ...):`, and an occurrence-to-seal map instead. In that
  form `~expect_next: fields(...)` observes the parent's outputs on the next idle edge.
  Success in either form is evidence for these cases, not an unrestricted transaction seal or a
  progress guarantee. This checker requires data-independent prefix alternatives
  and a finite idle closure (up to 1024 distinct worlds per gap); otherwise it fails.
- A record-valued interface member can be sampled as one packed word.
  Use `payload_type(endpoint)` for the sort of its `bits` pin in either
  direction. It inspects the declaration; it does not read a DUT output.
  Read fields directly: `packet.memory_operation.write` works on a sample,
  a state field, or the head of a sequence declared with that record sort.
  Field names and bit positions come from the elaborated RTL. Boolean members
  are predicates; one-bit data members remain packed words. Slices, concatenation,
  and arithmetic produce raw bits. A conditional keeps a record layout only if
  both alternatives agree on it. Use `record_view(bits, layout)`
  to explicitly interpret such a word as an equal-width record. Use
  `record_field(word, "type")` if a member collides with expression metadata.

For spec-only history, declare fields in packed order (most significant first).
Construct the value by name; each declared field is required exactly once.
The same keyword constructor works on a record layout obtained from an RTL
payload. Both forms use the existing packed spec IR, including inside a `Seq`.

```rhombus
def PendingWrite = Record:
  dest: Bits(address_width)
  data: Bits(width)
  byte_enable: Bits(width div 8)
def beat = PendingWrite(~dest: index, ~data: payload, ~byte_enable: mask)
```

With `waiting: Seq(PendingWrite, limit)`, the oldest payload is
`front(waiting).data`.

The public proof driver is `lib("rspecl/runner.rkt")`. Here is a complete
parent driver. Save it as `series.rhm` and run
`PLTCOLLECTS="$PWD": tools/run-racket.sh series.rhm` from the repository root:

```rhombus
#lang rhombus
import:
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rspecl/runner.rkt") as proof
  lib("examples/formal/queue-pair-series.rhdl") as rtl
  lib("examples/formal/queue-pair-series.rspl").QueuePairSeries
  lib("examples/formal/queue-pair.rspl").QueuePair

module main:
  def top = elaborate(rtl.QueuePairSeries()).top
  def front = proof.prove_design(proof.child_definition(top, "front"), QueuePair)
  def back = proof.prove_design(proof.child_definition(top, "back"), QueuePair)
  def seal = proof.prove_design(top, QueuePairSeries, ~children: {"front": front, "back": back})
  println("Proved six-word FIFO ordering")
```

`child_definition(top, site)` looks up a **direct occurrence** by its RTL
instance name. `prove_design(top, spec)` takes the **constructor**, not
`spec(top)`, and recursively obtains child evidence. With `~children:`
(`#:children` in Racket's `prove-design`), the map must supply every declared
child and no others. There is no fallback to recursive proof. A shared
contract has no proof recipe. Either supply its seal or name the implementation
to certify in recursive mode, e.g. in Racket:

```racket
(prove-design top BroadcastReceipt #:implementations (hash '("fanout") QueuedFork))
```

Keys are nonempty lists of occurrence names relative to the top. Unmentioned
occurrences follow the spec. Misspelled or unused paths are errors. Do not
combine these choices with `#:children` or `#:from`.

A parent can also name an implementation-independent contract, as in
`child fanout: broadcast_contract` in [BroadcastReceipt](../examples/formal/broadcast-receipt.rspl).
The caller supplies the seal for the RTL at `fanout`; the parent does not
import the implementation's spec. [`shared_contract(build)`](contracts/broadcast.rspl)
calls `build(groups, sample)` with the occurrence's ready/valid groups
(including indexed arrays) and a function that binds an event source to its
directional pins. The builder returns a public monitor, not a proof recipe.
The default is a clocked boundary; use `~synchronous: #false` for a clockless one.
This cut requires unconditional evidence, the actual child definition, and
identical executable public IR: published events, pin directions, batch
sampling, initial history, verdicts and updates. Matching event names is not
enough. It does not search for an implementation or prove monitor implication.

To use a stronger seal at such a cut, derive the weaker view **before** passing
it to the parent. For example, the [gate spec](../examples/formal/gated-capture.rspl)
forgets which nonzero word was captured:

```rhombus
def zero_from_word = history_projection(previous):
  relate previous_was_zero = previous === 0
def zero_gate = project_transactions(GatedCapture, bit_view, ~history: zero_from_word)
// In the proof driver, with the already proved full-word gate:
def bit_seal = proof.prove_design(gate, zero_gate, ~from: full_gate_seal)
```

`~from:` (`#:from` in Racket) uses only the supplied seal for that same
elaborated definition. It never falls back to a proof of the source. Without
it the runner first proves the named source. Both monitors sample the same
physical pins; the target may omit pins or interpret their handshakes
differently, but cannot introduce an unsampled pin or change its direction or
sort. For a stateless target omit `~history:`. For a stateful target relate
every field to public source history. Input and history requirements stay
attached to the result: weakening a guarantee does not discharge its premises.

The [series spec](../examples/formal/queue-pair-series.rspl) uses
[`fifo_contract(capacity, width, source)`](contracts/fifo.rspl) to require capacities
`2 * front_depth` and `2 * back_depth` (two and four words by default). It passes the ready/valid event
*source*, not the parent's sampled events: the same pin names are read separately
on each child. The parent joins the downstream history followed by the upstream
history to describe a FIFO bounded by their sum. The runner checks
this relation on the actual RTL handoff. A successful proof returns an opaque seal for that
specialization and contract. It does **not** promise that `ready` is high
whenever space remains, or that every word eventually retires.

For the concrete model API, solver setup, supported RTL, and proof limits,
see the [formal engine guide](../rhodium/formal/README.md). Proofs here are
safety claims for the checked finite specializations, not claims over all
parameter values or clock domains.
