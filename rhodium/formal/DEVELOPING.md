<!-- Explains how to extend and validate Rhodium's Rosette-backed formal engine. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing the formal engine

Read the formal [README](README.md) for the public queries, assumptions, result
statuses, supported semantics, and fail-closed limits. This guide owns the
implementation and coverage workflow.

## Architecture and ownership

The formal engine is an optional consumer of verified public IR. It validates
the complete hierarchy, snapshots the supported structure, translates packed
values and operations into Rosette bitvectors, solves the requested query, and
replays any model concretely before returning it.

```mermaid
flowchart LR
  Subject["Verified design and explicit top"] --> Snapshot["snapshot.rhm<br/>closed supported hierarchy"]
  Query["FormalQuery input assumptions"] --> Preflight["preflight.rhm<br/>concrete checks"]
  Snapshot --> Preflight
  Preflight --> Engine["engine.rkt<br/>Rosette translation and solving"]
  Engine --> Replay["Concrete replay"]
  Replay --> Result["Equivalence result or counterexample"]
```

[`main.rhm`](main.rhm) owns the public Rhombus API and result construction.
[`snapshot.rhm`](snapshot.rhm) owns backend-independent traversal and immutable
input to the RTL solver boundary. [`preflight.rhm`](preflight.rhm) checks packed
types, operation shapes, decode domains, port compatibility and input constraints
without importing Rosette. Unsupported semantics carry source diagnostics;
malformed snapshots are errors. [`engine.rkt`](engine.rkt) interprets only RTL;
the symbolic spec interpreter consumes a separate format. Core, frontend, and backend packages must not import
the formal engine.

### Native specification execution

[spec.rhm](spec.rhm) constructs typed expressions, validates bindings, and
exports checked snapshots for both execution engines. Keep new operators as
typed data with defined behavior on partial inputs. The concrete path is
independent of the RTL graph and Rosette.

- [spec-cpp.rhm](spec-cpp.rhm) lowers a snapshot to a C++17 header. Standalone
  drivers and replay share the same generated leaf transition. In a composed
  tick the parent settles offers in dependency order and binds physical pins.
  Each occurrence has separate owned storage and stages its own pending edits
  from old state. Run every child transition and sample the external outputs
  before calling any child’s nonthrowing commit. A failure in a later child
  must leave all earlier children ready to retry the same edge.
- [spec-native.hpp](spec-native.hpp) supplies fixed-width arithmetic and
  bounded sequences. Initialize sequence constants as a single array prefix.
  Depth-one queues store a presence byte. For a simultaneous tail and append,
  check the append guard first, apply the pop to old state, check room, and
  only then demand the payload. Little-endian hosts can update two to eight
  byte-sized slots in one word.
  For standalone and composed ticks, select circular storage independently for each sequence
  deeper than eight entries with a fused pop and append and optional clear.
  Read scalar projections from any old queue. Keep a queue contiguous if a
  consumer needs its whole value. Stage ring edits and ordinary successor
  fields together, then commit only after all observations and event checks
  succeed. A rejected shared update guard skips commit but still samples the
  edge. Explicit-state replay keeps contiguous sequences.
- [spec-native.rkt](spec-native.rkt) uses a weak identity cache for live leaves.
  During a regression matrix, [the checker](../../rspecl/check.rkt) also keeps
  runners keyed by the complete checked snapshot. Both caches keep only the
  latest `current_watched_address` specialization per key because the emitted
  word index is constant. [Concrete replay](../../rspecl/replay.rhm) groups
  the missing cycle leaves, samplers and monitors of one trace into one C++
  translation unit. Each entry point has its own namespace and layout.
  All adapters in the batch retain the library until the last adapter dies.
  Keep state, histories and proof evidence out of both caches.
  The explicit-state adapter encodes maps into per-call buffers
  with eight-byte sequence counts. For compositions, Rhombus requests each
  settled offer and child transition separately. An undefined sample or edit
  eliminates only that alternative during relational replay. A violated
  assumption carries its index in the sorted predicate names across the FFI.
  Keep it distinct from both undefined operations and malformed bindings.

#### Lowering invariants

Flatten nested wide concatenations into writes to a single packed result.
Evaluate leaves high operand first to preserve failure order. Place the low
operand at bit zero and keep unused bits of the last byte clear.

For standalone headers, `owned_snapshot` retains the axes of vector outputs.
The emitter may group one vector or matrix of distinct state fields into a
contiguous array. Check every lane's expression and input slice against the
same indexed body. Each update must be total and can only read its own
cell, scalar state and inputs. An irregular or dependent update keeps the
ordinary scalar path. Named replay and symbolic snapshots keep their
individual fields.

Sample the old array before commit. Once all children have succeeded, run
the loop in place with the settled inputs and old scalar controls, then
commit the staged scalars. A hold can skip the loop. An explicit transition
into separate storage must still copy held cells. Each edge computes its
own updates regardless of when the output is next observed.

Only share expressions that are total after input validation. A guard may
justify a fixed slot read when it proves the corresponding input or old-state
sequence has enough live elements. Inactive slots are initialized but may be
stale. Check every grant path before eliminating an empty or full check.
Boolean operations and small selections can evaluate both sides eagerly only
when doing so cannot introduce errors. Split deep subexpressions into sibling
lambdas called at the original demand sites, so skipped branches stay lazy.

A common update predicate may be evaluated once when every rejected update
holds its own field. A successful conjunction establishes both operands.
Simplify event guards after sampling outputs and reuse payloads only under
their proven care conditions. An outputs-only tick can skip a remaining event
only when evaluating both guard and payload is total.

For small models, inline both `tick()` and `tick_outputs()` through `advance`
and the leaf transition. Estimate work during scalar discovery so repeated
references do not charge for a shared expression's entire tree.
Count input and state widths, assumptions and event expressions. Charge a
ring for its pending metadata and one payload, independent of capacity.
For compositions, include wiring and every child occurrence in the budget.
Leave inlining above the budget to the host compiler.

[The RSPECL reader and language profile](../../rspecl/language.rhm) expose
[spec-dsl.rhm](spec-dsl.rhm) to `.rspl` authors without loading Rosette.
The profile handles `spec for` in two Rhombus contexts: a module declaration
exports the generated constructor, while a local definition only binds it.
Both expand through the same constructor builder. Ordinary helpers retain
Rhombus export rules. Collect shared bindings and child occurrences once,
then expand `cycle:` and `transactions:` in that order. The enclosing block
determines the meaning of `refinement:`. The presence of `cycle:` selects
output checking even when a helper supplies the entire cycle model.
An RTL-bound contract also forwards its declaration's boundary in its namespace.
`theorem name from Contract` uses that binding to specialize the trace and
the contract's value to select the public view. Neither is a substitute for
the exact specialization's proved seal.
For `spec for rtl.Name`, both circuit forms use the declaration's namespace to supply
scalar input and output, interface, indexed interface, and non-private parameter names at expansion time. RSPECL
introduces lexical bindings in the spec's scope; model construction checks
the actual top's family identity before reading its ports or configuration.
Parameter references read retained scalars or explicitly exposed configuration
fields. The boundary adapter resolves dotted paths in the detached field tree;
ordinary scalars enter model construction, not host objects or solver reads.
An unused type descriptor or function never enters the model.
Keep nondeterministic monitor choices separate from event properties. The
implementation proof resolves every choice with a total, checked sampler on
the actual cut. A child cut instead creates fresh choices per step; never
store the resolver in a seal. The [readback trace theorem](../../chi/subordinate/ram.rspl)
declares symbolic transactions, a terminal DAT predicate and a separate feasibility witness.
The [trace checker](../../rspecl/trace-proof.rkt) discharges the requester premise and
checks every admitted continuation on CHIRam's public pins without an RTL cut. The width sweep
belongs in [the suite](../../chi/subordinate/formal.json); check cycle timing
in the [rsim fixture](../../chi/tests/rsim/chi-ram.cpp).
Exercise safety and feasibility separately in the
[delivery trace regression](../../examples/formal/tests/broadcast-traces.rspl).
Refinement checks and covers read `event.<name>.present` or `event.<name>.data`
in edge IR. Register these inputs on property access using the public monitor's
projection, never a diagnostic sampler, private witness, or state-only relation.
The concrete replay discards an alternative for a false
verdict or an undefined operation, not for a malformed schema.
[The RTL boundary adapter](../../rspecl/rtl-boundary.rhm) projects each
interface direction record into logical member names. Cycle expressions read only
inputs; outputs are prediction targets. An `events` block instead binds scalar
ports and endpoints through its own two-direction reader. For nested interfaces,
follow the declared member types and physical directional layouts back to the
original pin. A record-valued payload is data, not another endpoint. Register a
dependency at leaf access, not when binding the group or array. The leaf proofs
pack and unpack the actual library ports in declared record order. Explicit `ignore` excludes
an output from the leaf guarantee, never from the RTL itself.
The frontend does not import RSPECL, and the spec body is not scanned for
unbound names. The profile neither elaborates a second module nor passes one
into the behavioral model. [port-types.rhm](port-types.rhm) checks observation
names and sorts. All sampled data inputs remain in the schema, even unused ones.
The DSL collects named declarations and rejects duplicate fields before assembling
the maps. Emit each right-hand side at its original lexical site: a later
`let` must not change an earlier output. Rhombus expands expressions,
operators and helper calls, including imported bindings. Only their resulting
typed IR crosses the interpreter boundary. The [surface tests](../../rspecl/tests/spec-dsl-test.rspl)
exercise a separately imported helper, lexical shadowing, host short-circuiting
and partial sequence reads; the proof bindings use the same model unchanged.

Cycle and monitor bodies share the lexical `state`/`next` lowering. A sampled
`when` chain expands to an ordinary mux per target, with a pre-edge hold for
every omitted assignment. Preserve arm priority and duplicate-writer checks;
neither the interpreter nor the solver needs a conditional-statement opcode. For a
`monitor:`, lower referenced event properties to private spec inputs, emit every guarantee as an
always-present Boolean output, and guard each update with their conjunction.
Keep this in the language profile: both rspecsim and Rosette already implement
guarded evaluation. The sampler, the translation from sparse sampled events to
typed batch fields, and the decision to issue proof evidence remain separate.
Resolve monitor event properties against the specialized sampler before
lowering the monitor. Infer the payload sort from that event, not from a
second annotation. Pad each payload by its own presence. Cross-event pairing belongs in ordinary
monitor guarantees and must not become a premise or a sampler definedness check.

Inline monitors inherit only the primary event scope; lower implicit and explicit
selection through the same monitor builder. At a named child cut, resolve direct
history references against the actual occurrence’s public state sorts before
building relation IR. Merely requesting a public transaction view must not
resolve a child occurrence. Evidence identity and induction remain runner checks.

Bind sampler helpers at the physical boundary and pass typed expressions and
endpoints to ordinary functions. Resolve member reads in the caller’s scope:
`retire.bits` may be a physical output inside a sampler, but remains illegal
as a cycle input. A detached monitor supplies its own directional public
signature and uses the same helper. Keep these bindings out of the solver.

At a shared-contract cut, the boundary binder constructs an expected view
from the actual child's public ports. The issuer compares it with the
unconditional seal for that definition: compare the complete sampled batch
and monitor snapshots, pin directions, and published events,
excluding private refinement hints. Keep the ordinary spec-identity path
separate. The [receipt regression](../../examples/formal/tests/broadcast-traces.rspl) exchanges
physical seals and also proves a weaker monitor on the **correct** physical
child; those are distinct admission failures.

### Symbolic specification step

`spec_snapshot(model)` copies the checked input/state schemas, typed expressions,
care predicates, input assumptions and updates. The internal [spec-engine.rkt](spec-engine.rkt)
entry point `symbolic-spec-edge` consumes that snapshot and returns one edge
from fresh pre-edge state and input terms, **not** a run from `model.initial`.
Its `legal` predicate excludes out-of-range sequence counts only. Use
`spec-input-assumptions` separately: the same predicates are premises at a
conditional leaf and proof obligations at its parent. Sequences
use a bitvector count and fixed scalar slots; only the live prefix is meaningful.
The result has separate output/event maps of (care, value) and simultaneous
next-state terms. Compare presence first and payload only when present.

The separate `defined` predicate covers every executed partial operation,
including reads in care predicates. Inactive operands of a conditional or
short-circuit conjunction incur no obligations. Do not assume `defined`:
ask whether any legal edge violates it before comparing values. The
[FIFO table](../../examples/formal/tests/queue-traces.rspl) calls the concrete step for every legal row and
the solver checks coverage, definedness and agreement over arbitrary padding.

### Register-transition foundation

The solver-free [transition planner](transition-plan.rhm), also exposed by the
engine as `prepare_transition_snapshot(snapshot, clock)`, lowers a
verified single-clock hierarchy once. It expands each register occurrence into
a synthetic current-state input and next-state output of a combinational
snapshot; the existing packed interpreter owns all arithmetic and aggregate
semantics. Resolve instance ports lazily by value, not by eagerly evaluating all
child inputs: feedback through a child register must not become a false
combinational cycle. Retain outputless instances, unused partial operations,
and occurrence/source diagnostics. Unsupported operations fail before lowering.

Index sparse IDs within each definition and table. Keep the ordered rows for
traversal and diagnostics. A transition plan retains the validated flat index
across steps. Symbolic evaluation and concrete replay can share structural
indexes, but each occurrence and sample needs fresh bindings and value caches.

`transition_registers(plan)` returns deterministic descriptors keyed by
`Top.instance.register`. `symbolic_transition_state(plan)` creates independent,
unconstrained bitvectors for every register, including resettable registers;
`symbolic_transition_inputs(plan)` creates fresh data/reset samples, excluding
the selected clock. These are internal solver objects, not authoring values.

`step_transition(plan, state, inputs)` requires complete, exact-name assignments
with packed naturals or exact-width bitvectors. It returns pre-edge outputs and
a separate simultaneous next-state map, without mutating the plan or prior
state. Reset selects the reset value only on that sampled edge. There is no
implicit initialization, reset prefix, input forcing, or clock waveform: one
call means one rising edge of the explicitly selected top-level Clock. Only
structural clock aliases are admitted.

Single-writer asynchronous-read memories follow the same pre-edge sampling rule:
expose one unconstrained state word per address; commit an enabled write only
in the successor. Reset does not initialize RAM. An out-of-range read yields
a fresh unconstrained word, and an enabled out-of-range write leaves the bank
unconstrained. For a synchronous shared 1RW port, the stepper also allocates
one resetless sampled read word. An enabled read captures the pre-edge cell;
a write or disabled edge makes that sample unconstrained. Mask bit zero controls
the least-significant granule. Reject separate synchronous read/write ports and
non-aliasing clocks. The [transition regression](../std/tests/formal/sync-ram.rspl) checks masked writes with five-bit granules.
The [transition oracle](tests/transition-checks.rkt) proves the one-edge projection against the full model at depths 1–5,
coupling only the unspecified successor values.

For RTL exchange induction, `#:watch-sync?` retains one storage word per
shared synchronous port plus its independent sampled read result. Use the
spec engine's `watched-address` for the projection and every history at
that depth. It is a free constant, not a pin, choice or premise. Unused
address encodings map to zero, leaving all real addresses reachable.
A miss preserves the word on a legal write and permits arbitrary read data;
an invalid enabled write may corrupt the word. This overapproximation is
sound for safety: every full edge has a corresponding projected edge.
Do not share storage or unspecified samples between occurrences. The
ordinary stepper still enumerates all cells for concrete and differential use.

The [CHI readback theorem](../../chi/subordinate/ram.rspl) checks byte masks,
adjacent addresses and overlapping snapshots at the system boundary.
For relational checks, `step_transition` accepts `#:unknowns` with one
exact-width value per unspecified sample. Allocate these independently on the
implementation side before coupling corresponding model choices; setting them
all to zero is appropriate only for a concrete replay.

The step also returns obligations for partial operations and clocked assertions,
including in outputless children. Each assertion must use the selected clock;
it samples `!guard || reset || condition` before register updates, even when
only its successor state would satisfy the condition. The obligation carries
the label and original occurrence diagnostic; a false assertion is returned,
not assumed. `transition_step_validity(step)` conjoins all obligations; it is
**not a proof**. Concrete invalid operation domains are rejected. The public
combinational query API retains its existing restrictions.

### Standalone synchronous transitions

The [transition checker](../../rspecl/cycle-proof.rkt) consumes the same
occurrence bindings as the transaction runner. Keep exact transition
evidence private: an interval proves boundary-to-boundary behavior and
cannot substitute for an unconditional one-edge child. Child offers use
`spec-pin-at` before drivers settle. Check reset from unconstrained old
registers; never substitute concrete replay seeds for symbolic state.
Keep the delay and pulse mutants in the [discovery tests](../../rspecl/tests/discovery.rkt)
and the array matrix in the [example inventory](../../examples/formal/formal.json).

### ShiftQueue refinement by depth

The shared [run-local checker](refinement.rkt) takes a completed definition,
its executable spec, the interface naming function, and an independent
observer. It snapshots the definition and spec itself. A clockless leaf is
checked over every input sample allowed by its spec. For a single rising clock and active-high
sampled reset, supply a state relation, not a premise: the checker builds the
reset and preservation domains and requires them to be feasible. Reset starts
with unconstrained RTL state and must establish both the declared spec start
and the relation. Both phases discharge RTL obligations, spec definedness,
cared physical outputs and event agreement. Callers own the interpretation of
care and transfer events and the abstraction relation. Only input assumptions
in the matched leaf contract can restrict external traffic. A counterexample, unknown, or ambient constraint
cannot mint a result.

Check feasibility even when every goal simplifies to true. By default, one
unsatisfiable query for a violation of any goal proves the whole batch.
Otherwise check each goal in order for a named failure and witness. Keep
admission of conditional siblings separate so a sibling cannot supply its
own premise.

For a self-contained Z3 violation query, [the term rewriter](refinement-terms.rkt)
can shorten opaque payloads before solving. Analyze the premise and violation
together. Align field boundaries through concatenations and slices in both
directions, using one layout per word width. Fields of at least 64 bits
that flow only through wiring, selection and equality can use symbolic IDs.
For each field length, count every independent input segment, including
repeated fields in one record, and reserve zero. This gives enough IDs
to encode every equality and disequality pattern in a concrete assignment.
Allow equal inputs to share an ID.

Keep the original query for wide arithmetic, nonzero wide literals,
quantifiers or excessive fragmentation. Only an unsatisfiable reduced
query discharges a violation. Retry satisfiable or unknown results at full
width to preserve witnesses and diagnostics. Feasibility checks and
separately retained premises always use the original widths.

The RSPECL runner shares a lazy Z3 session across a root certification and
its recursive child proofs. Pop every complete query before returning its
answer. For large monitor steps, [transaction induction](transaction-induction.rkt)
exposes projection validity, invariants and cared fields separately. When
at least 32 nontrivial goals remain, including a successor part, the
[checker](refinement.rkt) opens a private `solve+` session with the configured
options. Keep the feasible premise asserted and push and pop each negated
goal independently. Only the premise may carry over between goals. Preserve
the `successor` failure label and identify the failing part in the diagnostic.
Release each session on return or exception. Standalone checks and other
solvers continue to use ordinary `solve`.

[The term rewriter](refinement-terms.rkt) returns an equivalent claim and
a candidate to try first. The checker owns solver sessions, exact retries
and failure reporting. For each goal in a large step, the rewriter forwards
packed projections through selections. When every slice comes from the same
selected word, selecting between projected alternatives lets Z3 reuse
old records from the relation. Preserve slice order, selection guards and
live-slot conditions. Leave mixed-source records and the premise unchanged.
Cache rewritten terms only for the duration of the phase.

For a forwarded goal, the checker can first try a sufficient condition
for equality of selected records. It follows one guarded old-state binding
per path and matches payload slices through equalities from the retained
premise. A disjunction supplies only equalities shared by every alternative.
The solver must prove the applicable guards and equality of the remaining
fields. Bound the comparison of selection trees and strengthen only positive
equalities. On a satisfiable or unknown result, retry the exact goal before
reporting a failure or extracting a witness.

For a large step's successor checks, the checker can also prove one new
positive masked-word equality using an arbitrary byte. It groups expressions
in lane order, lifts common selections and mask tests, and shares a fresh
symbol for each distinct list of remaining expressions. A concrete failure
extends to an abstract failure by choosing a differing byte and assigning
every symbol its entry at that index. For packed aliases, an original
equality implies agreement on the projected data and mask at the same index.
Keep that implication conditional even when the equality appears in the
premise.

Project only one equality per goal. A word that mixes two snapshots can
match one of them at every byte while matching neither as a whole. Keep
other alternatives and negative occurrences exact. Limit speculation to
byte-aligned words of 128 through 1024 bits and bound the number of
projections. Retry the full goal on a satisfiable or unknown answer.

[ShiftQueue's spec](../../examples/formal/shift-queue.rspl) owns the private RTL
encoding. The `refinement:` in `cycle:` builds two stateless IR expressions.
The state projection and its invariant read registers. The care predicates read
physical pins. The [design runner](../../rspecl/runner.rkt) checks these at reset
and preservation, separately samples actual event pins, and derives the transaction
seal only after the cycle check succeeds. It has no knowledge of queue slots or depth.
The [leaf replay](../../examples/formal/tests/queue-traces.rspl)
checks a corrupt payload against the same reset prefix in RTL and rspecsim.
The [negative cases](../../examples/formal/tests/queue-negatives.rspl) weaken the
cycle payload care predicate and supply a bad history projection. Neither modification may certify the FIFO monitor.

For a parent with both a cycle refinement and a child-based transaction refinement, the
[language](../../rspecl/language.rhm) wraps the composition plan with the
cycle check. The runner resolves the child choices once. Each returned seal
can carry independent cycle evidence for that exact definition and member
layout. Cache the result only after both checks succeed. A transaction-only
proof or a projected monitor cannot fill a missing cycle certificate.

Resolve computed child names against the same certified cycle schemas as
lexically named children. Qualify each read by occurrence, even when several
sites reuse a single certificate. Collect computed parent register names and
invariant labels across all iterations before merging with static declarations.
The [binding tests](../../rspecl/tests/spec-dsl-test.rspl) check collisions,
missing occurrences and incorrect state types.

`prove-composition` calls `bind_occurrences` on the actual parent wiring.
Check the typed child models against the certified snapshots before using
their schemas to lower the parent's relation. Require a shared clock and
reset for clocked children. [Prove conditional inputs](#discharging-a-conditional-childs-inputs)
on the same wiring before relying on the fully connected edge.
`wired-edge-at` settles outputs in dependency order and shares each uncared
pin across its fanout. Allocate fresh state per occurrence and for the
parent's own registers. Check reset from arbitrary legal child states and
arbitrary local bits, then preservation from related states. Definedness,
successor legality, output care and event agreement are goals.
For a parent with a temporal requirement, `check-rtl-exchange!` already
steps a snapshot cut at the declared children. Reuse that step for the cycle
check. Attach fresh child cycle states to the same connected inputs and
constrain each open output only where the certified child cares. This
handles the scheduler's local arbiter and registered return path without
opening either completion queue. Prove definedness and cycle predictions
independently of all protocol verdicts. Keep assertions in the exchange
proof under the declared requirement. A monitor-only seal cannot supply
the child equations.

[`check-cycle-monitor!`](refinement.rkt) admits the exact certified cycle
definition and member layout, then steps only its certified cycle snapshot.
Each sampled output gets one shared physical value, arbitrary outside care.
The spec constructor returns the same public view plus a private state-only
IR model when the issuer requests `~cycle_derivation`. Lower `relate` and
`invariant` in the cycle's lexical scope; rebind state references, reject pins
even in care predicates, and match source sorts to the **certified** cycle model.
Never use a freshly constructed cycle model as proof evidence. Every monitor
uses its bound dense sampler and typed projection, including ShiftQueue.
Capacity and word width are parameters of its RSPECL monitor, not interpreted by the issuer.
The four-argument low-level derivation still accepts explicit checked projections.
When a general monitor is derived under input assumptions, retain the exact
named predicate IR from the certified snapshot in the seal. Never evaluate a
conditional guarantee as a standalone event step. At a transaction cut, bind
its premises to the actual occurrence inputs and prove them before using
**that occurrence's** verdict. Each open output is a fresh source net shared
by its sinks. Trace the free nets in each wired predicate to their owners,
recursively admit those owners, then prove the predicate under their public
step verdicts on these same pins. Use arbitrary legal histories, not the parent
relation. Reject a visit back to an occurrence being admitted.
Clockless monitor sites are open nets, never scheduled cycle actors; issue
their stateless seals by checking every named guarantee on a symbolic sample.
Reject wrong occurrences and combinational cycles. Whole-batch forwarding uses
the identical public monitor and fieldwise symbolic equivalence, so it needs
neither a gate-state projection nor a new monitor induction at the parent.
For a different parent monitor, `prove-transaction` passes the admitted
combinational sites to the same pin check before using the dependent monitor.
The one-bit capture regression relates only the child's public `previous` word
to the parent's zero flag. Raw double grants must fail the named pin check;
an inverted relation on good wiring must fail reset initialization instead.
Keep the two-transaction version independent: its weak producer must pass
admission and fail the parent's readback guarantee, while duplicated grant
wiring fails admission and replays in rspecsim.

For an adjacent-sample monitor, reuse the unconditional cycle evidence from
the source declaration, including a composition with child proofs. Reject
any unresolved input or temporal requirement before deriving a monitor.
Check reset from arbitrary legal cycle and
monitor state, then step the certified cycle twice with independent inputs.
An admitted first edge is the induction hypothesis; every second edge must
pass, including reset and the handshake that ends a stall. Keep off-care
output values arbitrary. Allocate independent old states for the required
input monitor and the public receipt, and step both on the same physical
sample. Bind `requirement.field` reads to the input monitor's old, successor, or
declared initial state for the corresponding relation check. Reset must be
admitted without assuming the relation, restore the input monitor's own
initial state, and establish the relation. An admitted active edge must
preserve it. Never add required history to the child state exported at a
parent cut. To discharge the requirement, require an unconditional supplier
of the identical monitor, direct clock/reset, and fieldwise equality of the
independently sampled batches *before* using child verdicts. Alternatively,
an exact-receipt forwarding wrapper may retain the requirement: compare its
external input batch to its child's actual input batch on unrestricted pins
before admitting the child. Match the full requirement monitor (including
initial state and updates), verify receipt forwarding separately, and seal the
wrapper's sampler, not the child's. The [shared proof command](../../tools/rspecl-prove)
gets the cycle proof source, input requirements, forwarding occurrence and supplier
link from [RSPECL](../../examples/formal/stalled-offer.rspl). The [regression](../../examples/formal/tests/offer-negatives.rspl)
substitutes a real FIFO-only contract on the same queue, checks that it cannot
discharge stability, and replays stall-only payload faults in RTL and rspecsim.

For conditional forwarding, take the named, input-only predicate snapshot
from the bound parent declaration. Evaluate it on external pins only, check
reset and non-reset feasibility separately, and use that domain for wrapper
definedness, child admission and forwarded batch equality. Seal exactly those
predicates. For `forward` with declared input assumptions, the runner passes
the wrapper declaration to the checker; a bare transaction view requests an
unconditional proof. The [gate regression](../../examples/formal/tests/capture-derivation.rspl)
checks the double-enable witness when the assumption is omitted and verifies
that an additional child premise also applies on reset.

For general monitor induction, the runner passes the parent's own assumption-bearing
declaration, or the monitor-only refinement's explicit `under` source, to
`prove-transaction` via `#:under`. Bind it to the actual top and extract only
its checked input predicates. Seed the joint child-step domain with the
allowed parent inputs returned by the pin check; reset, preservation, side checks
and coverage must all use it. Seal the snapshot only after induction succeeds.
The one-bit gate projection retains the exclusivity premise. The outer
regression cannot recover an exact nonzero word from the zero bit.

Cycle derivation and hierarchical monitor refinement pass their state projections
to the [same induction](transaction-induction.rkt). Reset establishes the relation without a related-old
premise. Active edges must preserve it; definedness and the sampler domain
are goals, never premises. The [capture regressions](../../examples/formal/tests/formal.json)
check an inverted initial relation and a sampler that substitutes the losing payload.
For a public event theorem the [runner](../../rspecl/runner.rkt) uses
only the contract's admitted transitions. A fresh choice can mark any
arrival. The observer advances on public events; only its invariant can
refer to public history. Never assume the guarantee or a cover condition.

Run `moon run rhodium:formal-test` to reproduce the proof. A failed induction
query alone is not a trace from reset. For the faulty leaf, the test obtains a
SAT payload mismatch at a singleton, reaches that queue with a real enqueue,
and replays the solver's final input through RTL and rspecsim. It checks the
first differing observation and that the same trace passes on the correct leaf.

### Two ShiftQueues in series

[QueuePair](../../examples/formal/queue-pair.rhdl) instantiates the same verified leaf
definition twice. Each occurrence gets independent public history,
even when both reuse exactly the same seal. The shared clock, reset and
handoff come from the elaborated parent. The live FIFO is downstream
history followed by upstream history. Private storage is not visible.

The [FIFO spec](../../examples/formal/contracts/fifo.rspl) owns the event semantics.
It reads `.bits` and `.fire()` on sampled endpoints. The event boundary checks
physical pin roles and returns `PinEvents(top, sampler)`; multi-lane exclusivity
is a replay check and a proof obligation, not an environmental assumption. The proof engine does not interpret FIFO endpoints.

Keep the correct [QueuePair refinement](../../examples/formal/queue-pair.rspl)
with its RTL. The [shared proof command](../../tools/rspecl-prove) elaborates
the requested specialization and supplies it and its spec to the runner.
The [queue regressions](../../examples/formal/tests/queue-negatives.rspl) exercise
the handoff, wrong specialization, history order and capacity.
At each depth the runner uses the matching ShiftQueue seal twice, specializing the expected child view at each
actual RTL occurrence. The two child histories are independent. QueuePair
uses the extracted RTL graph without asserting exact drivers. Keep the ready
and payload mutants as failed induction obligations, and the valid-gated ready
variant as a passing transfer-preserving change. At depth two, the mask is the
same width as the payload: driving `head` from `b.mask` must fail because the
child contract does not expose that output, not because of a width mismatch.
Extract the wiring and check the clock/reset of each clocked child on the
top being proved, even if the caller supplies a view previously bound to good RTL. The
[transaction induction](transaction-induction.rkt) opens all declared occurrences
on one actual wire graph, interprets only parent-local RTL, and checks the same
reset and preservation obligations for QueuePair and [two parallel monitors](../../rspecl/tests/parallel-monitors.rkt).
The generic path samples the public batch and steps each child's sealed monitor.
It evaluates the authored relation on the child histories and must establish an empty projected successor on reset and a defined, bounded
projection and legal public transition on every admitted non-reset edge. Reversing
the two histories must fail preservation even when every wire is correct. Run
the [ordered_pair theorem](../../examples/formal/queue-pair.rspl) through the generic runner.

[QueuePairSeries](../../examples/formal/queue-pair-series.rspl) uses two
shared FIFO contracts. The [example matrix](../../examples/formal/formal.json)
selects the actual child implementations at the front and back sites.
Its ordering theorem uses the same observer with twice the sum of the two
depths. The default six-word replay checks both early backpressure and
a full drain; neither transfer-only contract promises immediate readiness.

The [depth-one replay](../../examples/formal/tests/queue-pair-trace.rhm) steps rspecsim on the extracted
wiring and sends the same eight input samples and cared pre-edge observations to
the [native RTL driver](../../examples/formal/tests/queue-pair-replay.cpp). It checks refusal during
an internal handoff, successful retry, and ordered drain. This replay runs in
`moon run rhodium:formal-differential-test`. The QueuePair ordering proof
uses only the children's public contracts.

### Two-input fixed-priority arbiter

The [standalone Arbiter proof](../../examples/formal/arbiter.rspl) compares the clockless Flow circuit
`Arbiter(Bits(2), 2)` with its [stateless spec](../../examples/formal/arbiter.rspl).
Use the same physical-pin observer as a clocked leaf, but call the combinational
checker without a state relation. In the cycle refinement, inputs are available
lexically and `pin` binds an actual output. An explicit `event` map must
match every cycle event's name and payload sort; its values and presence are
proof goals. Without such a map the runner samples the existing view as before.
Only after this succeeds may the clockless cycle certificate establish the
stateless public monitor. The [independent pin oracle and replay](../../examples/formal/tests/capture-derivation.rspl)
check both lane orders. The [ArbitratedCapture proof](../../examples/formal/gated-capture.rspl)
uses the arbiter and gate transaction seals for exact-word and one-bit readback.
It also proves one-bit readback from a gate that exports only that bit.
The [regression](../../examples/formal/tests/capture-derivation.rspl) rejects exact readback from this weaker
child contract. It replays the raw-request witness at the gate pins.
The `inverted-capture` case checks that reset cannot establish an inverted one-bit relation.
`combinational_sample(snapshot, pins)` accepts exact-name, exact-width
bitvectors or fitting naturals and returns outputs and partial-operation
obligations, including those in child instances. Combinational preflight
rejects state. Prove these obligations even on idle samples; the proof never
assumes mutually exclusive requests or that the output is ready.

Both input ready signals and output valid are always observed. Data and chosen
index are observed whenever valid, including under backpressure. Events are
actual handshakes; exactly one input supplies each output transfer, and stalls
consume neither input. The negative fixture swaps the physical priority lanes
and maps grants back to external lane identities. Replay the solver's actual input sample on both wirings. The exhaustive pin
checks separately cover contested transfers with different payloads.
The proof is part of `moon run rhodium:formal-test`.

### Discharging a conditional child's inputs

The [selector contracts](../../examples/formal/granted-selector.rspl) use
the same runner as the rest of the [example matrix](../../examples/formal/formal.json).
The arbiter guarantees exclusive grants, which discharge the router's
assumption. The router then supplies exclusive routes to the selector.
Check each occurrence independently even when its definition is shared.

For cycle proofs, `admit-cycle-inputs!` checks the union of the reset and
preservation domains. Only preservation may use the old state relation.
In each round `wired-sample-at` leaves one fresh value per output of each
unproved occurrence, shared across its fanout. Reconnect a child only when
all its input predicates hold for every choice of those values. Reject a
round with no progress. Neither settled-edge definedness nor a child's own
premises may narrow the query. Check definedness on the final connected edge.

The transaction checker independently discharges the same predicates
using the immediate sources' public monitor verdicts. Both paths reject
mutually dependent grants.

The [selector regression](../../examples/formal/tests/capture-derivation.rspl)
duplicates a routed grant to violate `lanes/exclusive`. Replay the cycle
counterexample's external requests and swap value on both wirings. The
transaction counterexample describes a local router output sample.

For a clocked leaf, conjoin the same current-input predicates with both phase
domains. Reset must be feasible and establish the relation without assuming
it; preservation must be feasible from a related state with reset *deasserted*.
Putting reset in the guard is an author decision, not an implicit exemption.
The registered selector regression removes the guard to expose a bad successor
and tries reset-only and non-reset-only guards to check phase non-vacuity.
At the parent cut, the relation mentions the stored word in the child's spec,
never its RTL register. The duplicated-grant witness replays after a sampled
reset, and changing only its reset bit makes the same enables legal.

The GatedCapture regression uses only registered-selector evidence inside the
wrapper, then only arbiter and wrapper evidence outside it. Removing the
wrapper premise fails the inner child check. The one-bit projection retains
`capture_exclusive` and cannot justify exact nonzero readback. The raw-request
fixture reports `gate/capture_exclusive` on the bad edge and replays the same
two requests with capture disabled and with reset asserted.

For an explicit public-view projection, `project-transaction` in
[`rspecl/proof.rkt`](../../rspecl/proof.rkt) accepts only an issued seal on
the same definition. Sample both total pin-to-batch functions on one fresh
pin record. Assume only the source's admitted step; check the target's named
verdicts, definedness and successor. Clocked projections reuse the ordinary
reset/step induction on source public history; clockless projections have
no history. Carry the original current-input and temporal requirements
unchanged. Do not substitute a target's private hints, replay its RTL, or
relax the exact-match rule at a consumer.

For a leaf with a temporal requirement, check the actual clocked RTL step
(including active assertions), public monitor, and private requirement history
in one reset/preservation induction. A leaf can name private implementation
registers relative to its root; a parent's cut still cannot read through a
sealed child. Ordinary `requires` may read only inputs. An explicit `requires
exchange` also samples actual physical outputs; do not substitute the spec's
predicted outputs into an assumption. At composition, prove batch equality
on open wiring **before** using either child's verdict, and require an
unconditional supplier. The [completion regression](../../flow/tests/formal/completion-traces.rspl)
checks depths 1–3 in both pipe modes, a miswired supplier and an early
reservation release. In the bridge induction, replace each sealed occurrence
by unconstrained output pins and the actual RTL input drivers. Apply its
public monitor there. The FIFO relation alone opens the register or RAM bank;
it proves that the write pointer follows the live prefix from the read pointer.

For a conditional parent with conditional children, keep occurrences independent.
Resolve `child.requirement.field` against the premise schema of that occurrence.
Within an occurrence, keep public and premise histories separate unless
`monitor exchange:` requests sharing. Before sharing, require identical
sampling, schemas and initial values, then prove successor agreement from
one arbitrary common pre-state on every jointly legal edge. This lemma
permits sharing the **old state** during admission, never the current verdict.
First prove all child premises on
open pins, using only the parent's admitted exchange and the old inductive
relation on active edges. A sibling seal that is unconditional at these pins
may supply facts (for example, one-edge metadata retention). Never include
any still-conditional child's same-edge verdict in that query. Then use the
discharged contracts to check the parent and successor
relation. Cut only the declared sites; evaluate stateless glue and its active
assertions as RTL. The [scheduler configurations](../../chi/subordinate/formal.json)
check unequal lane depths under reordered returns and independent response stalls.

### Arbiter feeding a ShiftQueue

The [example RTL](../../examples/formal/arbiter-queue.rhdl) owns the wiring and port
signature. Payload width specializes both leaves. The parent's requested
depth is retained automatically and forwarded to the FIFO. The
spec reads that parent constant at construction, not child metadata or state.
The proof binds the external contract to the same elaborated top used for substitution.
The [bridge](wiring.rhm) reads the parent operations and child signatures,
then substitutes models by exact child definition. The fixture identifies the
arbiter and FIFO sites by their circuit declarations, not generated names. It follows direct scalar
wires and directional interface records, including
indexed lanes. Record creation and selection route individual members. The
concrete wiring bridge stops there; proof cuts also support the local RTL
fragment described below. A child clock must connect directly to
the parent clock. The cut uses the same logical member names as the leaf spec.
Unused unmodeled outputs (count/mask)
are allowed; a parent consuming one is rejected. The bridge constructs a
graph, not a proof certificate. In a symbolic parent proof, bind each seal
to the actual child definition and its public monitor. Quantify over independent
child histories, discharge any premises on the wired pins, then establish the
parent relation at reset and preserve it on every legal step. No child registers
are expanded.

The [standalone transaction proof](../../examples/formal/arbiter-queue.rspl)
uses the two declared child contracts on the elaborated parent wiring.
The spec relates its pending words to the FIFO child's public history; feeding
the FIFO a losing lane's payload must fail that relation on the next edge. Keep
the transfer extension in the Arbiter spec: grant evidence alone does not
constrain the outgoing word. The [regression inventory](../../examples/formal/tests/formal.json)
checks the mutants against these same child contracts.
The `events` clause captures a helper expression at its lexical site. Its
stateless sampler is bound once per construction: cycle execution substitutes
the model's observed outputs into the event expressions, while the passive
view still reads external pins. A demanded but uncared output is undefined,
and a sampler domain remains a proof obligation in both interpretations.
Neither the physical view nor the helper callback enters the cycle snapshot.
Its exclusivity predicate is a domain check in rspecsim and a **conclusion**
of the reset/step solver queries, never a premise. Crossed payload bindings
fail the FIFO relation; crossing an ingress ready with egress valid permits
a double transfer and fails the sampler-domain obligation. A series parent
can reuse this proved exclusivity only after checking each lane's wiring.

Both [faulty parents](../../examples/formal/tests/queue-mutants.rhdl) have the same interface as
the correct parent but are separate circuit declarations. Always build the reference
contract from the correct parent at the requested depth. In the depth-two regression the wrong-lane
fixture acknowledges the winning lane but routes lane one's payload to the FIFO;
reset, contest, and drain expose the error. The undersized fixture instantiates
a one-entry FIFO. After reset and two offers without a dequeue, its real RTL
rejects the second word, while the depth-two contract and correct RTL accept. This replay does not substitute
the depth-two certificate for the smaller child.

[BufferedArbiterQueue](../../examples/formal/buffered-arbiter-queue.rspl)
adds a depth-one tail. The tail holds the oldest word. Crossed ingress
payloads and a bypassed handoff-ready driver must each fail on the actual
wiring with the same child seals.
The [example matrix](../../examples/formal/formal.json) checks exact admission
and refill timing alongside each parent transaction proof. The front contributes
its pending sequence and the tail contributes its single-entry sequence.
Only [ShiftQueue](../../examples/formal/shift-queue.rspl) decodes physical slots.
The [queue regressions](../../examples/formal/tests/formal.json) check that both
proofs reject the miswired parents.

### Parent-local RTL with an opaque child

Both proof paths use the [local lowering](parent-local.rhm) on the completed
parent. It adds one reserved
`@local` graph participant for packed constants and comparisons, casts
between Bool and Bits(1), Boolean NOT/AND/OR, binary muxes on Boolean or packed data, synchronously reset Boolean registers,
and directly clocked packed registers without reset. The current register is an old-state output; its actual driver
and reset value determine the successor. Local taps and child outputs use
the same per-output dependency schedule, including fresh values on uncared
pins. The cycle path connects certified child models to those taps. The
transaction path leaves child pins open under their contracts. Each real
instance still requires matching refinement evidence.
Unsupported operations or non-direct clock/reset domains are rejected.

The [gate cycle proof](../../examples/formal/gated-arbiter-queue.rspl)
relates the wrapper's `gate_open` register and `queue.pending` to the parent
model. The transaction proof delegates to `prove-forwarded-transaction`.
Local RTL drives the sampled pins on each side of the boundary. Equal
batches cover reset, transfer presence, active payloads and ingress
exclusivity. Identical monitors therefore produce identical histories.
Keep both failure checks for the [leaky gate](../../examples/formal/tests/formal.json).
An internal transfer while closed breaks the cycle successor and the
independent forwarding obligation.

The [ROB proof](../../examples/formal/two-tag-rob.rspl) uses
`prove-design` to seal the actual `order` occurrence. The cycle relation reads
`order.pending` and reconciles the RTL's retirement-driven generation with
the model's issue-driven generation. The transaction relation reads the
public `order.q`. Both prove that each live word is 0 or 1 before interpreting
the queue as ordered tags. Check stale pulses against silence on the reference
model alone. Separately check both physical bank inputs on every edge,
including reset, even when the bank is absent from the live projection.
A detached monitor keeps its public identity; when a child needs RTL parameters,
its history schema is checked against the concrete occurrence before induction.
The [ROB traces](../../examples/formal/tests/rob-traces.rspl) check
younger-only completion, reversed completion order, stalled duplicates,
generation reuse and swapped data banks on actual RTL. The
`stable_retirement` proof covers arbitrary traffic on the edge after a stall. The reusable
[ordering observer](../../examples/formal/ordered-retirement.rspl) tracks
one arbitrary allocation and its first matching-generation completion.

[LoggedTwoTagROB](../../examples/formal/logged-two-tag-rob.rspl) consumes
only the sealed ROB. Resolve `use_cycle` projections against that occurrence's
certified state schema. The recorder's own tag and payload registers are
related only while occupied. Keep the negative reset proof that demands
unconditional equality with the resetless payload bank.
Its ordered commit theorem checks the next sample,
including consecutive retirements. Keep the [recorder regression](../../examples/formal/tests/rob-traces.rspl)
for wrong-site evidence, lost generation and the feasible stalled trace.
The [regression inventory](../../examples/formal/tests/formal.json) checks the
valid-only recorder and miswired logger against both proofs. An idle edge
with a completed head is legal. Neither proof imposes a retirement deadline.

The independent [rspecsim oracle](../../examples/formal/tests/two-tag-rob-test.rhm) records integer
allocation serials on entries and compares their low bits only at the interface.
It exercises all 61 tag/data states against 64 control samples with representative
payloads and generations, plus an independent generation/echo matrix with both
tags pending (4,928 concrete cases total). Induction uses unrestricted inputs.
Run `moon run rhodium:formal-spec-test rhodium:formal-test`.

## Extend supported semantics

1. Define the public meaning and failure boundary in [README.md](README.md).
2. Extend preflight and snapshot coverage so unsupported reachable structure
   fails before a success claim.
3. Add the bitvector interpretation in the engine. Preserve canonical record
   and vector packing, unequal shift-width behavior, hierarchy, and strict type
   equality.
4. If the operation has a partial-domain contract, add an explicit proof
   obligation like the existing exactly-one requirement for `rtl.onehot_mux`.
   Never choose a value for unspecified behavior.
5. Replay witnesses and counterexamples through the concrete interpreter before
   returning them.
6. Add focused valid, counterexample, unsupported, invalid-argument, and vacuous
   coverage as applicable.

Outside the internal register-transition path, sequential state remains unsupported.
Only ordinary clocked assertions have transition semantics among verification effects.
Memories, DPI, partial values, and new operations
remain unsupported until each receives an explicit semantic model. Do not
silently ignore a reachable operation or restrict the query to one convenient
backward slice.

Unsigned `rtl.urem` uses `bvurem` only after proving its divisor nonzero under
the complete query. Collect this obligation even for an unused result or a child
instance, as for one-hot selection; SMT's total zero-divisor interpretation is
not a definition of unspecified RTL behavior. Concrete replay rejects zero.
`tests/remainder-test.rhm` covers equivalence against a lookup oracle,
counterexample replay, unproved and unused-operation domains, and vacuity.

## Change queries or results

Keep assumptions as explicit packed constraints over named top inputs. Validate
ports, types, widths, masks, and satisfiability before evaluating a query.
Result statuses must distinguish proved facts, counterexamples, vacuity,
unsupported semantics, and solver uncertainty. Invalid API arguments remain
errors rather than formal statuses.

Every counterexample must contain complete, nonnegative input assignments and
concrete differences at the paired outputs.

## Validation

Keep positive parameter sweeps in the [example inventory](../../examples/formal/formal.json).
Declare inductive observers alongside their public contracts, not in driver code.
The [runner](../../rspecl/runner.rkt) checks initialization and preservation on
the public transition relation. Covers check feasibility separately; they must
never restrict the safety query. Keep alternate-policy seal fixtures, independent
oracles, mutants and replays with the design under test. Reserve this package's
`tests/` for engine behavior; [RSPECL tests](../../rspecl/tests/) own the
language and runner regressions.
The `examples-formal` target smoke-tests the command, while `formal-test`
runs the specialization and regression suites.

For changes to ordered distribution or receipt accounting, run
`tools/rspecl-prove check --suite examples/formal/tests/formal.json`. The
[inventory](../../examples/formal/tests/formal.json) names the expected
cycle and transaction failures for both fanout implementations. The
[broadcast regressions](../../examples/formal/tests/broadcast-traces.rspl) check
supplied evidence, weaker seals and symbolic monitor behavior. Concrete traces
compare RTL with rspecsim. The production matrix runs the ordinal observer.

For changes to rspecsim, run `moon run rhodium:formal-spec-test`.
This host-only target enumerates all 21 legal contents and all 32 input samples
of a depth-two, two-bit FIFO, checks observations and state against a list
oracle, and exercises invalid models and simultaneous state updates.
The [native replay tests](tests/native-replay-test.rhm) cover deep searches,
partial operations, named failures, and byte layouts. The [driver test](tests/native-tick-test.rhm)
compiles several emitted headers together and checks both tick methods,
child rollback, initialized state, and retry behavior.

The solver-backed suite includes [the leaf replay](../../examples/formal/tests/queue-traces.rspl).
The binding instantiates a real two-bit, depth-two ShiftQueue, with pipe, flow
and flush disabled. It samples the handshakes at the ports and independently
relates the compact occupied prefix of payload registers to the spec list.
Unused slots are ignored. Count and mask are additional replay diagnostics,
outside the exported observation view. The traffic replay begins with reset.
Separate register probes check reset from all 64 starting images and the
assertion on a hole in the live prefix. These cases provide regression coverage
alongside the induction proof.

Run the solver-backed API and semantic suite:

```sh
moon run rhodium:formal-test
```

When operation interpretation, packing, replay, or assumptions change, also run
the independent CIRCT/Verilator differential check:

```sh
moon run rhodium:formal-differential-test
```

The differential test exercises all 128 reduced-width unequal-shift inputs, 80
aggregate layouts and projections, 256 hierarchical arithmetic inputs, eight
decode selectors, and 12,288 valid one-hot selections against independent
SystemVerilog oracles.

The formal target performs a live Rosette/Z3 probe under an isolated compiled
root. State the actual solver and external-tool coverage run; an import-only
probe is not equivalent to solving or differential replay.

`tests/transition-test.rhm` applies concrete recurrence oracles and solver checks
to snapshots built with the public Builder: counter wrap/reset, pre-update
sampling, resetless pipelines, packed vector state, repeated child registers,
hierarchical feedback, outputless state, explicit initial-state validation, and
partial-operation obligations. It is included in `moon run rhodium:formal-test`.
`tests/run-transition.py --circt` compares a defined pre-edge trace with an
independent Python recurrence, native rsim under sanitizers, direct SV, and
CIRCT SV. It runs in `moon run rhodium:formal-differential-test`; undefined startup values
are not compared, and uninitialized unrelated feedback state is not treated as
portable zero. All generated artifacts are temporary.
