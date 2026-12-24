<!-- Introduces the RSPECL authoring language, concrete execution, and public hierarchical proof driver. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# RSPECL: executable hardware contracts

Use `#lang rspecl` in a `.rspl` file to describe what a client may observe
from a Rhodium circuit. A spec takes its ports and parameters from the RTL
declaration but defines its own behavior. **Simulating** it tells you what
the spec says about one input trace. **Proving** it checks the RTL against the
contract and returns evidence another module can use. Only proof needs Rosette.
Protocol monitors belong to their owners: see the [shared example contracts](../examples/formal/contracts/)
and [Flow arbitration](../flow/arbitration.rspl). The generic proof driver lives at [`rspecl/runner.rkt`](runner.rkt).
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
  cycle:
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

### Compile RTL and inspect spec coverage

Pass an ordinary elaborated design to [`rspecsim_target`](rspecsim-target.rhm).
The top can have any number of children with or without specs.

```rhombus
#lang rhombus
import:
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rhodium/compile/program.rhm").compile_program
  lib("rspecl/rspecsim-target.rhm").rspecsim_target
  lib("examples/formal/granted-selector.rhdl").RoutedSelector

def result = compile_program(elaborate(RoutedSelector()), rspecsim_target)
for (row in result.report.definitions):
  println([row.instances, row.contract, row.status, row.execution])
```

With no contracts selected, this emits the same C++ and port manifest as rsim. Every row
has `execution == "rtl"`. Discovery neither proves nor substitutes a spec.
The same RTL support limits as rsim apply.

Each row groups the `instances` of one specialized `definition`. Paths start
at `.` for the top and use `/` between child names. The target loads trusted
adjacent `.rspl` modules and matches contracts by circuit identity. A row's
`status` is `unspecified`, `transaction-only`, `cycle` or `failed`. For a cycle
model, inspect `assumptions`, `conditional_outputs` and `missing_outputs` before
interpreting coverage. An explicit packed mask or a care expression other
than literal true counts as conditional. A discovery failure supplies a `message` and a warning.
In every case the target continues inspecting descendants.

### Execute a certified cycle model inside rsim

Pass the exported spec constructors to `RspecsimTarget`. Each selected
specialization is proved against its prepared RTL during compilation.
This opt-in path requires Rosette and Z3. The resulting simulator runs
entirely in C++.

```rhombus
#lang rhombus
import:
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rhodium/compile/program.rhm").compile_program
  lib("rspecl/rspecsim-target.rhm").RspecsimTarget
  lib("noc/rtl/allocator.rhdl") as rtl
  lib("noc/rtl/allocator.rspl") as spec

def target = RspecsimTarget([spec.RouterAllocator])
def result = compile_program(elaborate(rtl.RouterAllocator(5, 7)), target)
println(result.report.definitions[0].execution)
```

A row with `execution == "spec"` uses the certified model at each occurrence
outside a replaced ancestor. A definition with every occurrence inside
a replaced subtree has `execution == "covered"`.
Select `~bind_sv: #true` for the [SV-hosted model](../sims/README.md).
The default coverage target never loads a solver.

A stateless combinational leaf with no input assumptions can run independently
as the root or under an RTL parent. For example, select
[`RiscvCompressedExpander`](../riscv/rtl/compressed.rspl) to replace each
matching decoder while retaining the surrounding fetch logic. The target
proves the output values for all input encodings, including reserved ones.
For a [masked output](#packed-output-masks) the target additionally checks
the complete executable value against rsim with zero-filled don't-cares.
This extra check is available for combinational replacements. Clocked
replacements require unmasked outputs.
For an expensive, total function of one small input, the generated C++ may
build a read-only lookup table on first use. Each specialization shares one
table across instances and uses at most 512 KiB for its entries.

For a clocked model, the simulator can keep its own abstract state per
instance. For example, [Queue](../flow/queue.rspl) stores an ordered sequence
instead of memory and pointers. This requires a proof relating the two
zero-initialized states, preserving the relation on reset and ordinary edges,
and matching the observed outputs. A compositional proof can cover a whole
subtree, as in [QueuePairSeries](../examples/formal/queue-pair-series.rspl).
The children of a replaced instance do no simulation work. Producers with
a direct packed register projection can reuse the physical register.

An observation with `when` leaves the value outside its guard unspecified.
The generated model returns zero there. For a combinational model the target
first tries to prove this completion matches rsim exactly, including at a
public output. Otherwise every direct parent must tolerate arbitrary values
outside the guard. The check covers parent outputs, successor state,
assertions and child inputs. This admits a consumer that masks an invalid
payload. An exposed payload, including a top-level port, stays in RTL if
the target cannot establish equivalence.

You can also select a combinational consumer with input assumptions.
For example, pass both `RouterAllocator` and
[`GrantCrossbar`](../flow/crossbar.rspl) to execute a router pair. Each
instance of the consumer must have a direct whole-port connection to the
same certified producer specialization. The target proves the assumptions
on that connection for arbitrary producer state and inputs, including
stalls. The crossbar alone stays in RTL because its grants could violate
the one-to-one constraint.

Every output needs an observation. A parent model's transaction events
are checked during proof. Mixed execution consumes only pins and next state.
Unsupported models keep `execution == "rtl"`.
Check `result.diagnostics` for discovery or proof failures.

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
`--json` reports only top-level public integer and Boolean arguments, never host objects.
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
`entry`, argument list `args`, and, for discovery, a nonempty `required` list of
`relative/file.rspl:export` names (or inherits `required` from the suite).
Each argument is a CLI string or a
nonempty array of alternatives. Arrays form a Cartesian product; use
`String:TEXT` to pass a configuration key to an ordinary host factory.
In discovery mode new adjacent declarations run automatically in every case that reaches
them. Add them to the reviewed coverage floor to prevent silent removal.

`allow` maps qualified goals to their exact reported condition lists.
A case's map replaces the suite default. This admits a *conditional*
result, never an unconditional proof. A suite can set `limits` for a
specific goal by public integer parameter. A deferral cannot satisfy a
required goal or supply child evidence. The [SoC inventory](../socs/configs/formal.json)
requires synchronous RAM proofs at every discovered depth.

### Select alternatives and correlated parameters

When a design needs non-adjacent specs, alternate views, or explicit shared
child choices, use `goals` in a suite case. Each `file.rspl:export` is a
required proof on the **root**, not an additional hierarchy search. Goals
share the configuration's proof cache. Use `children` to name implementation
exports by slash-separated occurrence, and `rows` instead of `args` to combine
independent products without crossing unrelated parameters. For example:

```json
{
  "id": "receipt",
  "design": "examples/formal/broadcast-receipt.rhdl",
  "entry": "BroadcastReceipt",
  "rows": [["1", "1", "queued=true"], ["3", "8", "queued=true"]],
  "goals": ["examples/formal/broadcast-receipt.rspl:BroadcastReceipt"],
  "children": {"fanout": "examples/formal/queued-fork.rspl:QueuedFork"}
}
```

See the [example suite](../examples/formal/formal.json). For one explicit goal
use `tools/rspecl-prove check --design examples/formal/queue-pair.rhdl --entry QueuePair --goal examples/formal/queue-pair.rspl ordered_pair 1`.
Use plain `check` without selectors for exhaustive discovery.

### Check counterexamples and replays

Run a [regression inventory](../examples/formal/tests/formal.json) with the
same command as the proof matrix. Keep its top-level `regressions` array
separate from `cases`. Success checks the expected behavior of a test fixture
and contributes no proof coverage.

```sh
tools/rspecl-prove check --suite examples/formal/tests/formal.json --case buffer-crossed-payload
```

```json
{
  "id": "buffer-crossed-payload",
  "design": "examples/formal/tests/queue-mutants.rhdl",
  "fixture": "buffered",
  "mutant": "crossed",
  "goal": "examples/formal/buffered-arbiter-queue.rspl:BufferedArbiterQueue",
  "reject": "preservation/successor",
  "reject_transactions": "step/successor"
}
```

The design exports an elaborated `fixture` and optionally a faulty `mutant`.
The runner binds the declaration to the fixture and checks the selected RTL
with the same child identities. Use `children` for shared implementation
choices. Omit `mutant` to exercise a faulty declaration on the original RTL.
`reject` names the exact obligation that must have a counterexample.
`reject_transactions` checks the transaction proof independently when a
cycle failure would otherwise stop certification. To test a different kind
of rejection, use an object such as `{"infeasible": "reset"}` or
`{"binding": "supplier/sink"}`. A failed child, solver uncertainty or
a different rejection always fails the case. With top-level `rows`, the
fixture is a function returning `PairList[reference, mutant]` for each
argument row. Both definitions must share the same child identities.

Use `"replay": "exhaustive"` to enumerate a combinational fixture with at most
12 input bits. For a directed trace use a `replay` object with input column
names in `pins` and a list of `rows`. Start a clocked trace with reset.
Each row drives uncut RTL and, for a reference fixture, the concrete cycle
model. The runner compares every cared pin and the published cycle events
on the pre-edge sample. Pin-only models can replay without a monitor.
When present, the transaction monitor reads actual RTL pins.
Optional `events` lists the exact sparse event map for each edge, including
payloads of zero. Event and guarantee expectations require a monitor.
Use `outputs` to check selected physical pins. Each of
`failures`, `requirements` and `assertions` lists the sorted names of the
expected violations per edge. Include `requirements` to sample the
declaration’s input or exchange monitor. Unlabeled RTL assertions appear
as `@unlabeled`. A faulty implementation needs an explicit output
expectation or a failing edge. Unexpected failures always fail the replay.

For parameterized traffic, export a function from an RSPECL test module.
The [queue traces](../examples/formal/tests/queue-traces.rspl) show how
to check ordering independently of the contract’s event sampler.

```json
{
  "id": "rob-traces",
  "scenarios": "examples/formal/tests/rob-traces.rspl:rob_traces",
  "rows": [[false], [true]]
}
```

Each argument row calls the function once. Return a nonempty list of
scenarios built with [replay](replay.rhm) or [proof](regression.rhm) helpers. Each `sample` gives
all physical inputs and optional expectations on the same pre-edge sample.

- `replay_case` compares the reference cycle, RTL and transaction monitor.
  Use `~requirement: #true` to check the environment, or `requirement_of`
  to sample a child’s requirement on matching parent pins. A `~mutant`
  uses the reference monitor on faulty RTL. Use `~same_prefix` to compare
  the first few edges with the reference and `~check` for a Boolean oracle
  over the complete list of physical pin maps.
- `rtl_trace` checks RTL assertions and selected outputs for every initial
  register value. It leaves inputs fixed to the supplied sequence and
  requires at least one output expectation. See the [ROB traces](../examples/formal/tests/rob-traces.rspl).
- `register_trace` starts at an explicit register image. Its oracle receives
  the edge number, pins, next registers and assertion sites. For an unspecified
  register, `~possible` lists candidate words. Each needs a separate witness
  at every edge. The oracle sees only the remaining concrete registers.
- `model_table` compares concrete execution with symbolic execution over the
  entire legal state and input domain. Missing rows fail. `relation_samples`
  checks only the supplied register images against a leaf’s cycle projection
  and invariants, including images that violate an invariant.

For a test that supplies specific child evidence, import
`lib("rspecl/regression.rhm") open`. The runner proves each request and
keeps the resulting certificates private. For example, the
[delivery tests](../examples/formal/tests/broadcast-traces.rspl) include a
theorem that uses an existing child contract.

```rhombus
def child = child_evidence(top, "fanout", Broadcast)
def request = evidence(top, delivery_trace(), ~children: {"fanout": child})
[proof_case("parent pulse", request)]
```

Omitting `~children` requests recursive proof. An explicit map supplies
exactly those occurrences. Reuse a request within a scenario group to share
the certificate. Use `~from` for a projection or theorem over one source.
Use `~transactions: #true` to exercise the monitor independently of timing.
A successful `proof_case` must be unconditional unless `~conditions` lists
the exact outstanding obligations.

For a negative case, `~reject` takes an obligation name, a `binding_failure`
or an exact structural `diagnostic`. The runner checks explicit dependencies
first. Only the requested root failure can satisfy the case. With a named
counterexample, `~witness` receives concrete input values and returns replay
scenarios. The [selector checks](../examples/formal/tests/capture-derivation.rspl)
use `model_trace` with `~violates` to require the named input error on the
last edge, after an accepted prefix.

Use `monitor_trace` to test a sealed monitor on symbolic batches, including
events that the physical circuit cannot produce. Each `event_step` gives
the expected acceptance condition and optionally the history after acceptance.
The solver checks all inputs reaching that step and rejects infeasible prefixes.

For a property over consecutive samples, use [temporal safety](#temporal-safety)
or attach a reusable monitor with `adjacent_samples from` an unconditional clocked cycle specification.
The [retirement monitor](../examples/formal/two-tag-rob.rspl) uses this
to check that the tag and payload stay stable during a stall.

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
Rhombus scope. Export helpers explicitly to share them.

Declare shared bindings and direct RTL occurrences such as `child a: ShiftQueue`
at the spec boundary. Then give one or both behaviors. Each has its own
optional `refinement:` block.

| Block | Behavior | What its refinement relates |
|---|---|---|
| `cycle:` | Predict outputs and state on each edge. | Relate local registers and direct child cycle states to model state, with care on boundary pins. |
| `transactions:` | Sample events and check the monitor's history and guarantees. | Cycle state, local implementation state or public child histories to monitor history. |

Call `Name(top)` to get the cycle model. If the spec declares a transaction
monitor, use `Name(top, ~transaction_view: #true)` to get that view.
A passive sampler can use `transactions:` with just an
unnamed `events` expression and expose only `~event_view: #true`.

Port names, interface members and public [stable circuit arguments](../rhodium/frontend/README.md#module-specialization-and-host-helpers)
are lexical bindings. Parameters are the original values used to elaborate
the specialization, including keyword defaults. Read `config.flit.data_width`
in [CHIRam](../chi/subordinate/ram.rspl) or iterate over
`config.router_plan.rows` in [SimpleRouter](../noc/rtl/router.rspl).
Fields, methods and indexing use ordinary Rhombus semantics. A configuration
class implements `StableCircuitParam` to promise immutability. Private
(underscore-prefixed) bindings, callbacks and mutable arguments are unavailable.
Parameters build the model; the solver does not invoke host methods on each edge.

For an interface array, a Rhombus `for (i in 0..n):` can generate
`observe egress[i].bits = ...` in a cycle model. The default
[observation guards](#observation-guards) apply separately to each lane.
Within a monitor loop, read an indexed event just
like a scalar: `ev.delivery[i].present` and `ev.delivery[i].data`.
Name verdicts with identifiers, e.g. `guarantee same-payload = ...` or
`assume exclusive = ...`. In a loop, `guarantee payload[i] = ...` reports
`payload[0]` for lane zero. Use `payload(i)` for a dash-number diagnostic
like `payload-0`, or `(label)` for a computed name. Labels are evaluated at
specialization time and must be unique within their schema.
A loop can also declare a named cycle or physical transfer with `event (name) = value when guard`.
See the [AtomicFork spec](../examples/formal/atomic-fork.rspl) for a complete example.

A monitor that also needs to run without an RTL instance can write
`specialize w = word_a.type.width ~default: 2` inside `transactions:`. With an elaborated top,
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
expressions. In a composed cycle refinement, `use_cycle` proposes an identity
relation for inherited state fields unless you supply an explicit `relate`.
The checker proves that relation on the actual wiring. Forwarded pins follow
the same observation rules as local pins.

| Inside a spec | Meaning |
|---|---|
| `state`, `next` | Declare reference state and its update. All updates read old state and commit together. An unassigned field holds. |
| `observe`, `ignore` | In a cycle spec, account for an output or explicitly leave it unspecified. A false `when` guard means **not observed**, not zero. |
| `event`, `events` | Name a payload and when it occurs, or bind a reusable event sampler. A present false or zero payload is still an event. |
| `assume` | Name a predicate on current input pins. rspecsim rejects a violating sample. A parent must establish the predicate on the child's actual pins before using its guarantee. |
| `monitor:`, `monitor = expression` | Define an inline monitor or attach an existing transaction view inside `transactions:`. A named `guarantee` must be proved. |

Values include `Bool`, fixed-width `Bits(w)`, and bounded `Seq(element, capacity)`.
Call the type descriptor to construct a literal, as in `Bool(#true)`, `Bits(8)(3)`,
or `Seq(Bits(8), 2)([])`. A type alias such as `def Word8 = Bits(8)` supports `Word8(3)`.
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

Sampled hardware enum fields retain their domain. Write `rsp.opcode === Rsp.Comp`
or `rsp.opcode.is_one_of(Rsp.DBIDResp, Rsp.Comp)`. Use `Enum(Rsp)` to declare
the sort explicitly. Comparing two different enum families is an error, even
at the same width. Unused encodings remain possible; membership is a check,
not an assumption. The same method accepts a list of alternatives.

Use `&`, `|||`, `^` and `!` for packed AND, OR, XOR and complement.
Both operands of a binary packed operator must be defined. Use a guarded
`mux` to avoid demanding a partial read, not a bit mask.
Use `spread` for Rhombus argument splicing, e.g. `List.append(spread groups)`.
On a plain word, `mask[i]` returns one packed bit and `mask.test(i)`
returns a predicate. The latter and the immutable
`mask.set(i)` and `mask.clear(i)` also accept sampled indices, with the same
bounds rules as vector indexing. Use `mask.any()`, `mask.all()`, `mask.onehot()`
or `mask.popcount()` to reduce a word. `mask.first_set()` gives the lowest
set index, or zero for an empty mask; check `mask.any()` to distinguish them.
`word.zext(width)` widens with zeros and rejects narrowing.

Use `Mask(n)` for a set of lanes. Construct it from an unsigned literal, an
equal-width packed sample, or a list of `n` predicates in increasing lane
order. Lane zero is the low bit. A single subscript returns a `Bool`.
Constant indices must be in range. A sampled `Bits` index outside the mask
reads false. `Mask(n).from_index(i, ~valid: enable)` selects one lane, or
none when disabled or out of range. A disabled decode never demands `i`.
Neither operation truncates a wide index.
The packed operators preserve the mask layout. Use equal-width masks for
both sampled operands of `&`, `|||` and `^`. Integer literals take their
width from the mask.

```rhombus
def requests = Mask(n)(for List (lane in ingress): lane.valid)
def winner = select_circular(requests, priority)
def data = winner.mux(for List (lane in ingress): lane.bits, ~default: 0)
def advance = winner.valid && egress.ready
next priority = mux(reset, 0, mux(advance, wrap_increment(winner.index, n), priority))
```

`select_circular(requests, start)` takes a `Bits(max(1, ceil(log2(n))))`
cursor. Search starts at that lane, inclusively, then wraps to zero.
Unused encodings start at zero. `priority_encoder_oh(requests)` always
starts at zero. Both return an optional one-hot selection, also constructible
as `MaybeOneHot(n)(i)` for a constant lane or `MaybeOneHot(n)()` for none.
Read `.valid`, `.index`, `.mask`, or a single Boolean grant with `winner[i]`.
An absent selection has index zero, an empty mask and no asserted grant.
`.mux(items, ~default: value)` demands only the selected payload or the
fallback. `wrap_increment(index, capacity)` advances a legal index modulo
the capacity, which must fit in the index domain. See the
[round-robin contract](../flow/rr-arbiter.rspl).

### Fixed-vector collections

Use the RHDL spelling `Vec(n, T)` for fixed-length vectors, including sampled
RTL ports and vectors nested in record fields. For example,
`state words: Vec(depth, Bits(8)) initially 0` places word zero in the low bits.
`words[i]` returns one element, not one bit. A host index is checked at
elaboration. A sampled bracket index must be `Bits(index_width(depth))`; if a
read is observed or otherwise needed, the proof must establish that it is in
range. An unused encoding is **not** a zero or an implicit assumption.
For a total read use `words.lookup(i, ~default: 0)`; a wider packed selector
is also accepted for lookup. An explicit range still slices the packed bits.
`words.updated(i, value)` replaces one element in a new vector, checking
the element layout and the index as for `words[i]`.
Unlike a `Seq`, a vector has no live length. See the
[RHDL vector contract](../rhodium/frontend/layers/README.md#fixed-length-vectors).

Use `Vec(n, T).tabulate(build)` or `Mask(n).tabulate(test)` to build lanes
from static indices starting at zero. For an existing vector, `v.enumerate()`
returns a host list of `[index, element]` pairs. Each element is a sampled
expression. Use `where` to keep matching indices available for selection.

```rhombus
def candidates = rows.where(fun (row): row.valid && (row.tag === tag))
def winner = candidates.argmin(fun (i): rows[i].age)
def cleared = rows.update_where(fun (row): row.tag === tag,
                                fun (row): row.with(~valid: #false))
```

* `v.map(f)` preserves length and infers the new element layout.
  `v.update_where(test, f)` preserves the original layout. All replacements
  read the same original vector. Only matching lanes demand a replacement.
* `v.where(test)` produces a `Mask(n)` with one bit per original lane.
  Building the whole mask demands every predicate. `v.any(test)`,
  `v.all(test)`, `v.contains(value)` and `v.find(test, ~default: fallback)`
  stop as soon as the answer is known, starting at lane zero. Only a failed
  search demands the fallback. With no predicate, `any()` and `all()`
  reduce the packed bits.
* `v.count(test)` counts matches. `v.fold(initial, step)` combines elements
  in increasing lane order with `step(accumulator, element)`, preserving
  the accumulator layout.
* `v.argmin(key)` ranks elements. `mask.argmin(key)` ranks only active lanes
  and passes a sampled index to the key function. Both return an optional
  one-hot selection. The smallest unsigned key wins, with ties going to the
  lowest index. An empty mask gives `.valid` false and `.index` zero.

The functions build expressions at elaboration. Short-circuiting applies
to sampled evaluation, so every branch must still type-check. See the
[BTB contract](../cores/common/bpred/btb.rspl) for a ranked search and
simultaneous invalidation.

### Mask iteration and transposition

`transpose(rows)` turns a `Vec(r, Mask(c))` into a `Vec(c, Mask(r))`.
Column `j` has bit `i` set exactly when row `i` has bit `j` set. Use
`vector_from_cells(layout, cells)` to pack a list of typed samples in
increasing lane order. The first cell occupies the least significant bits.

```rhombus
def rows = vector_from_cells(Vec(2, Mask(3)), [Mask(3)(5), Mask(3)(3)])
def columns = transpose(rows)  // masks 3, 2, 1 in that order
def visit = fun (seen, j): seen ||| columns[j]
def sources = fold_active(Mask(3)(6), Mask(2)(0), visit)
```

`fold_active(mask, initial, step)` visits set bits once each, from lowest
to highest. The ordinary function `step(prior, index)` builds one sampled
expression. Its result must preserve the accumulator's Boolean or packed
layout, including record fields and vector dimensions. The index is a
sampled `Bits` value with the mask's index width. The initial value is
always demanded. An empty mask returns it unchanged. Errors in skipped
steps are irrelevant, and a later step cannot erase an earlier error.

The [router allocator](../noc/rtl/allocator.rspl) folds over requested targets
in order, then advances the accepted winners' cursors.

### Expressions and state updates

With only host operands arithmetic and comparison operators keep their Rhombus meaning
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

Use `a.smul(b)` for a full-width two's-complement product and
`word.sext(width)` for non-narrowing signed extension. Both return packed bits.

Use `Count(capacity)` for an occupancy that can reach a positive capacity.
It returns the smallest unsigned `Bits` type that includes the full count.
For example, `Count(4)` is `Bits(3)`. In the
[queue series](../examples/formal/queue-pair-series.rspl), each stage counts
accepted transfers with `n.count_updated(~push: incoming, ~pop: outgoing)`.
Simultaneous transfers cancel. Arithmetic wraps at the word width, so the
caller must guard against overflow and underflow.

For a sequence `q`, use `q.empty()`, `q.full()`, `q.at_least(n)` or `q.count()`
(the live length with type `Count(capacity)`). Read the oldest value with
`q.front()`. Build a new sequence with `q.tail()`, `q.append(item)`, or
`q.concat(other)`. For a simultaneous transfer,
`q.updated(~pop: pop, ~push: push, ~item: item)` removes before appending.
Use `q.contains(item)`, `q.any(predicate)`, `q.all(predicate)`, or
`q.map(transform)` to work on live entries only. `q.filter(predicate)` keeps
matches in order at the same capacity, `q.count(predicate)` counts them and
`q.find(predicate, ~default: value)` returns the oldest match or the default.
`q.fold(initial, fun (acc, item): ...)` processes live items oldest first.
`q.zip(other)` pairs the common live prefix into records with `left` and
`right` fields. Check lengths separately if equality matters. Guard partial
operations such as reading an empty sequence. See the [capture monitor](../examples/formal/capture-history.rspl)
for a complete `sample` / `publish` / `guarantee` example, and the
[ordinary FIFO helper](../examples/formal/contracts/fifo.rspl) for a sequence monitor that different modules reuse.

An inline `monitor:` in `transactions:` can read the circuit's pins directly,
including DUT outputs. For example, [Queue](../flow/queue.rspl) checks
`guarantee oldest = egress.bits === q.front() when egress.valid`.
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
instead read the enclosing ports directly: the [slot manager](../chi/subordinate/subordinate-slots.rspl)
uses one transition for its exchange requirement and its guarantee.
If the helper already has a sampler,
attach the resulting view with `monitor = fifo_monitor(depth, width, transfers)`.
The expression uses ordinary lexical bindings, including the `transfers` reader.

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
events need. Reading an event does not publish it in the cycle model. For
example, [CHIRam](../chi/subordinate/ram.rspl) checks stalled request offers in
its requester assumption without adding those offers to its readback contract.

```rhombus
guarantee deliver-oldest = !q.empty() && (delivered.data === q.front()) when delivered.present
```

On an absent edge the dense monitor input pads data with false, zero, or an
empty sequence. Never use the data to decide whether a transfer happened:
a present zero is a real word. If any guarantee rejects the batch, monitor
history holds. Co-presence is an ordinary guarantee, for example
`guarantee grant-generation-pair = ev.issued.present === ev.issued_gen.present`.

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
`guarantee left-payload = incoming === left_word when take && send_left`
passes when the guard is false without evaluating the body. It does not assume
that the two events coincide; that needs its own guarantee. Group checks with a
common guard in a monitor. Each check keeps its own name and any narrower guard:

```rhombus
when (!reset.present):
  guarantee response-valid = valid === !responses.empty()
  guarantee response-payload = word === responses.front() when valid
```

This is shorthand for guarding each guarantee individually. A false outer guard
disables all verdict bodies in the group; it does not guard unrelated updates or
imply a reset policy. Use separate guarded blocks for state updates.

For custom transfers, declare an `events` block inside `transactions:`. Within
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
directions. For example, [CHIRam](../chi/subordinate/ram.rspl) uses
`event req = port.req.bits when port.req.fire()` to record the payload only
on a handshake (`valid && ready`). To check an offer before it transfers,
read `port.req.bits` under `port.req.valid` in the monitor. Give the offer
its own event only if a contract consumer needs it. Neither form implicitly
suppresses transfers during reset. This logical view
uses RTL interface metadata; a detached flat pin schema alone does not supply it.

An ordinary helper can return a set of events. For example, the
[broadcast helper](../examples/formal/contracts/broadcast.rspl) samples each
recipient independently:

```rhombus
fun delivery_events(outputs :: List):
  events:
    for (i in 0..outputs.length()):
      def out :: SampledReadyValid = outputs[i]
      event delivery[i] = out.bits when out.fire()
```

Inside `transactions:`, use `include` to combine these deliveries with the input handshake, as in
[AtomicFork](../examples/formal/atomic-fork.rspl):

```rhombus
events transfers:
  event accepted = ingress.bits when ingress.fire()
  include delivery_events(egress)
```

Duplicate names are rejected even across included event sets. Inside a monitor,
`publish [accepted, delivery[0..n]]` names sampler fields, not local variables.
The range `0..n` is end-exclusive and preserves numeric lane order. Events and
state use the same zero-based spelling:

```rhombus
sample transfers as ev
state owed[n]: Seq(word, 1) initially []
for (i in 0..n):
  let sent = ev.delivery[i]
  guarantee oldest(i) = !owed[i].empty() && (sent.data === owed[i].front()) when sent.present
```

`sent` names the event locally; it does not introduce a second trace field. Use
`owed[i]` in expressions, `relate owed[i] = ...` in the refinement, and
`history pending from fanout.owed[i]: ...` to read a sealed child's cell.
All references are checked against the actual specialized schema.

Each event carries its own endpoint's
payload exactly when its valid and ready are both high. Pin direction and payload
type come from the elaborated ports. There is no implicit reset or choice of
winner. Even a one-sided transfer remains visible. AtomicFork checks that
all deliveries occur with acceptance and carry the accepted word. Its sampler
reads no reset pin and tracks no outstanding copies. For FIFO-style reset, accepted and retired events use
`fifo_events(reset, ingress, egress)` on the grouped endpoints. `events name = helper(...)`
evaluates the helper in passive scope; ordinary cycle expressions remain input-only.
A partial decoder can return `checked_events(fields, checks)` with named
Boolean pin predicates. Replay rejects off-domain samples, and a transaction
proof must establish each predicate. Add [`fifo_monitor`](../examples/formal/contracts/fifo.rspl) to promise ordering and a bound.
For a buffered broadcast, pass the same reader and output count to
[`broadcast_monitor(n, width, transfers)`](../examples/formal/contracts/broadcast.rspl). It samples
the reset input and tracks which recipients still need the old word.
The last recipient may take that word on the edge accepting its replacement;
the monitor promises neither when a recipient is ready nor that it ever retires.
Compare [Broadcast](../examples/formal/broadcast.rspl), which can accept on that
edge, with [QueuedFork](../examples/formal/queued-fork.rspl), which waits for
every branch queue to have space. Both use the same monitor.
An observer can reuse `broadcast_events(reset, ingress, outputs)` to sample the same
reset-qualified transfers alongside its own pins, as in
[BroadcastReceipt](../examples/formal/broadcast-receipt.rspl).

## Reusable protocol contracts

Keep a protocol rule next to the interface it describes. Import the helper in
a spec and attach it alongside the functional monitor. For example,
[ShiftQueue](../examples/formal/shift-queue.rspl) promises FIFO order and
stability before retirement:

```rhombus
  transactions:
    events transfers = fifo_events(reset, ingress, egress)
    guarantees irrevocable(egress, reset)
    monitor = fifo_monitor(depth, ingress.bits.type.width, transfers)
```

- `guarantees rule(...)` checks a sampled safety monitor against the certified
  cycle model. A clocked leaf can use one such rule alone, as in [Pipe](../flow/pipe.rspl).
  With `~history: mapping`, the checker instead proves the weaker rule from
  the functional monitor's public pins and history, as in
  [CompletionProducer](../examples/formal/completion-system.rspl).
- A rule is an ordinary RSPECL function returning a monitor. Use
  `protocol_events(fields)` to bind an `events:` value to the sampled pins
  at this occurrence. Producer and consumer need not spell their ports alike.
  Declare a conditional RTL input with `optional input flush` and read it
  only in configurations where it exists, as in ValidPipe.
- Name independent requirements with `requires left = rule(...)` for inputs
  or `requires exchange read = rule(...)` for a bidirectional observation.
  For a pin-only monitor factory, use `requires monitor tags = rule(...)`.
  Names scope diagnostics and history (`requirement.read.unpaid`).
  Every part must admit the same edge. If any part rejects it, none advances.
- At an unconditional parent, the runner searches sibling seals for each
  required monitor, then proves that **all sampled fields** agree on the
  actual wiring. A matching name, shape or interface type is not evidence.
  `supply sink from source` restricts the search to one sibling. A conditional
  parent can instead prove child premises from its own environment.
  These rules do not assume eventual progress.

## Temporal safety

For a pin-level safety claim, name the cycle specification that predicts the
pins. For example, given a queue cycle spec imported as `cycle`:

```rhombus
spec for queues.ShiftQueue:
  properties from cycle.ShiftQueue:
    disable when reset
    let stalled = egress.valid && !egress.ready
    guarantee holds-valid = stalled implies next_cycle(egress.valid)
    guarantee holds-word = past(stalled) implies stable(egress.bits)
    cover released = past(stalled) && egress.fire()
```

The runner first certifies the unconditional clocked cycle model on the
same occurrence. It then checks the properties for arbitrary sampled inputs,
including the handshake ending a stall. The cover asks for **one possible**
release, not a guarantee of eventual release. For a reusable contract with
its own sampler, use the same expressions in a `monitor:` or `properties:`
block. The [ready/valid contract](../rhodium/std/ready-valid.rspl)
names the sampled word so the consumer can relate it to a register.

| Expression | Meaning on the current edge |
|---|---|
| `past(x, n)` | Value from `n` samples ago (default 1). Before then, false, zero or the empty sequence, or an explicit `~default:`. |
| `past_valid(n)` | At least `n` prior samples exist in this epoch. |
| `stable(x)`, `rose(p)`, `fell(p)` | Unchanged scalar, rising Boolean, falling Boolean. All are false without a previous sample. |
| `p implies q` | In a verdict, require `q` on a trigger `p` on this edge. |
| `p implies next_cycle(q, n)` | Require `q` exactly `n` edges later (default 1). |
| `p implies within(q, lo, hi)` | Require at least one `q` in the inclusive window; `lo = 0` permits the trigger edge. |

Delays are positive elaboration-time integers; window bounds satisfy
`0 <= lo <= hi`. A new trigger never replaces an older obligation. One
response can satisfy several open windows but no window that has not yet
opened. A `when` guard qualifies the trigger, not the deadline. Use
`monitor exchange:` for temporal `assume` clauses sharing history with
guarantees, or an input monitor under `requires` for a separate premise.
A rejected batch advances neither explicit nor generated history.

Put `disable when reset` before sampling to cancel pending obligations,
clear generated history and skip verdicts and covers on reset. Explicit
`state` still follows its own `next` logic. Use
`history previous = past(word, ~enable: fire, ~reset: reset)` to name a
sample in a monitor or observer. Reset wins over enable; an unselected
edge holds the entire delay line. `past_valid` accepts the same selection
and reset options. See [capture history](../examples/formal/capture-history.rspl).

These expressions build ordinary finite monitor state. There is no future
pin read, liveness proof, or implicit fairness assumption. Safety by induction
is not limited to the cover search: a cycle-derived cover needs a witness
within the sample depth plus one edge after reset. A refinement cover
instead checks feasibility in its inductive domain.

## Prove an invariant over arbitrary event sequences

A named `induction` theorem consumes the public event machine of an unconditional
transaction contract. For example, this observer counts pending words using
one Boolean per acceptance. An empty pop or overflowing append is undefined
and fails the proof.

```rhombus
theorem bounded from QueuePair:
  induction:
    observer (history, ev):
      state pending: Seq(Bool, 2 * depth) initially [] as cleared
      let pop = ev.retired.present
      let push = ev.accepted.present
      invariant count = pending.count() === history.q.count()
      guarantee no-underflow = !pending.empty() when pop
      guarantee no-overflow = !pending.full() || pop when push
      cover transfer = pop
      next pending = mux(ev.reset.present, cleared,
                         pending.updated(~pop: pop, ~push: push, ~item: #true))
```

The invariant relates observer state to public contract history. It must hold
initially and after **every** admitted step, including reset. Updates, guarantees
and covers read only the observer's own state, public events and fresh choices.
`choice watch: Bool` considers both possibilities on every step. It can mark
an arbitrary word after any number of transfers without a wrapping counter.
A cover checks satisfiability in the inductive domain, not reachability from
reset. It cannot weaken the guarantees. A theorem is not a new child contract.

An ordinary helper can return the observer: see [FIFO ordering](../examples/formal/contracts/fifo.rspl),
[delivery and receipt](../examples/formal/contracts/distribution.rspl), and
[retirement payloads](../examples/formal/ordered-retirement.rspl). Use
`prove-design` with `#:from` to reuse a matching seal. Without it the runner
certifies the source automatically.

## Prove a region of a larger design

Use a region theorem when the hardware already connects sibling instances,
but the subsystem has no module boundary of its own. For example, the
[SingleCoreSoC transport theorems](../socs/single-core-soc/main.rspl)
select the injection adapters, router, ejection queues and ejection adapters
of one plane. You can run one theorem on the production elaboration:

```sh
tools/rspecl-prove prove --design socs/configs/formal.rhm --entry configured_soc \
  --module SingleCoreSoC --theorem req_transport String:simple-rv5stage-rva23
```

The command reports the external target requirement. A region result is a
theorem, not a transaction seal for the enclosing SoC. In
`theorem name for rtl.Parent:`, introduce `region graph:` and use ordinary
Rhombus helpers to declare the following:

- `graph.child(name, Spec)` selects one direct instance. `graph.children(Spec)`
  selects all direct occurrences of that circuit family. `graph.driver(site,
  endpoint, Spec)` follows a directly connected input to one sibling through
  record wiring. Each occurrence has independent state, even with shared evidence.
- `graph.occurrences(Spec)` lists matching instance names without selecting
  contracts. `graph.boundary(name)` and `graph.parent()` expose sibling and
  enclosing pins without assuming behavior or providing histories. Use
  `graph.connection(label, p)` to prove a pin-only identity for arbitrary
  signals, **before** any protocol premise or contract verdict is used.
  For example, the [device theorem](../socs/single-core-soc/main.rspl)
  checks both ends of each fabric route, including the reverse ready wire.
- `site.port(name)` samples the physical endpoint, `site.parameter(name)`
  reads the original stable argument, `site.pin(name)` samples a scalar or packed
  record, and `site.history(field, ~index: i)`
  reads public history. Omit the index for a scalar field. Add
  `~after: #true` to read the successor.
- `graph.invariant(label, p)` takes old histories only. The proof establishes
  it at reset and checks preservation. `graph.ensure(label, p)` checks an
  active edge; `graph.equal(label, a, b)` also handles ordered sequences
  without comparing inactive storage. `graph.cover(label, p)` checks
  feasibility on the inductive domain, not reachability from reset.

The checker opens unrelated sibling outputs as arbitrary inputs and uses
the parent's actual wiring. Selected children must have clocked contracts.
Their requirements may be stateless input checks or a `monitor exchange:`
sharing the sealed contract's history. Only the pre-edge history is available
for admission; a child's own verdict cannot justify its premise. By default, every such premise
must be proved internally. Use `~external: #true` on a child selection to
retain its input requirements explicitly; they cannot depend on selected
outputs. Reset must satisfy them unconditionally and restore the children's
initial public histories.

## Prove a cycle model

Use `cycle:` alone when the contract is fully described by the outputs and
next state. A stateless selector can be proved with just its pin equations.
For example, [LaneSelector](../examples/formal/granted-selector.rspl) has one
input assumption and one output.

```rhombus
spec for rtl.LaneSelector:
  cycle:
    assume exclusive = !(enable_a && enable_b)
    observe selected = mux(enable_a, word_a, mux(enable_b, word_b, 0))
```

The proof reports `exclusive` as a condition. A parent such as
`RoutedSelector` must establish it from the actual wiring. A cycle-only
proof supplies timing evidence to parents and rspecsim. Add `transactions:`
when clients also need a monitor, protocol guarantee or public history.
If the cycle model declares an event, give its physical observation in
`refinement:` or supply a transaction sampler.

For clocked storage, relate the model state to registers or child state.
[ValidPipe](../flow/pipe.rspl) projects a valid bit and payload into each
reference slot. Its cycle proof checks exact delay and flush behavior
without a second copy of the shift history.

### Observation guards

An unguarded `observe` checks every sample. Input-only guards such as
`when !reset` are sampled directly. For a conditional `.bits` output with
an observed Boolean `.valid` on the same endpoint, the physical guard is
the validity pin's own guard combined with its **actual RTL value**.

```rhombus
observe egress.valid = !q.empty() when !reset
observe egress.bits = q.front() when !reset && !q.empty()
```

The checker proves both the validity prediction and agreement between the
two payload guards. Invalid payloads remain unconstrained. A custom
`care` clause overrides a default. Give an explicit physical guard for
other state-dependent observations, as [StallConsumer](../examples/formal/stalled-offer.rspl)
does for a remembered word. The checker still proves that guard agrees
with the cycle model.

### Exact register mappings and intervals

The [systolic array](../examples/rtl/systolic-array.rspl) uses both direct
register mappings and interval proofs inside `cycle:`.

For an exact transition, map **every** reference field to an RTL register
or a certified direct child's state. For example, a resetless delay uses:

```rhombus
cycle:
  state saved_word: Bits(4) initially arbitrary
  observe prior = saved_word
  next saved_word = data
  refinement:
    relate saved_word = "saved"
```

The checker compares outputs and simultaneous updates from arbitrary register
values. It also proves that sampling reset establishes every concrete seed.
`initially arbitrary` makes no reset claim for that Boolean or packed field.
Pass an explicit value to `step_spec`. The concrete replay driver and generated
C++ model use zero for unspecified power-up bits; that is not a hardware guarantee.
This also works with transaction-backed cycle models. For example, the
[offer register](../examples/formal/offer-register.rspl) resets validity but
relates the stored word to the register only `when occupied`. Its transaction
monitor still has a fixed initial history. Reset must establish that history
for **every** choice of the uninitialized word.

Before the cycle block, bind a direct instance with `child mesh: OutputStationaryMesh`, or a list of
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

## Packed output masks

A cycle output can specify which bits of a packed value the RTL must
guarantee. For a 33-bit record with a leading validity bit, the
[compressed expander](../riscv/rtl/compressed.rspl) uses

```rhombus
def mask = mux(decoded.valid, !Bits(33)(0), Bits(33)(2 ** 32))
observe expansion = decoded ~mask: mask
```

The mask has the width of the packed output. A one requires equality.
Here the proof always checks validity and checks the lower 32 bits only
when the spec predicts a valid expansion. The pin's whole-output care
condition remains true. Parent proofs see arbitrary values on unpromised
bits, shared across consumers. Execution still computes the entire word.

## Prove a leaf or a parent

A parent with an executable cycle model can declare both proof obligations
in one `spec for`, as in [QueuePairSeries](../examples/formal/queue-pair-series.rspl).
The two refinements use the same direct children and actual RTL wiring.
Inside the cycle refinement, `child.field` reads that occurrence's certified
cycle state. Inside the transaction refinement it reads the public monitor
history. For example, [BufferedArbiterQueue](../examples/formal/buffered-arbiter-queue.rspl)
uses two different relations for the same handoff.

| In the cycle refinement | In the transaction refinement |
|---|---|
| `relate pending = tail_fifo.q.concat(front.pending)` | `relate q = tail_fifo.q.concat(front.q)` |
| `relate output_valid = !tail_fifo.q.empty()` | The ordering contract makes no prediction about valid. |

The cycle proof checks reset, successor state, cared outputs and published
events using the child cycle models. Each occurrence has independent state,
even when two occurrences share a certificate. The transaction proof checks
the monitor separately. The runner returns evidence only after both succeed.

For repeated children, bind each occurrence in an elaboration loop.
[QueuedFork](../examples/formal/queued-fork.rspl) declares `children (sites): ShiftQueue`
and relates each recipient to its own queue.

```rspecl
for (site in sites, i in 0..n):
  history copy from (site).q: Seq(ingress.bits.type, 1)
  relate slot[i] = copy
```

The child must expose the named field with the declared type. The cycle
refinement reads the queue's cycle state. The same binding inside a
transaction refinement reads the queue's public monitor history.

[BroadcastReceipt](../examples/formal/broadcast-receipt.rspl) uses a computed
register name to check the parent’s bookkeeping for each recipient.

```rspecl
for (i in 0..n):
  register bit(rtl.due_site(i)): Bool
  invariant matches[i] = bit === (!fanout.slot[i].empty())
```

Register names and invariant labels must each be unique. A nested loop
can compute an entire label with `invariant (key) = predicate`, as in
[DistributionReceipt](../examples/formal/distribution-receipt.rspl).

In [LoggedTwoTagROB](../examples/formal/logged-two-tag-rob.rspl), the cycle
refinement adds only the recorder's state relations to the inherited ROB state.

```rspecl
register occupied: Bool
register tag: Bits(1)
register payload: Bits(w)
relate recorded = occupied
relate recorded_tag = tag === 1 when occupied
relate recorded_data = payload when occupied
```

`register` reads a register owned by this module. A guarded `relate` requires
equality only when the guard holds. Here reset clears the valid bit, so the
tag and payload can retain arbitrary bits until a retirement handshake.
The proof still checks the recorder's next state and all cared outputs.

A cycle refinement can also accompany a temporal `requires` contract.
In [CompletionQueue](../flow/completion-queue.rspl), the cycle model predicts
pin timing even when the environment returns a completion without a credit.
The separate exchange proof checks credit requirements and RTL assertions
on admitted traces. A parent with its own exchange requirement reuses the
same cut through its RTL for both proofs. Its children must provide cycle
predictions without current-input assumptions. This supports the registered
feedback in the [CHI backend](../chi/subordinate/memory-controller.rspl).

The ordinary wiring checker supports wiring, Boolean logic, packed comparisons,
binary muxes, bit conversions, resettable Boolean registers and resetless
packed registers. They require one clock and a direct reset to each
synchronous child. Every connected child output must be modeled. Outside
its care condition a pin can take any value, shared by all its consumers.

Both combinational and clocked children can have current-input assumptions.
The parent must prove these on the child's actual pins before relying on
its outputs, including during reset. In [RoutedSelector](../examples/formal/granted-selector.rspl),
the arbiter's grants establish the router's exclusivity requirement.
The router's outputs then establish the selector's requirement. The checker
rejects circular dependencies between assumptions. The parent exports only
its own input contract.

A transaction-only seal suffices for an ordering proof. To request only
that proof, omit the parent's cycle refinement.

For a cycle with a transaction monitor, `refinement:` can also check
individual edges. Bind `successor after from payload` after declaring
`register payload` to inspect its next value. `check name = predicate when guard`
must hold, while `cover name = predicate` must be feasible. Both include reset.
A reset edge can expose the projected pre-edge record; it must still establish
the new relation independently of any old invariant.

A nested `reference:` block checks the model over all legal states, without
assuming the physical relation. Read an `output` or `event` and its `.care` and
`.value`, or a `successor` state update. In [TwoTagROB](../examples/formal/two-tag-rob.rspl),
`inert complete_a when stale_a` proves that dropping a stale pulse leaves
every cared output, event and next state unchanged, with the other inputs
held fixed. The trigger must be feasible.

Proof hints describe how to check the contract.

- A leaf's cycle refinement relates physical registers to cycle state and
  identifies which physical outputs or events to check. Its transaction refinement
  can relate monitor history to cycle state. For a clocked leaf whose entire
  cycle and monitor histories have the same names and types, omit that second
  block to propose the identity relation. The runner still proves reset and
  preservation. Different histories require an explicit projection.
- A cycle refinement's `care` predicate may read pre-edge registers and
  certified child state. The [stall recorder](../examples/formal/stalled-offer.rspl)
  checks readback only while a saved word is live.
- Bind a directly owned RTL `mem` or `sync_mem` with `register memory storage`
  in a leaf cycle refinement or `local memory storage` in a private transaction
  refinement. Cycle bindings and asynchronous transaction bindings expose a
  `Vec` with the elaborated depth and element layout. For a synchronous
  1RW transaction refinement,
  [SyncRam1RW](../rhodium/std/sync-ram.rspl) reads `storage[watch]` with
  `def watch = watched_address(depth)` and binds the registered read result
  separately. A different depth or an ordinary index is an error.
- `watched_address(depth)` denotes an arbitrary in-range address, fixed
  across edges and shared by all references at that depth, including child
  contracts. Track writes only on a hit and remember the read hit until the
  response. The proof covers every address, one at a time, not independent
  pairs of addresses. In rspecsim, set `current_watched_address` once around
  the replay (default zero); one replay checks one address.
- A parent declares `child` or `children` at the spec boundary. Its transaction
  refinement reads their public histories and proposes a `relate` expression. For example,
  `relate saved_a = rob.saved_a when has_a && rob.done_a` takes its types from
  the child’s specialized public monitor, never its RTL registers or private
  requirements. Each occurrence
  has independent history even when two instances reuse one proof. The runner
  follows the elaborated RTL wiring and checks the relation at reset and across
  steps, as in [QueuePair](../examples/formal/queue-pair.rspl). A wrapper with
  one child named `queue` can use `forward queue` to prove it preserves that
  child's entire monitor and event batch.
  A parent adding its own history can use `forward_events rob` to check the
  forwarded child observations. In an edge check or cover, read a primary
  sampler's declared events directly: `req.present` is the handshake and
  `req.data` has the public payload sort. For events supplied by helpers or
  combined monitors, use `refinement as ev:` and read `ev.retired.present`
  or `ev.retired.data`. Both forms read the public monitor's existing event
  fields, not raw RTL pins. They cannot be used as state relations. Private
  implementation signals still require explicit witnesses.
  In a parent's edge checks and covers, a named child also exposes its actual
  RTL interface. For example, [CHIRam](../chi/subordinate/ram.rspl) reads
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
  register. Neither construct grants access to a sealed child's registers.
  In an exchange proof, `local phase from home.phase: Bits(4)` explicitly
  includes an **unsealed** subtree in the parent's RTL transition. The proof
  checks its assertions and next state alongside the sealed occurrences.
  [MiniMemory](../socs/mini-soc/main.rspl) does this for its Home while
  using only the RAM's public contract.
- An alternate monitor can use `under` to retain a declaration's input
  **assumptions**, not its guarantees. See [GatedCapture](../examples/formal/gated-capture.rspl).
  For an assumption spanning samples, see [stalled-offer requirements and suppliers](../examples/formal/stalled-offer.rspl).
- Use `requires exchange monitor` when legality depends on **both directions**
  of a clocked boundary. In [CompletionQueue](../flow/completion-queue.rspl)
  a completion may spend an earlier issue or one on the same edge. The issue
  is an actual RTL output, not an input assumption or the spec's prediction.
  The seal remains conditional until the runner proves the
  same batches on the actual connected pins from an unconditional producer seal,
  or a conditional parent proves the child's premise from its own exchange contract.
  A conditional bridge may use unconditional child seals: its relation reads its
  own registers, private requirement history, and declared public child histories.
  Input-only `requires` and exact forwarding retain their original restrictions.
  In the [CHI scheduler](../chi/subordinate/memory-controller.rspl),
  `requirement.read.unpaid` reads the scheduler's own premise history and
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
  history**, as in [CHISNTransactionSlots](../chi/subordinate/subordinate-slots.rspl).
  Write the `state` and `next` clauses once. Use `assume name = ...` for
  caller obligations and `guarantee name = ...` for hardware obligations.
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
  write `invariant issued_read = storage.pending === !history.due.empty()` directly.
  Reading `history.due` carries the enclosing monitor’s pre-edge prediction through
  the relation unless an explicit `relate due = ...` supplies a different mapping.
  The invariant must still hold at reset and be preserved on each step.
  Only the cells actually read through `history` get this default: a child’s
  field or a same-named register does not map an otherwise unmapped monitor field.
  [CHIRam](../chi/subordinate/ram.rspl) uses this to seal
  masked readback without exposing the SRAM issue port.
- At a child cut, proof ranges over **all** admitted choices, fresh at each
  occurrence and edge. For a trace client, `transaction-pin-machine` takes
  the seal, its exact RTL definition and public view. It returns an initial
  cursor and a step on directional pin maps. Prove the returned requester
  premise independently, then check the client conclusion for every allowed
  successor. In concrete rspecsim replay, `event_successors` advances a set
  of whole histories; an empty set rejects the trace.
- Declare a named trace theorem alongside the contract it uses.
  Trace parameter sorts may use the specialized ports, as in
  [OfferRegister](../examples/formal/offer-register.rspl)'s `payload_type(update)`.
  A top-level `theorem` exports its own name; a theorem inside a function stays local.
  For example, [ram.rspl](../chi/subordinate/ram.rspl) exports both the
  `CHIRam` contract and the `masked_readback` theorem. The
  [delivery regression](../examples/formal/tests/delivery-trace.rspl) checks a
  terminal handshake and a parent output. The direct form has this shape:

  ```rhombus
  theorem masked_readback from CHIRam:
    traces (...):
      // Build the symbolic transactions, then return a list of cases.
      [trace_case(~start: reset_edge, ~idle_between: idle_edge, ~steps: transfers,
                  ~terminal: response_edge, ~expect: returned === expected,
                  ~feasible_with: fields(~returned: expected))]
  ```

  `from CHIRam` selects the public contract and the RTL declaration bound by
  its `spec for`; the trace can use specialization parameters such as `config`
  without importing the RTL again. `(prove-design top masked_readback)` first
  proves `CHIRam` for that specialization, then checks the theorem using its seal.
  If you already have that seal, `(prove-design top masked_readback #:from seal)`
  reuses it. A mismatched seal is rejected without attempting a new proof. The theorem checks the
  terminal edge without stepping RTL. Each `trace_row` supplies public inputs and candidate outputs; nested
  `fields` use the elaborated RTL layout, with omitted pins driven to zero.
  The start edge must reset the subject. Any number of idle edges can precede
  each prefix or terminal edge. The predicate must hold for **every** allowed
  terminal response. The witness separately proves at least one such response for **every** input,
  without forcing the response used for safety.
  When testing an actual parent register or output, use `theorem name for rtl.Parent:` with a direct `child` declaration,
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
  Compare selected fields with `packet.matches(~txn_id: id, ~opcode: Rsp.Comp)`
  or construct a copy with `packet.with(~txn_id: id)`. Both check field names
  and types. Matching tests the selected fields from high to low in the packed
  layout, stopping at the first mismatch. Field names and bit positions come
  from the elaborated RTL. Boolean members
  are predicates; one-bit data members remain packed words. Slices, concatenation,
  and arithmetic produce raw bits. A conditional keeps a record layout only if
  both alternatives agree on it. Use `bits.into(layout)`
  to explicitly interpret such a word as an equal-width record. Use
  `word.field("type")` if a member collides with expression metadata.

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
`waiting.front().data`. See the [external CHI readback spec](../chi/subordinate/ram.rspl).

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
import the implementation's spec. [`shared_contract(build)`](../examples/formal/contracts/broadcast.rspl)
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
[`fifo_contract(capacity, width)`](../examples/formal/contracts/fifo.rspl) to require capacities
`2 * front_depth` and `2 * back_depth` (two and four words by default). The shared
contract samples `reset`, `ingress`, and `egress` on each child using
`fifo_events`. The parent joins the downstream history followed by the upstream
history to describe a FIFO bounded by their sum. The runner checks
this relation on the actual RTL handoff. The same declaration checks exact
backpressure and output timing against the four physical queues. A consumer
of its transaction seal can rely on FIFO order and capacity. It cannot assume
that `ready` is high whenever space remains or that every word eventually retires.

For the concrete model API, solver setup, supported RTL, and proof limits,
see the [formal engine guide](../rhodium/formal/README.md). Proofs here are
safety claims for the checked finite specializations, not claims over all
parameter values or clock domains.
