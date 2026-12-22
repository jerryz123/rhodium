<!-- Explains how to run and interpret the RSPECL proofs beside the example circuits. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Formal examples

These examples show what a parent can infer from a verified child's
public contract. Start with the [RSPECL guide](../../rspecl/README.md)
for the language, the [example catalog](../README.md#formal-verification)
for the full list, or [DEVELOPING.md](DEVELOPING.md) to change an example.

## Prove a pair of queues

With [Rosette installed](../../rhodium/formal/README.md#install-and-quick-start),
run these commands from the repository root:

```sh
tools/rspecl-prove examples/formal/queue-pair.rhdl QueuePair 2
tools/rspecl-prove prove --design examples/formal/queue-pair.rhdl --entry QueuePair --theorem ordered_pair 2
```

The first command checks the design. The second selects the ordering
theorem: since reset, the kth retirement must return the kth accepted
word. The [observer](contracts/fifo.rspl) can mark any accepted word.
It does not require that the word eventually retires. Proofs apply to
the selected specialization, not every possible parameter value.

### Capacity is not readiness

The [cycle model](queue-pair.rspl) predicts the pins on each edge.
In a depth-one pair, a word moving from the first stage into the
empty second stage can block a second offer. The transaction contract
only sees accepted and retired words. Both stages contribute capacity
even though the first stage cannot refill on that handoff edge.

To observe transfers on the physical pins, declare a passive view in
`transactions:`. This excerpt from [QueuePair](queue-pair.rspl)
shows the ordering contract with its separate cycle block omitted.

```rhombus
spec for rtl.QueuePair:
  child a: ShiftQueue
  child b: ShiftQueue
  transactions:
    events transfers = fifo_events(reset, ingress, egress)
    monitor = fifo_monitor(2 * depth, width, transfers)
    refinement:
      relate q = b.q.concat(a.q)
```

`fifo_events` samples the two grouped endpoints directly. It checks their
pin directions and payload types against the elaborated circuit.
An unnamed `events` clause supplies sampled events without declaring a
transaction contract. To use the same sampler in a monitor, bind it with
`events transfers = …` and pass `transfers` to the monitor, as above.
Request the passive pin sampler with `QueuePair(top, ~event_view: #true)`
or the generic monitor with `QueuePair(top, ~transaction_view: #true)`.
`QueuePair(top)` returns the full declaration's two-stage cycle model.
The passive view is a `PinEvents` value. To replay a pre-edge pin
sample, use `step_spec(view.sampler, {}, pins).events` with the sampler's
declared input sorts. An asserted reset suppresses
both transfers; otherwise both can appear in the same batch, even with a
zero payload. The view reads the actual ready and valid pins. It does not
drive them, certify the FIFO, or replace a cycle model.

### Reuse the pair as a verified child

To use two proved parents as children, run the [series example](queue-pair-series.rspl):

```sh
tools/rspecl-prove --child front examples/formal/queue-pair.rspl QueuePair \
  --child back examples/formal/queue-pair.rspl QueuePair \
  examples/formal/queue-pair-series.rhdl QueuePairSeries 1 2 2
```

Prove `front` and `back` for this elaboration, then pass their seals by RTL
occurrence name. The series transaction proof requires a FIFO contract of
twice each site's depth. Its cycle proof also requires each seal to carry
the certified pair model with `upstream` and `downstream` state.

```rhombus
prove_design(top, spec.QueuePairSeries, ~children: {"front": front, "back": back})
```

In Racket the keyword is `#:children`. Omitting it selects recursive proof
for children with a proof recipe; for a shared FIFO contract, supply a seal or
use `--child` to select the implementation to certify.
Supplying it disables child proof for this call: missing and extra names are
errors, and each seal must match the actual RTL definition and declared public
view. The parent still discharges child premises at the actual RTL pins and
proves its own contract.

The [series spec](queue-pair-series.rspl) puts the downstream
pair's pending words before the upstream pair's. The runner follows the elaborated
RTL wiring to prove that an internal transfer preserves this combined sequence.
This ordering proof needs only the two public histories. The same run also
checks the cycle predictions against the two pair models. The length of
each stage's live sequence determines its occupancy flags. Only the leaf
proof needs to interpret the physical storage.

The capacity is `2 * (front_depth + back_depth)`. With depths (1, 2),
six words fit, but the chain can still refuse a second offer.

## Arbitration and buffering

The [ArbiterQueue RTL](arbiter-queue.rhdl) owns the port types, number
of lanes and queue depth. Bind the [spec](arbiter-queue.rspl) to a
specialization before simulating or solving:

```rhombus
#lang rspecl
import:
  lib("rhodium/frontend/foundation.rhm").elaborate
  lib("examples/formal/arbiter-queue.rhdl").ArbiterQueue as RtlArbiterQueue
  lib("examples/formal/arbiter-queue.rspl").ArbiterQueue

def top = elaborate(RtlArbiterQueue(4, ~depth: 2)).top
def model = ArbiterQueue(top)
```

The spec gets `ingress[0].bits.type` from the input and `depth` from the
resolved parent arguments, not from inspecting a child.

The [clockless Arbiter](arbiter.rspl) has no register relation
or reset. Its private cycle refinement declares when each output matters and
which physical handshakes carry the accepted and outgoing payloads. The runner
checks these against the cycle spec for arbitrary inputs, including both lanes
offering at once. It then derives the existing public grant monitor, which samples
each lane's ready pin independently and does not expose the transfer payloads.
For a consumer that needs the word, the same spec exports `arbitrated_transfers`.
`extend_leaf_transactions` conjoins the grant monitor with stateless guarantees
from a transaction view bound to the same elaborated leaf (or a helper over
its input types). The runner proves the whole conjunction:
one output handshake per accepted input, carrying that lane's actual word.
Exclusivity is enough to use the gate contract, but not enough to say which
word the parent captured. The lane-priority guarantees supply that second fact.

If the client needs only **which word transferred**, it can bind the
[shared arbitration contract](../../flow/arbitration.rspl).
On a non-reset sample an output handshake matches exactly one input handshake,
with identical payload. The contract says nothing about idle ready or which
contending lane must win. Supply fixed-priority, eager-ready, or
[rotating-priority](../../flow/rr-arbiter.rspl) evidence to the same
[`queue_order` declaration](arbiter-queue.rspl). For cycle timing, `ArbiterQueue`
selects the matching arbiter model and proves the ready pins and queue
updates for the configured policy.
The raw-ready capture client is deliberately different: with capture enabled
and neither input valid, eager mode asserts both readies. No word transfers,
but those pins violate the gate's exclusive-enable premise.

The [ArbiterQueue spec](arbiter-queue.rspl) shares its
input sampler between the cycle model and the FIFO monitor. Each lane fires on
its own `valid && ready`. Two requests are fine; **two ingress transfers on a
non-reset edge are not**. Concrete sampling rejects such a sample, and
certification must prove it impossible. The accepted word comes from the
lane that actually fired. [Run the hierarchical proof](arbiter-queue.rspl)
with `tools/rspecl-prove examples/formal/arbiter-queue.rhdl ArbiterQueue 2 depth=3`.
At two-bit width and depths 1–3 the runner follows the elaborated RTL handoff
and checks the FIFO's clock and reset. The ordering proof uses the arbiter
transfer contract and the ShiftQueue FIFO contract. Reset starts an empty history, retirements follow
acceptance order, and at most `depth` words are pending. The parent transaction
proof does not certify the cycle model's ready timing or promise eventual service.

Fixed priority gives lane 0 the first opportunity. Eager ready can also
advertise idle lanes before the winner. Round-robin priority starts after
the last accepted lane and returns to lane 0 on reset. A full queue can
retire its oldest word but cannot accept on that edge. Reset clears the
sequence and hides the grants and head. Run the model with `step_spec`.

The [nested example](buffered-arbiter-queue.rhdl) adds
a one-entry ShiftQueue after that proved ArbiterQueue. Its [parent spec](buffered-arbiter-queue.rspl)
runs as a single rspecsim model via `BufferedArbiterQueue(top)`. A sequence holds the
unretired words in order. An output-valid bit tracks whether the oldest is available
this cycle. Retiring a word leaves a refill bubble even when more words are pending.
The `refinement:` in `cycle:` checks these predictions against the certified
ArbiterQueue and ShiftQueue cycle models connected by the actual RTL wiring.
The `refinement:` in `transactions:` uses the two child transaction contracts
on the elaborated RTL wiring. Every retirement returns the oldest accepted
word, and at most 2, 3, or 4 words are pending for front depths 1, 2, or 3.
It does not need to know which lane wins a tie. Available space alone
does not guarantee admission.

[GatedArbiterQueue](gated-arbiter-queue.rhdl) closes
admission on reset. Otherwise the previous edge's enable controls new transfers.
Closing the gate still lets queued words drain. The [cycle proof](gated-arbiter-queue.rspl)
checks this timing using the wrapper's admission register and the certified
ArbiterQueue cycle model. The independent transaction proof checks that each
public acceptance or retirement matches the child's transfer and payload
on that edge. Ordering and capacity
(1, 2, or 3 words) follow without knowing when the child is ready.

## Selectors and conditional capture

A combinational or single-clock leaf can declare a named Boolean input assumption. For example,
the [two-lane selector](granted-selector.rspl) declares
`assume exclusive = !(enable_a && enable_b)`. Neither lane need be enabled:
idle returns zero. One enabled lane returns its word. Both enabled is outside
the contract; rspecsim rejects that sample. Assumptions may use current scalar
inputs and constants, not state or history. Multiple assumptions are conjoined.

The [parent RTL](granted-selector.rhdl) accepts arbitrary
requests, including simultaneous ones. Its verified arbiter drives the selector
with grants. The cycle proof checks the selector's assumption on those wires
before using its predicted output. The transaction proof checks the same
assumption independently using the arbiter's public grant contract. Wiring
raw requests to the enables yields a counterexample.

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
enable leaves the word unchanged. The [standalone leaf proof](granted-selector.rspl)
returns a conditional transaction contract: a capture reports the word held
before that edge. A parent must establish exclusivity on the selector's actual
enable pins before using that contract. The routed parent has no input restriction.

An assumption can also belong to a parent. In the [GatedCapture spec](gated-capture.rspl),
`assume capture_exclusive = reset || !capture || !(grant_a && grant_b)` permits
both grants on reset or while capture is disabled. The [wrapper RTL](gated-capture.rhdl)
gates the enables. The [standalone gate proof](gated-capture.rspl)
checks exclusivity at those enable pins and checks that the gate and selector
report the same capture and pre-edge readback. Its result retains
`capture_exclusive`; it cannot be stepped as an unconditional contract. One level up,
the [ArbitratedCapture proof](gated-capture.rspl)
uses the Arbiter grant contract to discharge the assumption on the gate pins.
It accepts unrestricted requests: an enabled tie reports the previous word
and stores lane A's word. Wiring raw
requests to the wrapper instead fails when both request on an enabled non-reset edge.

Use `prove-design` for both levels of a wrapper. For example, the gate
forwards the registered selector's events under an input assumption. The
outer parent uses the two child proofs on the real wiring.

```racket
(define gate-proof (prove-design gate-top GatedCapture))
(prove-design parent-top ArbitratedCapture
              #:children (hash "gate" gate-proof "arb" (prove-design arb-top Arbiter)))
```

The gate drives each enable with `capture && grant`. Its declared
`capture_exclusive` therefore establishes the selector's `exclusive` premise.
The gate proof checks reset and non-reset feasibility and retains
`capture_exclusive`. Its cycle refinement relates the held word to the
selector's `last_word` and checks readback on every non-reset edge.
Its transaction refinement independently checks forwarding on captures.
Passing the bare gate view asks for an unconditional theorem and fails on two
active grants. A consumer must discharge the retained predicate on its wiring
before using the gate's guarantee.

The [one-bit view](gated-capture.rspl) promises that,
on capture, readback is zero exactly when the previous winner was zero
(initially true after reset). It does not promise which nonzero word is read.
The checker proves the same pin premises first, then proves the relation
at reset and across active edges. It does not require identical monitors.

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
guarantee, not a behavior claimed for the RTL.

## Stalls and replacement

The [shared ready/valid monitor](../../rhodium/std/ready-valid.rspl) samples
**valid and payload before transfer**. After any non-reset edge with valid high
and ready low, the next sample must still be valid with the same word, including
on a handshake. Reset cancels the obligation; nothing requires ready to rise.
The [ShiftQueue spec](shift-queue.rspl) declares `guarantees irrevocable(egress, reset)`
alongside its FIFO monitor. The runner proves the RTL-to-cycle refinement,
then checks adjacent samples.
FIFO transaction ordering alone
cannot supply it: two traces can retire the same words but differ while stalled.

The recorder declares `requires stable_offer(offers)` on its input pins.
The supplier and recorder both use `history pending = past(stalled)`
(or the equivalent inline stall predicate). The type of the previous
word comes from the offer event.
Its public receipt remembers only `pending`. Inside the recorder's
`refinement:`, `requirement.last` reads the input monitor's own
history. The checker proves that the RTL's saved word equals `requirement.last` while
tracking a stall; that word is not part of the receipt history available to a
parent. A thin wrapper can forward the same receipt, but must retain the
stable-offer requirement on its **own** input pins. Its spec declares
`child recorder: StallConsumer`, repeats `requires stable_offer(offers)` on
its local sampler and uses `forward recorder` in the transaction refinement.
At the outer cut the runner finds the matching guarantee and checks equality
of the samples on the actual wires. No supplier path is needed.

The separate cycle proof tracks the first saved word even if the offered
payload later changes. Readback is observable when the pre-edge stall flag
is set and reset is inactive. The wrapper and buffered parent use the
certified child state for that condition. The stable-offer requirement
enters only the transaction proof.

The [standalone proof](stalled-offer.rspl) takes only
the elaborated top and its spec. The forwarding proof checks that the external `payload` drives the recorder's
`word` on every valid sample, including stalls. It checks the other input
fields and the outgoing receipt as well. Only the outer proof, which connects
ShiftQueue's sealed stability guarantee, is unconditional. It proves that a
handshake following a stall reads back the **first** stalled word without
knowing the recorder's occurrence name or inspecting its registers.

The [width-parameterized OfferRegister proof](offer-register.rspl)
demonstrates the opposite stall policy. A Valid update installs a new word even
while the old offer is stalled. When an update and an egress handshake coincide,
`delivered` contains the old word, `installed` contains the new word, and the
next non-reset sample offers the new word. Without an update a transfer empties
the slot. Reset starts an empty epoch; no delivery or installation is reported
on that edge. The [spec](offer-register.rspl) does not
promise that every installed word will be delivered.

The [OfferQueue parent](offer-queue.rhdl) feeds this
register into a one-word ShiftQueue. Its [cycle model](offer-queue.rspl)
predicts `handoff_ready` from the FIFO's pre-edge occupancy. A full FIFO
accepts the next offer only on a later edge after retirement. The cycle
proof checks both slots against the certified child models on the RTL wiring.
The transaction monitor uses the public `handoff_ready` pin to tell when
a pending word commits. If A commits as B is installed, A retires first.
Installing C while the FIFO is stalled can replace B and give retirements
A, C. The ordering proof makes no eventual-delivery guarantee.

## Retirement and logging

[TwoTagROB](two-tag-rob.rhdl) uses a verified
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

The [ROB cycle proof](two-tag-rob.rspl) checks grant
priority, completion capture and retirement timing using the certified
ArbiterQueue cycle model and the ROB's own logic and registers.
The separate retirement proof uses ArbiterQueue’s public history. At most
two granted tags are outstanding. Each retirement is the oldest outstanding
grant, and its `retire_result` equals the payload of **that allocation's first
matching-generation completion** on an earlier edge. Later pulses cannot
replace it, even while retirement is stalled. This proof checks data on
transfer only; grant priority and stability of a stalled offer remain cycle claims.

The [retirement monitor](ordered-retirement.rspl) pairs `issued` with
`issued_gen`. A present false tag means A; a present false generation
means zero. Omitting one partner rejects the edge. The same monitor is
combined with the recorder's `last_record` in the logged design.

The [ROB spec](two-tag-rob.rspl) describes the implementation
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

[LoggedTwoTagROB](logged-two-tag-rob.rhdl) forwards
the ROB interface and adds a one-entry record of the last retirement.
`LoggedTwoTagROB(top)` predicts the ROB outputs and the pre-edge record.
Use `~transaction_view: #true` to check the sampled outputs. The cycle model
omits recorder readback on a reset edge. After reset, `has_commit` is false
and the model omits `last_tag` and `last_payload` until the first transfer.
On a non-reset edge with
`retire.valid && retire.ready`, the next record contains the retiring tag
and its first matching-generation completion payload. Otherwise the record
holds, even when the stalled offer differs from the saved record. Proving the
[RSPECL spec](logged-two-tag-rob.rspl) uses the sealed ROB
cycle model to drive the recorder RTL and the ROB's transaction contract
to prove the recorder's public history independently.
The `ordered_commit` theorem consumes the public recorder seal alone. It
shows that the sample immediately following the kth retirement in a reset epoch,
unless it is itself a reset, reads back the kth grant's tag and its first matching-generation completion
payload. This holds even on back-to-back retirements; it does not promise that
the kth retirement occurs.

The [spec](two-tag-rob.rspl) guarantees rejection of a
duplicate from the immediately previous use of the same tag **within a reset
epoch**. It does not identify the true age of a matching response. After two
reuses, or after reset, an old token may match again. Systems needing protection
there must drain old responses or prevent token reuse until they can no longer
arrive. No eventual completion is assumed.
