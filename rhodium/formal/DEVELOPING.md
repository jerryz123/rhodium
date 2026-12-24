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

Use fresh symbolic completions for synthesis don't-cares in proofs. The
occurrence's value memo shares each completion across fanout. Replay a
counterexample with the recorded choices for its side. Zero completion is
the rsim convention for concrete evaluation. For a masked combinational
replacement, prove the full rsim result in addition to the universal
synthesis obligation.

### Native specification execution

[spec.rhm](spec.rhm) constructs typed expressions, validates bindings, and
exports checked snapshots for both execution engines. Keep new operators as
typed data with defined behavior on partial inputs. The concrete path is
independent of the RTL graph and Rosette.

- [spec-cpp.rhm](spec-cpp.rhm) lowers a snapshot to a C++17 header. Standalone
  drivers and replay share the same generated leaf transition. In a composed
  tick the parent settles offers in dependency order. Bind each child input
  once at first use, filling any remaining pins before staging that child.
  Track the destination pin because one settled wire can drive several inputs.
  A parent output can store a settled offer directly. Keep the optional value
  there for other consumers and preserve the child's sample for event checks.
  Each occurrence has separate owned storage and stages its own pending edits
  from old state. Run every child transition and sample the external outputs
  before calling any child’s nonthrowing commit. A failure in a later child
  must leave all earlier children ready to retry the same edge.
  Preserve the snapshot's expression sharing when lowering slots. Cache
  by node identity and the active count bounds. Plan each child's offers and
  transition together in the checked wire order. Save a shared total expression
  at its first use, when its inputs have settled. Keep the value local to that
  occurrence and edge. Partial operations stay under their original guards.
  Reuse sampled outputs for child event checks. Standalone replay offers
  still need independent plans because callers can request them in isolation.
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

#### Discovering specs from RTL

The [catalog](../../rspecl/catalog.rkt) walks reachable occurrences and matches
adjacent declarations by circuit identity. Keep proof selection and certification
in [discovery](../../rspecl/discovery.rkt). The [RTL-input target](../../rspecl/rspecsim-target.rhm)
uses the same catalog on prepared RTL before rsim flattens it. Inspect each
cycle constructor once per specialized definition and retain only detached
facts in the report. Transaction contracts may require proof witnesses, so
use their declaration metadata without calling them.

The [target tests](../../rspecl/tests/rspecsim-target-test.rhm) compare artifacts
and manifests to plain rsim and check specialization, shared occurrences and
fallback diagnostics. Run them with `moon run rhodium:formal-spec-test`.

For selected constructors, the simulation submodule in the runner proves
the actual cycle model for each replacement. A direct register projection
can reuse a physical register. Independent state requires extra simulation
obligations at power-on and reset, including in child proofs. Check the
same related old states that the executable model sees on a reset edge.
For conditional observations try exact combinational completion first.
Otherwise open the immediate children of every parent and sample the
candidate twice with shared inputs and old state. Vary only uncared fields
and require identical outputs, next state, child inputs and checks.
For a linked combinational consumer, also prove all input assumptions
with the producer output bound to the connected pin and every other input
free. Reuse the proven snapshots for native emission.
The RSPECL target owns conversion between rsim words and spec bytes.
For independent state, preserve the declaration's lane count when a wide
`Vec` has word-sized elements. The private rsim carrier stores each lane in
its own native word. Keep whole-value packing at the expression boundary,
and read every update operand from the old state. Split common update
guards before planning shared expressions so an idle edge can forward the
carrier without evaluating address lookups. Exercise both full and partial
index domains with `tools/run-racket-tests.sh cores/common/bpred/tests/btb-mixed.rhm`.

For masks of 8 to 64 total predicates, check every lane before replacing
the concatenation with an indexed loop. Only aligned, contiguous reads
may vary with the loop index. Compute invariant subexpressions once and
iterate just the set bits when the leading test filters a same-width
mask. Preserve guard and failure order on the ordinary expression path.

For total expressions, `packed_shortcut` can identify a set of input pins
whose zeros guarantee a zero result or a state hold. The target checks
every word of those pins before conversion. Keep reset overrides and partial
operations on the ordinary path. A zero lane index still selects lane
zero's payload, even when the output is invalid.
Run `tools/run-racket-tests.sh rspecl/tests/mixed-cuts.rhm` to compare
guarded consumers, private state and hierarchical cuts with plain rsim.
Run `tools/run-racket-tests.sh noc/tests/allocator-mixed.rhm` for the
solver-backed mixed-path checks, including feedback and wide grants.

Resolve each formal module output through its input drivers on demand. Forward
data and backward readiness can cross the same boundary without forming a
value cycle. Check partial operations separately even when no output uses them.

#### Lowering invariants

Keep the bounded index in `Selection.mux` as a `select-lane` node. The
symbolic interpreter guards each operand's definedness by its selection.
The native emitter indexes input fields by address and evaluates computed
operands only in their selected switch arm. An empty circular selection
encodes lane zero. Reuse that index for a lane-zero default only when
evaluating the starting cursor on an empty mask cannot fail.

In a composed edge, borrow immutable parent inputs for payload selection.
Share one address table per ordered group of external inputs in a child.
An optional sibling offer still needs a settled value with zero for absence.
Keep all references local to the edge and return owning output values.

When one child offers a transposed matrix, another child can reuse the
original matrix for the inverse transpose. Check the axes and every bit
offset when the consumer rebuilds its input from slices. Capture the
original only under the producer's care guard and bind both views together.
An absent offer supplies zero in both orientations. Preserve the published
orientation for other consumers, including assumptions and parent outputs.

Flatten nested wide concatenations into writes to a single packed result.
Evaluate leaves high operand first to preserve failure order. Place the low
operand at bit zero and keep unused bits of the last byte clear.

For a fixed slice, follow the requested bit range through concatenations
and reuse the original operands. Skip a disjoint operand only when its
evaluation cannot fail. Keep this in slice emission so enclosing operations
can still recognize whole vectors, especially scans over active mask bits.

Keep a mask fold's accumulator and lane lexical. Link the body in its
own scope and assign deterministic binder numbers in the snapshot.
The symbolic evaluator unrolls lanes with a fresh body cache per step
and guards both the update and its definedness. Preserve common mask
contributions when splitting a guarded update across packed record fields.
The native emitter visits set bits in increasing order, hoisting only
total expressions independent of the current step. Matrix transposition
keeps row zero and bit zero at the low end, including rectangular edge
tiles. Exercise both axes across a tile boundary and compare against an
independent bit permutation.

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
For compositions, include wiring and every child occurrence in a combined
limit of two leaf budgets for offer settlement and staging. Keep each
child's own limit unchanged. Leave inlining above the budget to the host
compiler.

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
Parameter references resolve to the original stable arguments of the checked
specialization. Use ordinary Rhombus fields, methods and iteration during
model construction; do not embed host configurations in the solver IR or
discovery reports.
An unused type descriptor or function never enters the model.
Keep nondeterministic monitor choices separate from event properties. The
implementation proof resolves every choice with a total, checked sampler on
the actual cut. A child cut instead creates fresh choices per step; never
store the resolver in a seal. The [trace checker](../../rspecl/trace-proof.rkt)
discharges the requester premise and checks every admitted continuation
on public pins. Check the symbolic terminal predicate and feasibility
witness separately. Keep specialization sweeps and timing tests with
the design.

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
separate. Reject both a different physical definition and a weaker
monitor proved for the correct definition.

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
ask whether any legal edge violates it before comparing values. When
checking a concrete table against symbolic execution, require coverage
of every legal row and agreement over arbitrary inactive padding.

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

### Refinement and solver queries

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

For a wide physical output assembled from Boolean decisions, the checker
can prove individual predictions against their physical bits in dependency
order. Each comparison permits arbitrary shared values for earlier pairs.
Check the remaining obligations with those earlier dependencies abstracted
inside each selection, retaining the selection itself. All comparisons and
the remaining obligations must hold under the original premise. On any
counterexample or unknown result, retry the original batch.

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

For clocked preservation, a shared Boolean input can select several wide
fields from different writers. The checker may specialize the entire
violation, including its premise, for each value of one such input. Use
ordinary `solve` for these two queries so Z3 can eliminate equal state words
before comparing the selected writer. Both cases must be unsatisfiable.
Keep the original feasibility check and retry the unsplit query for
counterexamples or unknown results.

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

### Cycle and transaction evidence

A leaf's private cycle refinement projects registers into spec state.
The [boundary adapter](../../rspecl/rtl-boundary.rhm) fills omitted care
predicates before validating the physical sampler. Use the physical valid
member of the same endpoint for a conditional payload, including indexed
interfaces. Never use private prediction state in that sampler. An explicit
override is checked against the prediction just like an inferred predicate.
The [design runner](../../rspecl/runner.rkt) checks both at reset and
preservation and samples actual event pins. Keep cycle-only evidence
separate from transaction seals. It must carry input premises, compose
through the same child admission checks, and never imply a monitor history.
Preserve the specialized exact-transition and interval checker for string
mappings and burst histories.
For combinational leaves, `combinational_sample(snapshot, pins)` accepts
exact-width bitvectors or fitting naturals. Prove partial-operation
obligations throughout the hierarchy, including on idle samples.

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
bit across its fanout. Include dependencies of the mask in the schedule. Allocate fresh state per occurrence and for the
parent's own registers. Check reset from arbitrary legal child states and
arbitrary local bits, then preservation from related states. Definedness,
successor legality, output care and event agreement are goals.
For a parent with a temporal requirement, `check-rtl-exchange!` already
steps a snapshot cut at the declared children. Reuse that step for the cycle
check. Attach fresh child cycle states to the same connected inputs and
constrain each open output only where the certified child cares. This
checks parent-local logic without opening child RTL. Prove definedness and cycle predictions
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
uses its bound dense sampler and typed projection.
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

For an adjacent-sample monitor, reuse the unconditional cycle evidence from
the source declaration, including a composition with child proofs. Reject
any unresolved input or temporal requirement before deriving a monitor.
Compute the longest chain of generated sample dependencies during
elaboration, with a minimum depth of one. Check reset from arbitrary legal
cycle and monitor state. For depth k, check each shorter prefix starting
after reset, then prove the next step from any k consecutive admitted
samples. At depth one this is the adjacent-pair rule. Keep inputs and
off-care outputs fresh on each edge. Check cover feasibility separately
from safety, over the first k+1 post-reset steps. Neither coverage nor a
future verdict may constrain an earlier obligation.

Allocate independent old states for the required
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
reads the cycle proof source, requirements and forwarding occurrence
from the declaration. For each premise, try matching unconditional sibling
monitors in deterministic order. An explicit supplier restricts the search.
Only a concrete wiring counterexample permits trying the next candidate.

Keep protocol rules in the owning library. Check each attached promise
against the certified cycle or by induction from the primary public monitor;
never copy promises through a weaker projection. Reconstruct named requirement
products before using their components independently. Qualify logical fields
and history, not physical pin paths. A rejected edge holds the whole product.

For conditional forwarding, take the named, input-only predicate snapshot
from the bound parent declaration. Evaluate it on external pins only, check
reset and non-reset feasibility separately, and use that domain for wrapper
definedness, child admission and forwarded batch equality. Seal exactly those
predicates. For `forward` with declared input assumptions, the runner passes
the wrapper declaration to the checker; a bare transaction view requests an
unconditional proof.

For general monitor induction, the runner passes the parent's own assumption-bearing
declaration, or the monitor-only refinement's explicit `under` source, to
`prove-transaction` via `#:under`. Bind it to the actual top and extract only
its checked input predicates. Seed the joint child-step domain with the
allowed parent inputs returned by the pin check; reset, preservation, side checks
and coverage must all use it. Seal the snapshot only after induction succeeds.

Cycle derivation and hierarchical monitor refinement pass their state projections
to the [same induction](transaction-induction.rkt). Reset establishes the relation without a related-old
premise. Active edges must preserve it; definedness and the sampler domain
are goals, never premises.
For a public event theorem the [runner](../../rspecl/runner.rkt) uses
only the contract's admitted transitions. A fresh choice can mark any
arrival. The observer advances on public events; only its invariant can
refer to public history. Never assume the guarantee or a cover condition.

A failed induction query alone is not a trace from reset. To replay a
failure, establish a reachable prefix, apply the solver's sample and
compare the first differing observation with an independent reference.

### Discharging a conditional child's inputs

For cycle proofs, `admit-cycle-inputs!` checks the union of the reset and
preservation domains. Only preservation may use the old state relation.
In each round `wired-sample-at` leaves one fresh value per output of each
unproved occurrence, shared across its fanout. Reconnect a child only when
all its input predicates hold for every choice of those values. Reject a
round with no progress. Neither settled-edge definedness nor a child's own
premises may narrow the query. Check definedness on the final connected edge.

The transaction checker independently discharges the same predicates
using the immediate sources' public monitor verdicts. For an RTL cut, use
the child inputs computed by the local transition and the same fresh
outputs that drive it. Run `admit-monitor-inputs!` before assuming any
parent relation, local assertions or exchange conditions. A sibling with
a pending temporal requirement cannot supply a verdict at this point;
its outputs remain arbitrary. Both paths reject mutually dependent grants.

For a clocked leaf, conjoin the same current-input predicates with both phase
domains. Reset must be feasible and establish the relation without assuming
it; preservation must be feasible from a related state with reset *deasserted*.
Putting reset in the guard is an author decision, not an implicit exemption.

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
unconditional supplier. Replace each sealed occurrence by unconstrained
output pins and its actual RTL input drivers. Apply its public monitor
there; only a leaf's own refinement may inspect its storage.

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
relation. Cut only the declared sites. Evaluate stateless glue and its active
assertions as RTL. In a transaction proof with a cut, a private `local`
register path into a different occurrence explicitly includes that subtree
in the parent's induction. Execute its full transition and assertions; never
substitute an unconstrained register for its next state. A sealed occurrence
cannot also supply private registers. Check this per occurrence even when
multiple sites share one module definition.

### Region theorems

[Region declarations](../../rspecl/region.rhm) compile only data: occurrence
bindings, external requirement sites, state predicates, edge predicates and
paired typed expressions. Restrict the invariant schema to old public
histories. The [checker](../../rspecl/region.rkt) cuts every direct sibling
and steps the actual parent with fresh inputs, including unselected child
outputs. Never assume the verdict of an unselected child, turn a local RTL
assertion into a premise or issue a seal for the enclosing module.

Check nominal binding and the certified layout before using each selected
child. Check pin-only connections unconditionally on the open cut, including
enclosing ports and unsealed siblings. Admit child requirements in dependency
order on both phases. A shared exchange uses the sealed occurrence's old
history; never introduce a second symbolic history for it. Separate stateful
requirements need their own induction and are not supported in regions.
External requirements must not depend on selected outputs. Start with
arbitrary old histories on reset, prove initial histories, and assume only
the established state predicates on active edges. Keep sequence comparisons
independent so opaque payload reduction sees a single comparison at a time.
The [parallel monitor tests](../../rspecl/tests/parallel-monitors.rkt)
exercise partial selection and a false successor claim.

### Wiring and event sampling

The [wiring bridge](wiring.rhm) substitutes models by exact child definition.
Follow scalar wires, directional interface records and indexed lanes through
record creation and selection. Require direct clock connections. Reject a
parent that consumes an unmodeled output; an unused output is harmless.
The graph itself is not proof evidence. For every proof, extract the wiring
and check clock and reset on the actual parent. Each occurrence has an
independent history even when the certificate is shared. Evaluate the
parent's relation on those histories, never on private child registers.

The `events` clause captures a helper expression at its lexical site. Its
stateless sampler is bound once per construction: cycle execution substitutes
the model's observed outputs into the event expressions, while the passive
view still reads external pins. A demanded but uncared output is undefined,
and a sampler domain remains a proof obligation in both interpretations.
Neither the physical view nor the helper callback enters the cycle snapshot.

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

Reserve this package's `tests/` for engine behavior. [RSPECL tests](../../rspecl/tests/)
own language and runner regressions. Keep design-specific observers,
parameter sweeps, mutants, oracles and replays with their designs. See the
[example proof guide](../../examples/formal/DEVELOPING.md) for the integration
matrix. Run `moon run rhodium:check--formal-engine` for just the engine suite.

For changes to rspecsim, run `moon run rhodium:formal-spec-test`.
This host-only target enumerates all 21 legal contents and all 32 input samples
of a depth-two, two-bit FIFO, checks observations and state against a list
oracle, and exercises invalid models and simultaneous state updates.
The [native replay tests](tests/native-replay-test.rhm) cover deep searches,
partial operations, named failures, and byte layouts. The [driver test](tests/native-tick-test.rhm)
compiles several emitted headers together and checks both tick methods,
child rollback, initialized state, and retry behavior.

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

The formal target performs a live Rosette/Z3 probe in the managed worktree cache.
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
