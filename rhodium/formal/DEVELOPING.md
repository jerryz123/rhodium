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

The independent [spec.rhm](spec.rhm) owns typed expression construction,
reference validation and rspecsim, the concrete single-edge interpreter. It does not import
the hardware graph or the solver. Keep new operators as typed data with
defined behavior on partial inputs, not callbacks that a symbolic interpreter
would have to reverse-engineer. The [FIFO example](../../examples/formal/shift-queue.rspl)
is a client, not a privileged opcode.

[The RSPECL reader and language profile](../../rspecl/language.rhm) expose
[spec-dsl.rhm](spec-dsl.rhm) to `.rspl` authors without loading Rosette.
The profile handles `spec for` in two Rhombus contexts: a module declaration
exports the generated constructor, while a local definition only binds it.
Both expand through the same constructor builder; ordinary helpers retain
Rhombus export rules.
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
separate. The [receipt regression](../../examples/formal/tests/broadcast.rkt) exchanges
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
ask whether any legal edge violates it before comparing values. For the FIFO,
`../../rspecl/tests/spec-symbolic-test.rhm` calls the concrete step for every legal row;
the solver checks coverage, definedness and disagreement over arbitrary padding.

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
non-aliasing clocks. The [standalone SyncRam1RW regression](../std/tests/formal/sync-ram.rkt)
proves the library contract and checks masked writes with five-bit granules.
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

[ShiftQueue's spec](../../examples/formal/shift-queue.rspl) owns the private RTL
encoding. Its `rtl_refinement:` builds two stateless IR expressions: the
state projection and its invariant read registers; the care predicates read
physical pins. The [design runner](../../rspecl/runner.rkt) checks these at reset
and preservation, separately samples actual event pins, and derives the transaction
seal only after the cycle check succeeds. It has no knowledge of queue slots or depth.
The [leaf regression](../../examples/formal/tests/queues.rkt)
checks a corrupt payload against the same reset prefix in RTL and rspecsim.
It also weakens the cycle payload care predicate and supplies a bad history
projection. Neither modification may certify the FIFO monitor.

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

For an adjacent-sample monitor, check reset from arbitrary legal cycle and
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
link from [RSPECL](../../examples/formal/stalled-offer.rspl). The [regression](../../examples/formal/tests/stalled-offer.rkt)
substitutes a real FIFO-only contract on the same queue, checks that it cannot
discharge stability, and replays stall-only payload faults in RTL and rspecsim.

For conditional forwarding, take the named, input-only predicate snapshot
from the bound parent declaration. Evaluate it on external pins only, check
reset and non-reset feasibility separately, and use that domain for wrapper
definedness, child admission and forwarded batch equality. Seal exactly those
predicates. For `forward` with declared input assumptions, the runner passes
the wrapper declaration to the checker; a bare transaction view requests an
unconditional proof. The [gate regression](../../examples/formal/tests/selector-refinement.rkt) checks
the runner's retained predicate against an independent whole-gate cycle proof
and replays the selector admission failure when the assumption is omitted.

For general monitor induction, the runner passes the parent's own assumption-bearing
declaration, or the monitor-only refinement's explicit `under` source, to
`prove-transaction` via `#:under`. Bind it to the actual top and extract only
its checked input predicates. Seed the joint child-step domain with the
allowed parent inputs returned by the pin check; reset, preservation, side checks
and coverage must all use it. Seal the snapshot only after induction succeeds.
The one-bit gate regression rejects a double-capture cover outside this domain;
the outer regression cannot recover an exact nonzero word from the zero bit.

Cycle derivation and hierarchical monitor refinement pass their state projections
to the [same induction](transaction-induction.rkt). Reset establishes the relation without a related-old
premise. Active edges must preserve it; definedness and the sampler domain
are goals, never premises. The [capture regression](../../examples/formal/tests/selector-refinement.rkt)
rejects a same-edge winner expectation and an invariant that excludes a legal capture.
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
The [queue regressions](../../examples/formal/tests/queues.rkt) exercise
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
`moon run rhodium:formal-differential-test`; the parent proof never expands child RTL.

### Two-input fixed-priority arbiter

The [standalone Arbiter proof](../../examples/formal/arbiter.rspl) compares the clockless Flow circuit
`Arbiter(Bits(2), 2)` with its [stateless spec](../../examples/formal/arbiter.rspl).
Use the same physical-pin observer as a clocked leaf, but call the combinational
checker without a state relation. In `rtl_refinement:`, inputs are available
lexically and `pin` binds an actual output. An explicit `event` map must
match every cycle event's name and payload sort; its values and presence are
proof goals. Without such a map the runner samples the existing view as before.
Only after this succeeds may the clockless cycle certificate establish the
stateless public monitor. The [handwritten oracle and replay](../../examples/formal/tests/arbiter-refinement.rkt)
remain independent. The [ArbitratedCapture proof](../../examples/formal/gated-capture.rspl)
uses the arbiter and gate transaction seals for exact-word and one-bit readback.
It also proves one-bit readback from a gate that exports only that bit.
The [regression](../../examples/formal/tests/selector-refinement.rkt) rejects exact readback from this weaker
child contract. It replays the raw-request witness at the gate pins and inverts only the
one-bit relation to check that reset cannot establish it.
`combinational_sample(snapshot, pins)` accepts exact-name, exact-width
bitvectors or fitting naturals and returns outputs and partial-operation
obligations, including those in child instances. Combinational preflight
rejects state. Prove these obligations even on idle samples; the proof never
assumes mutually exclusive requests or that the output is ready.

Both input ready signals and output valid are always observed. Data and chosen
index are observed whenever valid, including under backpressure. Events are
actual handshakes; exactly one input supplies each output transfer, and stalls
consume neither input. The negative fixture swaps the physical priority lanes
and maps grants back to external lane identities. The solver's contested
transfer replays as opposite winners and payloads in concrete RTL and rspecsim.
The proof is part of `moon run rhodium:formal-test`.

### Discharging a conditional child's inputs

The [selector contracts](../../examples/formal/granted-selector.rspl) use
the same runner as the rest of the [example matrix](../../examples/formal/formal.json).
The arbiter guarantees exclusive grants, which discharge the router's
assumption. The router explicitly promises exclusive routes, which discharge
the selector's assumption. Only the immediate source's public verdict is
available at each step; a combinational cycle of promises cannot admit itself.
Check each occurrence independently even when its definition is shared.

The [selector regression](../../examples/formal/tests/selector-refinement.rkt)
duplicates a routed grant to violate `lanes/exclusive`. This counterexample
is local to the router outputs, so drive the corresponding winning request
for that swap value and replay both wirings. Raw requests bypass the arbiter;
their counterexample is already an external sample.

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
unconditional supplier. The [completion regression](../../flow/tests/formal/completion-system.rkt)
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
constrain the outgoing word. The [queue regressions](../../examples/formal/tests/queues.rkt)
check the mutants against these same child contracts.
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

### Parent-local RTL with an opaque child

The [local lowering](parent-local.rhm) reads operations from the completed
parent, not a second model supplied by the proof author. It adds one reserved
`@local` graph participant for packed constants and comparisons, casts
between Bool and Bits(1), Boolean NOT/AND/OR, binary muxes on Boolean or packed data, synchronously reset Boolean registers,
and directly clocked packed registers without reset. The current register is an old-state output; its actual driver
and reset value determine the successor. Local taps and child outputs use
the same per-output dependency schedule, including fresh values on uncared
pins. Each real instance still requires matching refinement evidence.
Unsupported operations or non-direct clock/reset domains are rejected.

The [standalone transaction proof](../../examples/formal/gated-arbiter-queue.rspl)
uses exact forwarding rather than a cycle cut. The runner resolves the direct
occurrence and delegates to `prove-forwarded-transaction`: the checked child
monitor is opaque, while the wrapper's local RTL drives the pins sampled on
each side. Equal dense batches include reset, transfer presence, active
payloads and the two-lane exclusivity check. Identical monitors therefore
produce identical histories. The [gate negative](../../examples/formal/tests/queues.rkt)
admits an internal transfer without the corresponding public acceptance.

The [standalone ROB proof](../../examples/formal/two-tag-rob.rspl) uses
`prove-design` to seal the actual `order` occurrence. In the ROB induction,
only the parent's RTL executes: its relation reads the child's public `q`,
checks that each live word is 0 or 1, and maps those words to ordered tags.
A detached monitor keeps its public identity; when a child needs RTL parameters,
its history schema is checked against the concrete occurrence before induction.
The [ROB regressions](../../examples/formal/tests/two-tag-rob.rkt) check
younger-only completion, reversed completion order, stalled duplicates,
generation reuse and swapped data banks on actual RTL. The reusable
[ordering observer](../../examples/formal/ordered-retirement.rspl) tracks
one arbitrary allocation and its first matching-generation completion.

[LoggedTwoTagROB](../../examples/formal/logged-two-tag-rob.rspl) consumes
only the sealed ROB. Its ordered commit theorem checks the next sample,
including consecutive retirements. Keep the [recorder regression](../../examples/formal/tests/two-tag-rob.rkt)
for wrong-site evidence, lost generation, the valid-only recorder and
the feasible stalled trace. An idle edge with a completed head is legal:
these are safety claims, not a retirement deadline.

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
`moon run rhodium:formal-distribution-receipt-test` in a Rosette-enabled checkout.
The [target's regression](../../examples/formal/tests/arbitrated-broadcast.rkt) checks supplied child evidence,
RTL/rspecsim replays, and weaker-seal and recorder negatives. The example matrix
runs the ordinal observer. The caller's [shared proof command](../../tools/rspecl-prove)
has no test imports.

For changes to rspecsim, run `moon run rhodium:formal-spec-test`.
This host-only target enumerates all 21 legal contents and all 32 input samples
of a depth-two, two-bit FIFO, checks observations and state against a list
oracle, and exercises invalid models and simultaneous state updates.

The solver-backed suite includes [the leaf replay](../../examples/formal/tests/queues.rkt).
The binding instantiates a real two-bit, depth-two ShiftQueue, with pipe, flow
and flush disabled. It samples the handshakes at the ports and independently
relates the compact occupied prefix of payload registers to the spec list.
Unused slots are ignored. Count and mask are additional replay diagnostics,
not part of the exported observation view. Each tested trace begins at an
explicit reset. A failing trace retains startup bits, all input samples through
the first mismatch, and expected and actual values. This is not an induction result.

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
