<!-- Documents concrete spec execution, refinement checks, and the optional Rosette RTL equivalence engine. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Rhodium formal engine

The formal engine is an optional, solver-backed consumer of verified public
Rhodium IR. It checks deterministic combinational behavior with Rosette
fixed-width bitvectors; it does not participate in elaboration, change Rhodium
semantics, or get imported by `#lang rhodium`.
For the author-facing language and proof-driver API, start with the
[RSPECL guide](../../rspecl/README.md). This guide covers solver setup,
the detailed checking rules, RTL equivalence, and backend limits.
**rspecsim** is the [specification library](spec.rhm)'s concrete execution mode:
it runs a reference model on known inputs and state, without RTL or a solver.
By contrast, [rsim](../backend/README.md) runs the RTL implementation, and
Rosette can execute the same specification symbolically on unknown values. A
[leaf proof](DEVELOPING.md#shiftqueue-refinement-by-depth) establishes that the
two-bit ShiftQueue (pipe, flow, and flush disabled) matches its FIFO spec on
every edge following sampled reset, separately at depths 1, 2, and 3.
A [transaction-only parent refinement](../../examples/formal/queue-pair.rspl) checks the
grouped handoff in the actual RTL and uses only the two ShiftQueue transaction
contracts to prove FIFO ordering and bounds of two and four words for pairs
of depth-one and depth-two queues, respectively. A separate
[cycle proof](DEVELOPING.md#two-shiftqueues-in-series) shows a depth-one pair can refuse a second
word while moving the first word to its empty downstream stage. A consumer
of the exported transaction contract sees reset, accepted words, and retired
words. This suffices to prove that the kth retirement matches the kth
acceptance since reset. The contract supplies no cycle pins: it guarantees
neither immediate admission nor eventual delivery. Pass `(grouped-pair-at depth)`
to the [ordering observer](tests/queue-pair-transaction-order.rkt), which checks
event batches with `fifo-allows?`. [QueuePairSeries](../../examples/formal/queue-pair-series.rhdl)
connects `QueuePair(front_depth)` to `QueuePair(back_depth)`. The spec bounds
pending words by `2 * (front_depth + back_depth)`. With the default depths
`(1, 2)`, the chain can refuse the next offer with just one word pending;
its six-word bound is not a readiness guarantee.
A separate [arbiter proof](DEVELOPING.md#two-input-fixed-priority-arbiter)
covers a two-input, two-bit Decoupled arbiter: lane 0 wins ties and each
output transfer consumes exactly the winning input. A stalled grant is not
locked. When that arbiter feeds the FIFO, the
[combined proof](DEVELOPING.md#arbiter-feeding-a-shiftqueue) shows that a
dequeue returns the oldest accepted winner since reset at all three tested
depths. An offered word that
was never accepted does not enter the queue. Reset discards pending words;
the proof promises neither eventual delivery nor fairness between lanes.
The [nested example](../../examples/formal/buffered-arbiter-queue.rhdl) adds
a one-entry ShiftQueue after that proved ArbiterQueue. Its [event spec](../../examples/formal/buffered-arbiter-queue.rspl)
observes just the external handshakes. Its ordering proof
uses the two child transaction contracts on the elaborated RTL wiring:
every retirement returns the oldest accepted
word, and at most 2, 3, or 4 words are pending for front depths 1, 2, or 3.
It does not need to know which lane wins a tie. Available space alone
does not guarantee admission. [GatedArbiterQueue](../../examples/formal/gated-arbiter-queue.rhdl)
demonstrates the next boundary: the proof executes the wrapper's own admission
register but substitutes the verified queue spec. Reset closes admission;
otherwise the previous edge's enable controls new transfers. Closing the gate
does not block already accepted words from draining. Its [standalone transaction proof](../../examples/formal/gated-arbiter-queue.rspl)
uses only the child's FIFO contract: each public acceptance or retirement
matches the child's transfer and payload on that edge. Ordering and capacity
(1, 2, or 3 words) follow without knowing when the child is ready.

[TwoTagROB](../../examples/formal/two-tag-rob.rhdl) uses that same verified
depth-two ArbiterQueue to remember issue order. Each tag can be live at most
once. A wins when both tags are eligible. On a grant, sample `issue_gen`
alongside the winning tag; there is no issue token on a non-grant edge.
Each tag's grants alternate generation 0, 1, 0, … independently. A completion
pulse must echo its issue bit on `complete_gen_a` or `complete_gen_b` and
its tag must already be live **before** the edge. An idle, issue-edge, or
wrong-generation completion has no effect on that allocation.
The first matching pulse captures the tag's payload-width `result_a` or `result_b`;
later pulses for that issue cannot overwrite it. Retirement offers the completed
head's tag on `retire.bits` and its word on `retire_result`. Both share the
same valid/ready handshake and remain stable while stalled (unless reset).
The result has no meaning while invalid.
Completing B while an unfinished A is ahead of it cannot retire either tag.
A retired tag becomes eligible for reissue on the next edge; synchronous reset
discards outstanding work and restarts both generation sequences at zero.

The [standalone retirement proof](../../examples/formal/two-tag-rob.rspl)
establishes a narrower guarantee using only ArbiterQueue’s public contract: at most
two granted tags are outstanding. Each retirement is the oldest outstanding
grant, and its `retire_result` equals the payload of **that allocation's first
matching-generation completion** on an earlier edge. Later pulses cannot
replace it, even while retirement is stalled. This proof checks data on
transfer only; grant priority and stability of a stalled offer remain cycle claims.

The [ROB spec](../../examples/formal/two-tag-rob.rspl) describes the implementation
relation alongside the monitor. It proves that every live word in the child's
queue history encodes A or B. Starting with the elaborated RTL `top`, the
[generic runner](../../rspecl/runner.rkt) proves the child and then the ROB:

```racket
(define view (TwoTagROB top #:transaction_view #t))
(define evidence (prove-design top TwoTagROB))
(define events (hash "issued" (event-value #t #f) "issued_gen" (event-value #t #f)))
(define-values (permitted next) (transaction-step evidence view old-state events))
```

Only use `next` when `permitted` holds. The public batch is reset, optional
grant (tag and generation), both completion pulses (echo and payload), and
optional retirement (tag and payload). An RTL parent can use `transaction-cut`
to bind the seal to an actual child occurrence without reopening its registers.
A completion applies to an already-live grant, not a
grant on that same edge. No retirement deadline is implied, even for a
completed head: an idle batch may leave the abstract history unchanged.

[LoggedTwoTagROB](../../examples/formal/logged-two-tag-rob.rhdl) forwards
the ROB interface and adds a one-entry record of the last retirement.
`LoggedTwoTagROB(top)` predicts the ROB outputs and the pre-edge record.
Use `~transaction_view: #true` to check the sampled outputs. A reset
edge clears `has_commit`; until the first transfer, `last_tag` and
`last_payload` have no specified initial value. On a non-reset edge with
`retire.valid && retire.ready`, the next record contains the retiring tag
and its first matching-generation completion payload. Otherwise the record
holds, even when the stalled offer differs from the saved record. Proving the
[RSPECL spec](../../examples/formal/logged-two-tag-rob.rspl) against the wrapper RTL is compositional:
the cycle proof uses the child's proved cycle state, while the transaction
proof uses only the sealed ROB contract. A [consumer](tests/logged-refinement.rkt)
uses that parent seal alone to prove readback after capture. The public contract also declares ordered retirement on the parent pins: the [ordinal readback proof](tests/logged-ordinal.rkt)
shows that the sample immediately following the kth retirement in a reset epoch,
unless it is itself a reset, reads back the kth grant's tag and its first matching-generation completion
payload. This holds even on back-to-back retirements; it does not promise that
the kth retirement occurs.

The [spec](../../examples/formal/two-tag-rob.rspl) guarantees rejection of a
duplicate from the immediately previous use of the same tag **within a reset
epoch**. It does not identify the true age of a matching response. After two
reuses, or after reset, an old token may match again. Systems needing protection
there must drain old responses or prevent token reuse until they can no longer
arrive. No eventual completion is assumed.
These proofs cover the stated specializations. They share an internal run-local
refinement checker; they are not a parameter-universal proof.

This README documents the implemented public contract. The
[formal plan](PLAN.md) sets out Rhodium's direction: executable specifications,
leaf refinement proofs, and parent proofs that use verified child models.
Contributors changing solver semantics, query handling, replay, or coverage
should read [`DEVELOPING.md`](DEVELOPING.md).

## Install and quick start

To run a specification in rspecsim, import `step_spec` directly. For example, on
an edge that consumes 1 and accepts 2, the old head remains visible:

```rhombus
import:
  lib("rhodium/formal/spec.rhm").step_spec
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("rhodium/frontend/foundation.rhm").Bits
  lib("flow/shift-queue.rhdl") as rtl
  lib("examples/formal/shift-queue.rspl").ShiftQueue

def fifo = ShiftQueue(elaborate(rtl.ShiftQueue(Bits(2), 2)).top)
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

The example calls `prove_design(top, spec.QueuePair)` from [the generic runner](../../rspecl/runner.rkt).
It proves the [ShiftQueue spec](../../examples/formal/shift-queue.rspl) on the actual
depth-two child definition first. Its private `rtl_refinement:` maps occupied
slots to cycle state and declares when actual output pins matter; its
`refinement:` maps cycle state to the public transaction history.
[QueuePair](../../examples/formal/queue-pair.rspl) names its two child occurrences,
checks the RTL handoff, and relates their independent public histories to a FIFO
of capacity four. The result is reusable transaction evidence, not a promise
about when `ready` will rise. No test harness or precomputed evidence is needed.

To use two proved parents as children, run the [series example](../../examples/formal/queue-pair-series.rspl):

```sh
tools/rspecl-prove --child front examples/formal/queue-pair.rspl QueuePair \
  --child back examples/formal/queue-pair.rspl QueuePair \
  examples/formal/queue-pair-series.rhdl QueuePairSeries 1 2 2
```

Prove `front` and `back` for this elaboration, then pass their seals by RTL
occurrence name. The series spec requires a FIFO contract of twice each site's depth;
only the caller needs to know which implementation to prove.

```rhombus
prove_design(top, spec.QueuePairSeries, ~children: {"front": front, "back": back})
```

In Racket the keyword is `#:children`. Omitting it selects recursive proof
for children with a proof recipe; for a shared FIFO contract, supply a seal or
use `--child` to select the implementation to certify.
Supplying it disables child proof for this call: missing and extra names are
errors, and each seal must match the actual RTL definition and declared public
view. The parent still discharges child premises at the actual RTL pins and
proves its own contract. No grandchildren or persistent cache are needed.

The [series spec](../../examples/formal/queue-pair-series.rspl) puts the downstream
pair's pending words before the upstream pair's. The runner follows the elaborated
RTL wiring to prove that an internal transfer preserves this combined sequence.
The spec needs neither a pin map nor access to the ShiftQueue instances or
registers inside either pair.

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

A `monitor:` block inside `spec for` describes which joint event batches are
legal and how each legal batch changes transaction history. For example, this
excerpt from [TwoTagROB](../../examples/formal/two-tag-rob.rspl) requires a
retirement to name the oldest live tag:

```rhombus
    guarantee "oldest-tag" = !retire || (live && same(retire_tag, head))
```

Each sampled event has a Boolean `.present` and typed `.data`. An ordinary
guarantee can relate otherwise independent events:

```rhombus
    sample sampler as ev
    guarantee "grant-generation-pair" = ev.issued.present === ev.issued_gen.present
```

A present `issued` with false data means **grant A**. A present `issued_gen`
with false data means generation zero. Missing either partner rejects the
edge and holds history; it does not make sampling undefined. A replay and a
proof caller use the same event names. Payload padding never means presence.

An optional sibling `refinement:` block describes a candidate relation to the
implementation. Use one `child` declaration per RTL occurrence on the parent's
clock and reset; `history pending from rob.order: Seq(Bool, 2)` reads only
that occurrence's public monitor state. Read a queue's ordered history the
same way, e.g. `history upstream from a.q: Seq(data.type, depth)`.
Pass `prove-transaction` a map from
occurrence names to seals (empty for a register-only leaf). Each child samples
its own driven pins and has independent history, even if two entries use the
same seal. The parent sampler defines its own events: they need not be
forwarded on same-named pins. If they are forwarded, declare `forward_events rob`
after `child rob: ...`. This checks the child's complete event batch on the
same-named parent pins against the batch on its actual occurrence, before assuming
child legality. The parent can still add events and state, as the recorder does.
The low-level single-seal shorthand requests the same check.
See [two independent marks](tests/parallel-monitors.rspl) and
[QueuePair](#concrete-specification-api) for parallel and series examples.
A declaration containing only a monitor and its refinement is requested with `~transaction_view: #true`; it does not predict cycle outputs.

If the cycle spec is already proved, the spec can declare how each monitor field
relates to its own cycle state. For example, [RegisteredLaneSelector](../../examples/formal/granted-selector.rspl)
says:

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
the parent sampler and monitor on its own ports, then name the direct child:

```rhombus
refinement:
  forward queue: ArbiterQueue
```

`prove_design` obtains that occurrence's contract recursively or from the
supplied map. It compares the parent and child batches on the same RTL edge
for arbitrary local register values.
Their pins may differ (a closed gate masks valid and ready); the sampled
fields must agree, and the monitor's initial state, guarantees and updates
must be identical. This proves forwarding, not the parent's cycle timing.
Use `child` and a history relation instead when the parent changes the monitor.

For a wrapper with additional combinational evidence, use the lower-level API:

```racket
(prove-forwarded-transaction top parent-view "gate" gate-proof gate-view
                             #:combinational (hash "arb" arbiter-proof))
```

This matches the child occurrences to their evidence, proves the gate's
premises on its actual drivers, then compares every field of the two sampled
batches. The monitors must have identical initial state, guarantees and updates.
The arbiter supplies an unconditional, stateless cycle guarantee, not RTL;
the gate supplies transaction evidence only. The resulting parent seal can
be used by an event-only observer. Simultaneous requests are legal: it is the
arbiter's **grants**, not the environment's requests, that must be exclusive.

If the wrapper itself requires a pin assumption, pass its RSPECL declaration
instead of the bare view. For example, the gate proof needs only the verified
selector transaction contract:

```racket
(define selector-proof
  (derive-transaction selector-cycle-proof selector-top RegisteredLaneSelector))
(define gate-proof
  (prove-forwarded-transaction gate-top GatedCapture "lanes" selector-proof
                               (RegisteredLaneSelector #:transaction_view #t)))
```

The gate drives each enable with `capture && grant`. Its declared
`capture_exclusive` therefore establishes the selector's `exclusive` premise.
The gate proof checks reset and non-reset feasibility and retains
`capture_exclusive`; it does not use the gate's cycle behavior as evidence.
Passing the bare gate view asks for an unconditional theorem and fails on two
active grants. A consumer must discharge the retained predicate on its wiring
before using the gate's guarantee.

The [one-bit view](../../examples/formal/gated-capture.rspl) promises that,
on capture, readback is zero exactly when the previous winner was zero
(initially true after reset). It does not promise which nonzero word is read.
The checker proves the same pin premises first, then proves the relation
at reset and across active edges. It does not require identical monitors.

The [handwritten oracle](tests/selector-refinement.rkt) supplies combinational
arbiter evidence separately. The public spec uses **two transaction contracts** and no executable child.
Pass the one-bit spec to the generic runner:

```racket
(prove-design top arbitrated_capture_zero)
```

Its relation is `previous_was_zero = (gate.previous == 0)`. The runner proves
this directly from the Arbiter and GatedCapture contracts, without using the
parent's exact-word proof. Run both parent proofs from the repository root:

```sh
tools/rspecl-prove examples/formal/gated-capture.rhdl ArbitratedCapture 2
tools/rspecl-prove --view arbitrated_capture_zero examples/formal/gated-capture.rhdl ArbitratedCapture 2
```

The [clockless Arbiter](../../examples/formal/arbiter.rspl) has no register relation
or reset. Its private `rtl_refinement:` declares when each output matters and
which physical handshakes carry the three cycle-event payloads. The runner
checks these against the cycle spec for arbitrary inputs, including both lanes
offering at once. It then derives the existing public grant monitor, which samples
both grant pins independently and does not expose the transfer payloads.
For a consumer that needs the word, the same spec exports `arbitrated_transfers`.
`extend_leaf_transactions` conjoins the grant monitor with stateless guarantees
from a transaction view bound to the same elaborated leaf (or a helper over
its input types). The runner proves the whole conjunction:
one output handshake per accepted input, carrying that lane's actual word.
Exclusivity is enough to use the gate contract, but not enough to say which
word the parent captured. The lane-priority guarantees supply that second fact.
Only already-admitted source contracts may justify another child's pin premise;
circular same-edge justifications are rejected.

If the client needs only **which word transferred**, it can bind the
[shared arbitration contract](../../rspecl/contracts/arbitration.rspl).
On a non-reset sample an output handshake matches exactly one input handshake,
with identical payload. The contract says nothing about idle ready or which
contending lane must win. Supply fixed-priority, eager-ready, or
[rotating-priority](../../flow/rr-arbiter.rspl) evidence to the same
[`queue_order` declaration](../../examples/formal/arbiter-queue.rspl). The default `ArbiterQueue`
cycle model remains specific to the non-eager fixed-priority implementation.
The raw-ready capture client is deliberately different: with capture enabled
and neither input valid, eager mode asserts both readies. No word transfers,
but those pins violate the gate's exclusive-enable premise.

To export **only the zero bit**, the standalone proofs project the full gate
seal rather than reopening the gate's selector:

```racket
(define gate-word (prove-design gate-top GatedCapture))
(define gate-bit (prove-design gate-top zero_gate #:from gate-word))
(define grant-proof (prove-design arbiter-top Arbiter))
(prove-design top arbitrated_capture_from_bit #:children (hash "arb" grant-proof "gate" gate-bit))
```

The checked relation is `previous_was_zero = (previous == 0)`. The derived
seal retains `capture_exclusive`; the outer arbiter discharges it and exports an
unconditional result. On a capture following a winner of 1, a readback of 3
satisfies this contract just as 1 does. This is a limit of the one-bit
guarantee, not a behavior claimed for the RTL. The direct FIFO series proof
continues to require an unconditional contract.

A [stalled-offer monitor](../../examples/formal/stalled-offer.rspl) samples
**valid and payload before transfer**. After any non-reset edge with valid high
and ready low, the next sample must still be valid with the same word, including
on a handshake. Reset cancels the obligation; nothing requires ready to rise.
The supplier spec declares `adjacent_samples from cycle.ShiftQueue`: the
runner proves that RTL-to-cycle refinement, then checks adjacent samples.
FIFO transaction ordering alone
cannot supply it: two traces can retire the same words but differ while stalled.

The recorder declares `requires stable_offer(offers, w)` on its input pins.
Its public receipt remembers only `pending`. Inside the recorder's
`refinement:`, `requirement.last` reads the input monitor's own
history. The checker proves that the RTL's saved word equals `requirement.last` while
tracking a stall; that word is not part of the receipt history available to a
parent. A thin wrapper can forward the same receipt, but must retain the
stable-offer requirement on its **own** input pins. Its spec declares
the same `requires stable_offer(offers, w)` on its local sampler and `forward recorder: StallConsumer`. The outer
spec connects that requirement to a supplier:

```rhombus
refinement:
  child fifo: ShiftQueue
  child sink: StallConsumerWrapper
  supply sink from fifo
  history held from sink.pending: Bool
  relate pending = held
```

The [standalone proof](../../examples/formal/stalled-offer.rspl) takes only
the elaborated top and its spec. The forwarding proof checks that the external `payload` drives the recorder's
`word` on every valid sample, including stalls. It checks the other input
fields and the outgoing receipt as well. Only the outer proof, which connects
ShiftQueue's sealed stability guarantee, is unconditional. It proves that a
handshake following a stall reads back the **first** stalled word without
knowing the recorder's occurrence name or inspecting its registers.

The [width-parameterized OfferRegister proof](../../examples/formal/offer-register.rspl)
demonstrates the opposite stall policy. A Valid update installs a new word even
while the old offer is stalled. When an update and an egress handshake coincide,
`delivered` contains the old word, `installed` contains the new word, and the
next non-reset sample offers the new word. Without an update a transfer empties
the slot. Reset starts an empty epoch; no delivery or installation is reported
on that edge. The [spec](../../examples/formal/offer-register.rspl) does not
promise that every installed word will be delivered. To check delivery and
replacement using only the public contract, run
`tools/rspecl-prove --spec examples/formal/offer-register.rspl --view replace_and_drain flow/offer-register.rhdl OfferRegister Bits:2`.

The [OfferQueue parent](../../examples/formal/offer-queue.rhdl) feeds this
register into a one-word ShiftQueue. Its [monitor](../../examples/formal/offer-queue.rspl)
uses the public `handoff_ready` pin to tell when a pending word commits to the
FIFO. If A commits as B is installed, A retires first. B may still be
overwritten before its own handoff: installing C while the FIFO is stalled
can give retirements A, C. The [proof](../../examples/formal/offer-queue.rspl)
uses the elaborated RTL wiring to show that pending matches the OfferRegister's
slot and committed matches the FIFO's contents after each edge. It promises
neither eventual retirement nor delivery of every update.

To share behavior independently of any circuit, an ordinary RSPECL function may
return a `monitor:` value. Both ROB specs use the same
[ordered-retirement helper](../../examples/formal/ordered-retirement.rspl).
The recorder combines `ordered_retirement(samples, w)` with `last_record(recorder, w)`.
Both samplers read the recorder’s public ports directly:
shared events must have the same definition; state and named
guarantees must have distinct owners. One accepted batch updates both histories,
and a rejected batch updates neither. A consumer uses `transaction-step` with
the parent seal and the parent's typed events; no child occurrence name is visible.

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
events exposed by the cycle model. In `TwoTagROB(top)`, the sampler reads
the cycle model's outputs and publishes the existing `issued`, `issued_gen`,
`retired`, and `retired_value` events. At a proof boundary the same sampler
reads physical pins; the full batch includes reset and both completion lanes.
The monitor judges that batch without predicting when a grant or retirement occurs.
Use `TwoTagROB(top, ~transaction_view: #true)` for the signature-checked
view. `TwoTagROB(~transaction_view: #true)` returns just the unproved
description, so a verifier can test a candidate implementation against it.
Neither form supplies proof evidence. This attachment is built at declaration
scope and currently supports a fixed transaction schema, not per-specialization
cycle state or parameters. The lower-level `transactions transaction_view(...)`
form can attach an already-built monitor instead.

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
`empty`, `full`, `front`, `tail`, `append`, or `seq_concat`. Concatenation preserves
live elements in operand order and adds the two capacities. The predicate `at_least(q, n)`
compares the live count with a static integer from zero through the declared capacity.
`any(q, fun (x): predicate)` searches live elements oldest first. An empty sequence
returns false. A match returns true immediately, so a later undefined predicate
cannot fail that edge. The function builds a Boolean spec expression once and may
capture inputs, state, or an enclosing search's element. For example,
`any(words, fun (w): w[0] === 1)` tests
whether any live word is odd. `contains(q, item)` uses `any` with equality on the
sequence's element type. An empty sequence leaves the item unevaluated.
`all(q, predicate)` returns true for an empty sequence and stops at the first
live element for which the predicate is false.

`map(q, transform)` returns the transformed live elements in oldest-first order,
with the same length and capacity as `q`. For example, `map(words, fun (w): w === one)`
turns a sequence of packed words into a sequence of Boolean tags. The helper
calls the expression builder once per capacity slot. Each edge evaluates the
resulting expressions only for live slots.

`seq_update(q, ~pop: pop, ~push: push, ~item: item)` applies the caller’s
accepted transfers. It tests the push guard, removes the head if pop is set,
and appends the item if push is set. A pop from empty fails. A push requires
room after the pop, and only then evaluates the item. To name a typed initial
constant, write e.g. `state q: Seq(Bits(width), depth) initially [] as cleared`;
using `cleared` in a reset update is explicit. All `next` clauses read the
same old state. Omitted updates hold; two updates to one field are an error.

See the [arbiter](../../examples/formal/arbiter.rspl) for combinational
priority and the [FIFO](../../examples/formal/shift-queue.rspl) for guarded head
reads and an explicit simultaneous enqueue/dequeue update.

A combinational or single-clock leaf can declare a named Boolean input assumption. For example,
the [two-lane selector](../../examples/formal/granted-selector.rspl) declares
`assume exclusive = !(enable_a && enable_b)`. Neither lane need be enabled:
idle returns zero. One enabled lane returns its word. Both enabled is outside
the contract; rspecsim rejects that sample. Assumptions may use current scalar
inputs and constants, not state or history. Multiple assumptions are conjoined.
Run `tools/rspecl-prove examples/formal/granted-selector.rhdl LaneSelector`
to see the conditional result. Substitute `GrantedSelector`, `RoutedSelector`
or `RegisteredRoutedSelector` to prove the corresponding parent.

The [parent RTL](../../examples/formal/granted-selector.rhdl) accepts arbitrary
requests, including simultaneous ones. Its verified arbiter drives the selector
with grants. Before using the selector's guarantee, the checker proves its
assumption from those wires. Driving the enables with the raw requests instead
yields a counterexample, not a restricted parent proof.

In the same example, `RoutedSelector` puts a conditional `LaneRouter` between
the arbiter and the selector. The router passes through or swaps the arbiter's
two grants. Once its own input contract is proved, its outputs can establish
the selector's contract. Both requests can still be asserted, and either swap
setting is legal. Connecting one routed grant to both enables fails at the
selector, with a parent input sample that replays in rspecsim. A child may
not use its own or a mutually dependent same-edge guarantee.

`RegisteredRoutedSelector` uses the same arbiter and router to feed a
`RegisteredLaneSelector`. Its leaf contract is
`assume exclusive = reset || !(enable_a && enable_b)`: reset permits either
or both enables and clears the word on the sampled edge. The pre-edge word
is not observed during reset. On other edges the output shows the previously
captured word; one enable captures its lane for the next sample, and neither
enable leaves the word unchanged. The [standalone leaf proof](../../examples/formal/granted-selector.rspl)
returns a conditional transaction contract: a capture reports the word held
before that edge. A parent must establish exclusivity on the selector's actual
enable pins before using that contract. The routed parent has no input restriction.
For a clocked contract, assumptions must admit both a reset and a non-reset
sample; they may not refer to history.

An assumption can also belong to a parent. In the [GatedCapture spec](../../examples/formal/gated-capture.rspl),
`assume capture_exclusive = reset || !capture || !(grant_a && grant_b)` permits
both grants on reset or while capture is disabled. The [wrapper RTL](../../examples/formal/gated-capture.rhdl)
gates the enables. The [standalone gate proof](../../examples/formal/gated-capture.rspl)
checks exclusivity at those enable pins and checks that the gate and selector
report the same capture and pre-edge readback. Its result retains
`capture_exclusive`; it cannot be stepped as an unconditional contract. One level up,
the [ArbitratedCapture proof](../../examples/formal/gated-capture.rspl)
uses the Arbiter grant contract to discharge the assumption on the gate pins.
It accepts unrestricted requests: an enabled tie reports the previous word
and stores lane A's word. Wiring raw
requests to the wrapper instead fails when both request on an enabled non-reset edge.

### Specify a parent without copying its implementation

The [ArbiterQueue contract](../../examples/formal/arbiter-queue.rspl) predicts
observable grants, head data, and transfers using one sequence of accepted
external words. The [RHDL circuit](../../examples/formal/arbiter-queue.rhdl) owns its
two Decoupled input lanes (`ingress[0]`, `ingress[1]`) and one Irrevocable
output (`egress`). Bind the model once, before simulating or solving:

```rhombus
#lang rspecl
import:
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("examples/formal/arbiter-queue.rhdl").ArbiterQueue as RtlArbiterQueue
  lib("examples/formal/arbiter-queue.rspl").ArbiterQueue

def top = elaborate(RtlArbiterQueue(4, ~depth: 2)).top
def model = ArbiterQueue(top)
```

In the spec file, import the circuit module as `rtl` and start the body with:

```rhombus
spec for rtl.ArbiterQueue:
  state pending: Seq(ingress[0].bits.type, depth) initially [] as cleared
```

The declaration defines `ArbiterQueue(top)`. It accepts any completed
specialization of that circuit family, not an unrelated circuit with the
same ports. Directly declared scalar inputs (including grouped declarations)
and the synchronous circuit’s implicit `reset` are lexical bindings. A clockless
`circuit` has no implicit controls. Directly declared interfaces expose sampled
input members (`ingress.bits`, `ingress[0].valid`) and output observation names
(`egress.valid`, `ingress[0].ready`). Directions and sorts come from the
elaborated interface, not from the spelling of a flattened wire. In ArbiterQueue,
`ingress[0].bits.type` comes from the input; `depth` comes from the parent’s resolved
constructor arguments, not a sampled input or a measurement of its child.
Integer and Boolean arguments (including keyword defaults) are available
by their local binding names. Prefix a binding with `_` to keep it private.
Local helpers and imports work as in ordinary Rhombus. Ports generated only
by runtime helpers do not introduce lexical names. Declare an input on the
circuit boundary if the spec needs to reference it by name.

For a synchronous spec, `step_spec` samples one clock edge; clock is not a data
input. For the stateless arbiter it evaluates one input sample. An observation such
as `observe egress.bits = front(pending) when !reset && valid` supplies the expected
value and its care condition, not a port declaration. Every signature output
must have exactly one correctly typed observation or be explicitly excluded
with `ignore`. The FIFO excludes `count` and `mask`: neither is a guarantee
that a parent may use when substituting the FIFO spec. Scalar `Bool` and `Bits(n)`
are supported; `Bits(1)` is not `Bool`. Events and abstract state belong to
the spec, not the physical signature. Once constructed, the model steps
without the RTL module.

On a non-reset edge with room,
lane 0 wins a tie. Retirement removes the oldest word; a full queue may
retire but cannot accept on that same edge. Reset clears the sequence and
hides the grants and head. Run it like any leaf with `step_spec`.

The [RHDL parent](../../examples/formal/arbiter-queue.rhdl) alone defines the wiring.
The fixed proof substitutes the verified Arbiter and ShiftQueue models at
the actual child instances and compares the result with the independent
contract. It checks ordering at the external ports, not by assuming the FIFO
received the winner. Run `moon run rhodium:formal-spec-test` for concrete
replay or `moon run rhodium:formal-test` for induction.

Concrete composition accepts ordinary specs. For formal substitution, each
child must have a successful refinement proof for that exact elaborated definition,
sampled port layout, and contract (including initial state and observation
care). A depth-one FIFO result cannot stand in for a depth-two FIFO, even if
their ready/valid interfaces look alike. Two occurrences of one proved
specialization can reuse its result, with independent state. A refinement result
does not survive re-elaboration. It justifies substituting that child, not
assuming that the parent wired it correctly. A supported parent becomes a
verified child only after its own reset, edge, and observation obligations
pass. The wrong-lane ArbiterQueue has proved children but earns no such result.

## Concrete specification API

`make_spec(inputs, state, initial, outputs, events, updates)` builds an immutable
model. The first two maps declare separate namespaces of string names and
types: `SpecBool()`, `SpecBits(width)`, or `SpecSeq(scalar_type, capacity)`.
Widths and capacities are positive. Values are Booleans, unsigned naturals
that fit their width, and immutable lists of at most the declared capacity.
`model.initial` is a specification seed, not an assumption about RTL startup.
For resetless Boolean or packed state, `initially arbitrary` records the
symbol `#'arbitrary`. Supply a fitting concrete value for every such field
before passing the state to `step_spec`. See [cycle proofs](../../rspecl/README.md#prove-a-synchronous-cycle-model).
The optional `~assumptions` map binds names to Boolean input predicates.

Build expressions using `literal`, `input_ref`, `state_ref`, Boolean `bool_not` /
`bool_and`, `bits_equal`, `bits_ule`, `bits_add`, or `bits_sub` for equal-width packed operands,
`signed_product(left, right)` for a full-width two's-complement product,
`sign_extend(word, width)` for non-narrowing signed extension,
`bits_concat(high, low)` for a word of their combined width,
deterministic `choose_if`, and `seq_empty`, `seq_full`, `seq_count`, `seq_at_least`, `seq_front`,
`seq_tail`, `seq_append`, `seq_any`, and `seq_contains`. Model construction checks the names and types of
references on both sides of conditionals, even in inactive branches. Output
and event maps contain `Observed(value, care)` fields; care defaults to true.

`step_spec(model, state, inputs)` takes exact bindings and returns three maps:
pre-edge `outputs`, the joint `events` on that edge, and `next_state`. False care
omits the key and does not evaluate its value. An observed false or zero remains
present. Every update reads the same old state; unassigned fields hold. Reading
or removing an empty head, or appending to a full sequence, is an error on an
executed path. Reset and which events it suppresses are authored in the model,
not imposed by the interpreter. The optional [symbolic step](DEVELOPING.md#symbolic-specification-step)
has the same care and update semantics; it returns a condition for when partial
operations are defined instead of throwing on a symbolic input. There is no
public RTL refinement query yet.

To check an observed FIFO trace without running Rosette, import
[`fifo-monitor.rhm`](fifo-monitor.rhm) and build `fifo_monitor(capacity, width)`.
Start with an empty list after reset and pass each batch to `step_fifo_monitor`:

```rhombus
def monitor = fifo_monitor(2, 3)
step_fifo_monitor(monitor, [5], {"retired": 5, "accepted": 0}) // [0]
step_fifo_monitor(monitor, [5], {"retired": 0})                // #false
```

A list (including `[]`) is the new oldest-first history; `#false` rejects the
batch. Unknown event names or ill-typed payloads are input errors. An empty
batch holds the history; `{"reset": #true}` clears it and cannot accompany a
transfer. Retirement checks the **old** head, so a full FIFO can replace one
word in a joint batch, but an empty FIFO cannot retire a new arrival. These
are permitted observations, not predictions of ready, valid, or progress.

For an RSPECL transaction view, [`rspecl/contracts/fifo.rspl`](../../rspecl/contracts/fifo.rspl)
exports `fifo_monitor(capacity, width, sampler)`. Supply an ordinary two-argument
pin sampler that returns a `reset` event and word-valued `accepted` and
`retired` events. Presence denotes the event, so a zero word still transfers.
The view starts empty and holds its live history on any rejected batch. This
helper describes behavior; only a successful refinement proof issues evidence.

To obtain those batches from RTL pins, declare a passive view as the body of
`spec for`, as in [QueuePair](../../examples/formal/queue-pair.rspl) and [QueuePairSeries](../../examples/formal/queue-pair-series.rspl):

```rhombus
spec for rtl.QueuePair:
  events transfers = pair_events(reset)
  transactions fifo_monitor(2 * depth, data.type.width, transfers)
  refinement:
    child a: ShiftQueue
    child b: ShiftQueue
    history upstream from a.q: Seq(data.type, depth)
    history downstream from b.q: Seq(data.type, depth)
    relate q = seq_concat(downstream, upstream)
```

In the example, `pair_events` uses two `rv_ports(valid, ready, payload)`
descriptors. Each names three physical scalar
ports. Their directions and types are checked against the elaborated circuit.
An unnamed `events` clause supplies sampled events without declaring a
transaction contract. To use the same sampler in a monitor, bind it with
`events transfers = …` and pass `transfers` to the monitor, as above.
Request the passive pin sampler with `QueuePair(top, ~event_view: #true)`
or the generic monitor with `QueuePair(top, ~transaction_view: #true)`. Without
a view keyword the request is for a cycle model, which this declaration does not
provide. [`sample_fifo_events(view, pins)`](fifo-view.rhm) takes
one map containing all pre-edge input and output samples except the clock
and returns the batch for `step_fifo_monitor`. An asserted reset suppresses
both transfers; otherwise both can appear in the same batch, even with a
zero payload. The view reads the actual ready and valid pins. It does not
drive them, certify the FIFO, or replace a cycle model.

Here `fifo_monitor` (from [rspecl/contracts/fifo.rspl](../../rspecl/contracts/fifo.rspl)) is the public
promise: ordered words of the elaborated width with at most twice the child depth outstanding
in each reset epoch. Only the private refinement names occurrences. The runner
follows the elaborated RTL connections and checks shared clock and reset;
the spec does not repeat the handoff. `seq_concat` joins the independent child
histories downstream-first, ignoring unused slots.
The generic proof certifies a two-word bound at depth one and a four-word
bound at depth two. Neither contract promises ready whenever space remains.

The [ShiftQueue spec](../../examples/formal/shift-queue.rspl) uses one pin
sampler for cycle events, passive replay, and its generic transaction monitor:

```rhombus
  events transfers = ready_valid_events(reset, ingress, egress)
  transactions fifo_monitor(depth, ingress.bits.type.width, transfers)
```

`ready_valid_events` is an ordinary function of the lexical reset and endpoints.
`ShiftQueue(top)` runs the cycle model; `ShiftQueue(top, ~event_view: #true)`
returns its passive sampler. `ShiftQueue(top, ~transaction_view: #true)`
returns the monitor specialized to that elaborated top. A named event reader
turns any sampler-domain predicates into named monitor guarantees on the same
pins. Its batch decoder is total; a batch outside the domain is rejected
and holds the monitor history. ShiftQueue samples
reset and each endpoint's `valid`, `ready`, and `bits`, not `count` or `mask`.
For two-bit ShiftQueues at depths 1–3 with pipe, flow, and flush disabled,
retirements preserve acceptance order since reset and occupancy is bounded
by depth. The transaction result does not promise readiness whenever space remains.

The [ArbiterQueue spec](../../examples/formal/arbiter-queue.rspl) shares its
two-lane sampler between the cycle model and the FIFO monitor. Each lane fires on
its own `valid && ready`. Two requests are fine; **two transfers on a
non-reset edge are not**. Concrete sampling rejects such a sample, and
certification must prove it impossible. The accepted word comes from the
lane that actually fired. [Run the hierarchical proof](../../examples/formal/arbiter-queue.rspl)
with `tools/rspecl-prove examples/formal/arbiter-queue.rhdl ArbiterQueue 2 depth=3`.
At two-bit width and depths 1–3 the runner follows the elaborated RTL handoff
and checks the FIFO's clock and reset. The proof uses only the Arbiter transfer
contract and the ShiftQueue FIFO contract. Reset starts an empty history, retirements follow
acceptance order, and at most `depth` words are pending. The parent transaction
proof does not certify the cycle model's ready timing or promise eventual service.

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

An `equivalent` result means no permitted input produces a difference. A
`counterexample` retains the assumptions, complete input assignment and all
differing outputs. Contradictory assumptions yield `vacuous`; an incompatible
interface or unsupported operation yields `unsupported`; solver uncertainty yields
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

The implemented deterministic operation contract is:

| Category | Supported operations |
| --- | --- |
| Structure | `rtl.input_port`, `rtl.output_port`, `rtl.wire`, `rtl.drive`, `rtl.instance` |
| Constants and bitwise | `rtl.constant`, `rtl.not`, `rtl.and`, `rtl.or`, `rtl.xor`, `rtl.any`, `rtl.all` |
| Modular arithmetic | `rtl.add`, `rtl.mul`, `rtl.sub` |
| Unsigned remainder | `rtl.urem` when query assumptions prove the divisor nonzero |
| Shifts | `rtl.shl`, `rtl.shru`, `rtl.shrs`, including unequal operand widths and overshifts |
| Comparisons | `rtl.eq`, `rtl.ult`, `rtl.slt` |
| Selection | total `rtl.mux_lookup`; non-overlapping `rtl.decode` with every output bit cared in every case and the default; `rtl.onehot_mux` when query assumptions prove its selector exactly one-hot |
| Packing and widths | `rtl.cast`, `rtl.concat`, `rtl.extract`, `rtl.zext`, `rtl.sext`, `rtl.trunc` |
| Aggregates | `rtl.record_create`, `rtl.record_get`, `rtl.vector_create`, `rtl.vector_get` |

Shifts include Rhodium's unequal value/amount-width normalization and defined
overshift behavior. Hierarchy is interpreted compositionally through driven
instance ports. Equal-width casts preserve the packed representation.

## Scope limits and fail-closed behavior

The equivalence query never invents values or assumptions for unspecified behavior.
Structural exclusions are rejected during preflight. When assumptions are
present, their feasibility is checked first; operation validity is then proved
before the requested query.

| Unsupported category | Current stop condition |
|---|---|
| Free or partial values | `rtl.dont_care`; any `rtl.decode` row or default with an uncared output bit |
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
| `moon run rhodium:formal-spec-test` | rspecsim FIFO steps against an independent list oracle; no solver required |
| `moon run rhodium:formal-test` | Fixed-priority arbiter and ShiftQueue refinement, FIFO-pair capacity and ordering, arbiter-to-FIFO winner ordering, symbolic/concrete spec agreement, and RTL equivalence, hierarchy, register stepping, replay, and fail-closed tests after a live Rosette/Z3 probe |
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
