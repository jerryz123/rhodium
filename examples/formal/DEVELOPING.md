<!-- Guides changes to example proof relations, reusable contracts, and differential replays. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing the formal examples

Read the [walkthroughs](README.md) for the observable contracts and the
[example coverage guide](../DEVELOPING.md#formal-coverage) for the matrix
and regression policy. This guide explains how to maintain the relations
between the example circuits and their specs.

## Ownership and proof boundaries

Keep example RTL, its spec and its theorems together. A Flow circuit can
also have an example spec here. Use the [shared runner](../../tools/rspecl-prove)
for both; a passing replay is not proof evidence. Specialize contracts on
the actual elaborated top. Do not hardcode child parameters or reproduce
the RTL connection map. A parent can use certified cycle state or public
transaction history, never a sealed child's registers.

## Queues and ordering

[ShiftQueue](shift-queue.rspl) alone decodes the occupied prefix of RTL
slots. Ignore unused payloads. The cycle relation checks both the
projection and when outputs matter. Derive the public history from the
same sequence. [FIFO helpers](contracts/fifo.rspl) sample the physical
handshakes and own the monitor and ordering observer.

- [QueuePair](queue-pair.rspl) reuses a leaf seal at two occurrences but
  needs two independent histories. Concatenate downstream before upstream.
  The cycle model predicts each stage's admission separately.
- [QueuePairSeries](queue-pair-series.rspl) selects implementations in
  [formal.json](formal.json). Match the shared contract capacity at each
  occurrence, even when the two depths differ.
- [Queue regressions](tests/queue-negatives.rspl) distinguish a wrong
  specialization from a broken handoff or reversed history. A valid-gated
  ready can preserve transfers. An ignored mask cannot supply the head
  even when their widths match.

[Queue traces](tests/queue-traces.rspl) reach all 21 depth-two, two-bit
contents by real enqueues, then try all 32 input samples per state.
Check count and mask independently of the public transfer contract.
Register probes cover reset from all 64 images and the hole assertion.
Replay a corrupt stalled head from a reachable prefix and check the
reference on the same traffic. The series replay counts six accepted
words on physical pins and compares them with the full drain.

## Arbitration and capture

Check [Arbiter](arbiter.rspl) ready pins independently of the grant
equations. Valid data and chosen index matter even under backpressure.
[ArbiterQueue](arbiter-queue.rspl) needs the winning **payload**, not
merely exclusive handshakes. Keep the transfer view independent of policy.
The [wrong-lane and undersized variants](tests/queue-mutants.rhdl)
must use the intended parent contract. Contested traffic exposes a losing
word; two offers without a dequeue expose an undersized FIFO.

- [BufferedArbiterQueue](buffered-arbiter-queue.rspl) places the tail's
  oldest word first. Crossed lane data and bypassed handoff ready must
  fail on the actual wiring. [GatedArbiterQueue](gated-arbiter-queue.rspl)
  proves equal batches as well as gate timing. A closed-gate transfer
  breaks both obligations.
- [Selectors](granted-selector.rspl) establish exclusive grants before
  using the router, then exclusive routes before using the selector.
  Check each occurrence and require both reset and active domains.
- [GatedCapture](gated-capture.rspl) retains `capture_exclusive` when
  projected to one bit. [Capture regressions](tests/capture-derivation.rspl)
  distinguish a duplicated grant or raw-request wiring failure from an
  inverted reset relation and a claim of exact nonzero readback.
- [StallConsumer](stalled-offer.rspl) needs stable offers, not just
  ordered transfers. [Offer regressions](tests/offer-negatives.rspl)
  substitute a FIFO-only seal and replay payload changes and reset.

## Distribution and retirement

[Broadcast regressions](tests/broadcast-traces.rspl) distinguish evidence
for the wrong implementation from a weaker monitor on the correct child.
Check both fanouts, split delivery, replacement and last-delivery receipts.
Keep feasibility checks separate from the observer's safety claim.

[TwoTagROB](two-tag-rob.rspl) reconciles retirement-driven RTL generations
with issue-driven spec generations. Prove pending words encode legal tags
before interpreting them. Use only the order child's public history for
the retirement relation. Match both completion banks, but compare stored
payload only under care. The [ordered observer](ordered-retirement.rspl)
tracks one arbitrary allocation and its first matching completion.
[LoggedTwoTagROB](logged-two-tag-rob.rspl) consumes the ROB seal. Relate
the recorder's resetless tag and payload only while occupied.

[ROB traces](tests/rob-traces.rspl) cover younger-first completions,
stalled duplicates, generation reuse, swapped banks and a valid-only
recorder. Keep the [independent oracle](tests/two-tag-rob-test.rhm)
based on integer allocation serials; compare low bits only at the interface.
It checks 4,928 concrete cases, not a restriction on symbolic inputs.

## Validate a change

Update the [proof matrix](formal.json) for supported specializations
and the [regression inventory](tests/formal.json) for replays and expected
failures. Run the affected targets from the repository root:

```sh
moon run rhodium:check--formal-examples
moon run rhodium:check--formal-regressions
moon run rhodium:formal-spec-test
```
