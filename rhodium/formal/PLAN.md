<!-- Defines Rhodium's executable refinement model and milestones for composing reusable subsystem proofs. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Rhodium formal plan: executable specifications and hierarchical refinement

Rhodium's formal direction is to describe a block's permitted behavior in an
independent executable model, prove that its RTL refines the model, and let a
parent use the verified child model in place of its RTL. The first demonstration
is a pair of FIFOs: prove the leaf once, then prove ordering in the pair without
reading either child's RTL registers.

**Implemented today:** [rspecsim](README.md#concrete-specification-api)
executes a typed reference model and the FIFO example without Rosette. The
[symbolic spec step](DEVELOPING.md#symbolic-specification-step) interprets the same expressions
and agrees with the concrete step for the depth-two, two-bit FIFO. The
[RTL equivalence API](README.md#rtl-equivalence-api) checks combinational
equivalence. The [internal RTL stepper](DEVELOPING.md#register-transition-foundation)
provides pre-edge outputs, simultaneous register updates, and partial-operation
obligations for a supported single-clock hierarchy. It expands child state;
it does not prove refinement. Rosette stays optional and outside elaboration.

## Active roadmap: reusable refinement

The [three original milestones](#delivery-milestones) are delivered for the
stated FIFO specializations. Keep the existing division of proof work:
for a supported block, an author supplies RTL and an RSPECL spec,
including any private refinement hints. A caller selects a specialization and
supplies evidence for its immediate children. It should not need a new Rosette
procedure, evidence type, or knowledge of a grandchild to obtain a proof.

### What belongs where

| Finding in the current implementation | Destination |
|---|---|
| [FIFO monitor and observer](../../examples/formal/contracts/fifo.rspl) | Reuse these helpers for ordering and capacity. The runner must not know FIFO semantics. |
| [ShiftQueue](../../examples/formal/shift-queue.rspl), [QueuePair](../../examples/formal/queue-pair.rspl) and [QueuePairSeries](../../examples/formal/queue-pair-series.rspl) | Put storage relations at the leaf and compose only public histories. Keep counterexamples and concrete replays in tests. |
| [TwoTagROB](../../examples/formal/two-tag-rob.rspl) derives its tag order from typed child history; the [logged parent](../../examples/formal/logged-two-tag-rob.rspl) consumes public retirement history. The [stall spec](../../examples/formal/stalled-offer.rspl) declares its supplier and forwarding occurrence. | Keep implementation invariants and wiring roles in RSPECL. Use proofs on actual pins to discharge requirements; neither declaring a supplier nor matching a port shape is evidence. |

**Trust boundary:** ordinary Rhombus helpers may construct typed spec IR.
A relation, invariant, or pin mapping in `.rspl` is a *candidate to check*,
never evidence. The engine still owns actual RTL pin and occurrence identity,
types, clock/reset, care and definedness, feasible domains, independent child
states, initialization and preservation, and issuance of sealed results.
Keep adjacent-sample induction and exact forwarding as generic rules. Do
not put solver callbacks in specs, infer guarantees from a module name, or
treat a matching batch schema as proof that two monitors agree.

### Forward milestones

The migration to spec-authored refinement is the baseline, not the backlog.
[QueuePairSeries](../../examples/formal/queue-pair-series.rspl) already
proves ordering from supplied child contracts;
[BroadcastReceipt](../../examples/formal/broadcast-receipt.rspl) already
uses either of two implementations without opening the child. The
[delivery record](#delivery-milestones) and [formal contributor guide](DEVELOPING.md)
describe the existing proofs and independent oracles.

The following milestones are ordered. Each delivers a capability
a parent can use. A new sampler, one passing specialization, or one ported
example is work *within* a milestone, not a milestone of its own.

1. **Interchangeable arbitration, from library RTL to consumers (implemented).** Give the
   [fixed-priority Arbiter](../../flow/arbiter.rhdl) (default and eager-ready)
   and [RRArbiter](../../flow/rr-arbiter.rhdl) one shared transfer contract:
   an output handshake corresponds to exactly one input handshake with the
   same word, and no input transfers alone. Keep winner selection and raw
   ready-pin guarantees in the implementation-specific specs. Rotation after
   a transfer is a finite safety property; eventual service is not required.

   **Done when:** the same queue-ordering observer passes from each arbiter's
   transfer contract and a FIFO child contract, with no parent proof branch
   on arbiter policy. Check leaves at (lanes, width) = (1,1), (2,2), (3,8)
   and the queue parent at depths 1–3. Separately, keep the stronger
   [raw-ready capture client](../../examples/formal/granted-selector.rhdl)
   working with default grants and reject the eager substitution. Replay the
   two-idle-input case where both ready pins are high but neither lane fires.
   Retain wrong-winner and wrong-payload negatives: the former must fail the
   policy proof even when the weaker transfer contract still holds.

   Evidence: the [standalone proof](../../examples/formal/arbiter-queue.rspl)
   binds the [shared contract](../../flow/arbitration.rspl) to both
   clockless and clocked arbitration; the [ordering observer](../../examples/formal/contracts/fifo.rspl)
   uses the same theorem for each seal. The [capture replay](../../examples/formal/tests/capture-derivation.rspl)
   checks the raw-ready counterexample at the gate and at the parent's output.

2. **Compose a subsystem with independent backpressure end to end (implemented).** Connect
   the arbitrated FIFO to a broadcast stage. Specify the subsystem in terms
   of accepted input words and deliveries per recipient: after reset, each
   recipient's observed stream must be an ordered prefix of the accepted
   stream, and its unconsumed suffix must match its outstanding words. This
   accounts for loss and duplication without promising delivery to a stalled
   recipient. Use only immediate child contracts, including the shared
   [broadcast monitor](../../examples/formal/contracts/broadcast.rspl).

   **Done when:** one parent spec and observer work with both Broadcast and
   QueuedFork and with different arbitration policies. Exercise concurrent
   inputs, independent stalls, simultaneous last delivery and replacement,
   and reset with words outstanding. Reject and replay a crossed handoff
   payload and a dropped recipient. The parent proof may inspect its wiring,
   not the arbiter's priority state, FIFO registers, or fanout pending bits.

   Evidence: [ArbitratedBroadcast](../../examples/formal/arbitrated-broadcast.rspl)
   relates each recipient's outstanding suffix to its public fanout copy followed
   by the queue's public history, using seals at the two actual occurrences.
   The [observer](../../examples/formal/contracts/distribution.rspl) follows
   a marked acceptance through each recipient's outstanding suffix. The
   [mutant replays](../../examples/formal/tests/broadcast-traces.rspl)
   check crossed words and lost copies. No eventual delivery is assumed.

3. **Make the subsystem proof reusable by its caller (implemented).** Export the subsystem
   contract from milestone 2 and use it at a second hierarchy level. Prove a
   recorder emits one receipt per fully delivered word, in accepted order,
   even when recipients finish on different edges. The caller should name
   only the subsystem occurrence and the public contract; selecting the
   implementation and supplying its seal belong outside the caller's spec.

   **Done when:** the same standalone proof accepts seals for two different
   subsystem compositions without reproving their descendants. Reject a
   same-shaped contract missing per-recipient accounting and a recorder that
   counts only simultaneous deliveries. Provide one repeatable validation
   target covering the supported configurations, proofs, RTL/rspecsim replays
   and negatives, with no test-oracle imports in the proof entry points.

   Evidence: the [recorder spec](../../examples/formal/distribution-receipt.rspl)
   requests the [public distribution contract](../../examples/formal/contracts/distribution.rspl)
   at one occurrence and accepts that occurrence's seal. The [receipt observer](../../examples/formal/contracts/distribution.rspl)
   proves that the receipt count equals the minimum recipient delivery count
   in each reset epoch, and receipt *k* carries accepted word *k*. Run
   `moon run rhodium:check--formal-examples` for the proofs and
   `moon run rhodium:formal-test` for replay and both negatives.

4. **Derive client views from an existing seal (implemented).** The
   [capture client](../../examples/formal/gated-capture.rspl)
   projects a gate's exact word to a zero bit without losing its exclusive-grant
   premise. The [queue client](../../examples/formal/arbiter-queue.rspl)
   projects combined fixed-priority arbiter evidence to the shared transfer
   contract at the same pins. Neither projection reopens the source RTL.
   The [negative tests](../../examples/formal/tests/capture-derivation.rspl) reject both reverse
   implications and replay why idle eager-ready pins cannot enable capture.

5. **Discharge a real bridge's reservation premise (implemented per specialization).**
   [CompletionSystem](../../examples/formal/completion-system.rspl)
   uses separate producer and bridge seals. An accepted request reserves the
   slot until response **transfer**, not merely response valid. The bridge uses
   [Queue's public FIFO history](../../flow/queue.rspl), not its storage.
   The same proof takes the elaborated depth and both payload types. Only piped
   admission can replace a full retiring slot. The [proof and replays](../../flow/tests/formal/completion-traces.rspl)
   exercise immediate and delayed completions and reject a producer driven by
   raw requests and a valid-only reservation release. Coverage includes depths
   1–3 in both modes. Each seal proves safety of its own specialization, not
   eventual completion or a single theorem quantified over all parameters.

6. **Compose two independently reserved response lanes (implemented per specialization).** The
   [CHI scheduler spec](../../chi/subordinate/memory-controller.rspl) spends
   each tagged backend return against a prior issue of its own direction.
   The backend may delay or reorder returns. Each lane must retire complete
   records in its own **return** order, without borrowing the other lane's
   capacity. The [proof matrix](../../chi/subordinate/formal.json)
   exercises read/write depths (1,3), (3,1), and (2,2). The parent sees two
   CompletionQueue seals, not their FIFO storage. Backend memory semantics
   and eventual response are outside this theorem.

7. **Close the backend exchange and prove issue-to-retirement order (implemented per specialization).** Both
   SRAM and DPI use the same [scheduled return path](../../chi/subordinate/memory-controller.rhdl).
   Its [spec](../../chi/subordinate/memory-controller.rspl) composes the
   scheduler seal with an unconditional one-edge metadata supplier. The
   outermost premise checks only input request directions. A reset cancels
   the pending issue; the external observer builds expected records from
   accepted requests and the return-edge raw data, never from observed return
   metadata. The [matrix](../../chi/subordinate/formal.json) checks (1,3), the
   actual DPI occurrence at (3,1), and the actual SRAM occurrence at (2,2).
   This does not certify storage contents, CHI flit generation, or eventual retirement.

8. **Carry retirement safety to the CHI interface.** The
   [response monitor](../../chi/subordinate/memory-controller.rspl) projects the
   sealed backend's write history onto final beats only. Its read observer
   checks the returned data and identity against the accepted operation, and
   both slot observers use external handshakes, after RSP arbitration with
   DBID traffic. The [proof](../../chi/subordinate/formal.json) covers independent
   stalls, reset and final-beat release for multibeat operations.
   This is not complete CHI flit conformance, storage correctness, or a liveness claim.

9. **Prove CHI slot ownership across request and response boundaries.** The
   [production RAM refinement](../../chi/subordinate/ram.rspl) uses the
   [slot contract](../../chi/subordinate/subordinate-slots.rspl), response
   contract and three queue contracts. Allocation must choose a free owner;
   an external DBID transfer opens its write-data window, and only the final
   read DAT or write Comp transfer frees it. The requester's ordinary write
   DAT must name a granted, pending DataID. The [matrix](../../chi/subordinate/formal.json)
   proves ownership at limits 1–3. The [rsim fixture](../../chi/tests/rsim/chi-ram.cpp)
   fills two slots and checks that reuse waits until after the final transfer.

10. **Connect masked storage contents to CHI readback.** The
    [production RAM monitor](../../chi/subordinate/ram.rspl)
    composes the response seal with the [shared-port RAM seal](../../rhodium/std/sync-ram.rspl).
    It derives each beat address from the external request line and DataID
    within the aligned RAM region. A read snapshots the most recent enabled write to each
    byte; a stalled DAT must still transfer those bytes, not the current RAM
    word. Reset forgets which bytes were written without zeroing the SRAM.
    This is an inductive safety property, not a promise of eventual completion.

11. **Lift masked readback to external CHI transactions.** The
    [external monitor](../../chi/subordinate/ram.rspl)
    expands accepted read REQs in DataID order and associates write REQs with
    transferred DBIDs. It queues each accepted write-DAT's address, payload
    and byte enables. The public contract admits whole-beat snapshots in a
    consistent storage order. Only the refinement observes actual read/write
    issue to resolve that order. The proof runs on production `CHIRam` with six
    child contracts: slot custody, three queues, the response subsystem, and
    the masked SRAM. The parent RTL connects their actual pins.
    It predicts initialized bytes at read issue and checks them at DAT transfer.
    The [matrix](../../chi/subordinate/formal.json) checks two outstanding
    slots in 128 bytes of storage at 128, 256 and 512 bits per DAT.
    The [masked_readback theorem](../../chi/subordinate/ram.rspl) uses only
    the CHI-pin seal. A read after a completed masked write returns the
    merged word, and the adjacent beat is unchanged. An overlapping read
    may return either complete snapshot, never a mixture. The theorem
    checks feasibility separately from safety for both snapshots.
    The [rsim fixture](../../chi/tests/rsim/chi-ram.cpp) checks that an already
    offered, stalled DAT keeps its original data through the younger Comp.
    The requester premise uses only external CHI traffic: an aligned region,
    supported requests within it, and legal write-DATs for outstanding DBIDs.
    Native assertions are proof obligations under that premise. Unwritten
    bytes, arbitration priority and eventual service are not guaranteed.

12. **Prove production-sized synchronous memories.** The
    [1RW contract](../std/sync-ram.rspl) and [CHI readback monitor](../../chi/subordinate/ram.rspl)
    track one arbitrary address through reset, masked writes, read issue
    and stalled delivery. The [projection regression](tests/transition-checks.rkt)
    compares the reduced transition with exhaustive storage at small depths.
    The [SoC inventory](../../socs/configs/formal.json) checks all discovered
    SyncRam1RW specializations without a depth budget, including MiniSoC's
    64 KiB backing store. Mini requires both the CHIRam requester-conditional
    contract and the public `masked_readback` theorem. Its traces target
    every beat at every aligned region base. This proves per-word
    safety, not cache coherence or correctness of an entire SoC.

13. **Preserve CHI transaction identity across multibeat transfers.** The
    [CHIRam contract](../../chi/subordinate/ram.rspl) carries each read's
    return route and DataID with its masked snapshot until transfer.
    DBIDResp binds the oldest pending write to a free DBID. Comp must
    match that owner after all required DataIDs have arrived and all its
    stores have issued. Only Comp releases the DBID outside reset.
    These are inductive safety guarantees under the requester premise.
    The public `transaction_identity` theorem checks symbolic grant and
    completion responses, interleaved writes when multiple slots exist,
    and the route and DataID of every beat of a full-line read with
    unconstrained earlier payloads. Separate traces read back each beat
    by address after a reverse-order full-line write. Each case checks
    feasibility and admits idle gaps; it does not prove progress.
    The [CHI matrix](../../chi/subordinate/formal.json) covers limits 1–3
    at 128, 256 and 512 bits. [MiniSoC](../../socs/configs/formal.json)
    requires the same theorem for its 64 KiB RAM.

14. **Close the MiniSoC Home–RAM protocol boundary.** Check the production
    [MiniMemory](../../socs/mini-soc/main.rhdl) wiring between the noncaching
    CHIHNF and its dedicated 64 KiB RAM. Prove the RAM requester obligations
    before using its current responses. Conversely, check the Home's RTL
    assertions against all offers admitted by the RAM contract, including
    stalled offers. Retain only requester-side premises at this boundary.
    The [requester contract](../../socs/mini-soc/main.rspl) must preserve
    DBID/Comp and multibeat read identity and the initialized bytes at an
    arbitrary address. Require both symbolic trace theorems on that seal in
    the existing Mini inventory. Do not claim progress or cache coherence.

15. **Lower temporal safety into executable monitor history.** Use
    [sampled values and bounded responses](../../rspecl/README.md#temporal-safety)
    for pin guarantees, conditional premises and coverage. Preserve the
    ordinary monitor IR, named checks and checked history projections.
    Prove reset cancellation, overlapping deadlines and independent input
    samples with the existing runner. Use the same history primitives in
    stall, capture, retirement, memory and Home contracts and event-order
    observers. No liveness, unbounded temporal search or new solver path.

16. **Compose reusable protocol contracts on actual endpoints.** Attach
    [protocol guarantees and requirements](../../rspecl/README.md#reusable-protocol-contracts)
    alongside the functional monitor. Prove each promise from certified cycle
    behavior or a checked public projection. Match independent premises to
    unconditional sibling evidence by monitor semantics and actual samples,
    never by type alone. Exercise stalled offers, replaceable offers,
    fixed latency with flush, and per-lane credits with distinct return
    policies. Reject crossed lanes and unjustified projections.

17. **Prove the production single-beat routers compositionally.** Check
    [SimpleRouter](../../noc/rtl/router.rspl) on the request, response,
    snoop and data planes of all three [SimpleSoCs](../../socs/configs/formal.json).
    Discharge crossbar matching from allocator grants on the actual wires.
    Under legal offered routes, conserve accepted packets in the ingress
    Queue histories and prove eligible destinations, per-origin order and
    full payload integrity through transfer. This does not prove liveness
    or cover transit plans with ambiguous route ownership.

18. **Close the fixed-site CHI fabric.** Prove [injection and ejection](../../chi/noc/noc-adapter.rspl)
    against the validated CHI terminals. Use [region theorems](../../socs/single-core-soc/main.rspl)
    over actual sibling connections to discharge router and ejection premises.
    For each source–destination pair, the live ordered sequence consists of
    ejection-queue entries followed by router entries. Check its complete
    transition, including accepted and delivered flits on the same edge,
    on all four planes of each production SimpleSoC. Leave legal CHI targets
    explicit. This is a transport guarantee, not a coherence or progress proof.

19. **Prove the serialized device Home on production wiring.** Refine
    [CHIHNI](../../chi/home/home.rspl) against the accepted request, DBID,
    phase and received DataIDs. Use [device_transactions](../../socs/single-core-soc/main.rspl)
    to check the independent platform map, requester and device attachments
    and each Home injector's target requirement on all three SimpleSoCs.
    Pair handshakes across the Home, preserve full translated flits, and
    release the owner only on final read data or write completion. Combine
    these checks with the per-route transport obligations above. Requesters
    and devices must present legal CHI offers at the Home. This checks
    transaction handling, not a device's register semantics or liveness.

Keep these milestones within finite, single-clock safety and checked
specializations. Use the existing generic runner first. If a milestone
exposes a missing rule, demonstrate it with two clients and a failing
negative before extending the engine; do not add per-module proof dispatch.

## Delivery milestones

| Delivered milestone | Acceptance evidence |
|---|---|
| Execute a specification | Concrete and symbolic steps agree on the finite FIFO specialization. |
| Prove a leaf | Reset and inductive preservation pass for ShiftQueue at depths 1–3; a faulty payload replays from reset. |
| Prove a parent | Independent child specs give QueuePair ordering and capacity without child RTL registers. The depth-one ready-when-space counterexample remains reachable. |

See the [coverage inventory](../../examples/DEVELOPING.md#formal-coverage)
for the current proofs, mutant obligations and replays.

## What a module promises

A module can have three independent artifacts: its implementation, an executable
specification of permitted behavior, and evidence that the former refines the
latter. The specification need not use hardware registers or describe the
microarchitecture. A parent may depend on the spec only through an explicit
boundary: **which inputs the environment may supply, what the parent may
observe, and when it may observe it**.

Write `I ⊑ S` when, for every environment allowed by that boundary, every
observable finite execution of implementation `I` is permitted by spec `S`.
This is one-way inclusion, not equality. A fixed-priority arbiter could implement
“grant any requester”; the converse is false. Finite-trace inclusion alone
does not require an implementation ever to grant a request.

## Executable model

For the first checker, specialize widths and capacities at elaboration time.
Use finite two-state values, records, products, and bounded sequences. Model
one explicit rising-edge clock. A spec declares state, legal initialization,
typed inputs, and an atomic step. Its concrete and symbolic interpreters must
evaluate the same typed operations:

```text
step(old_state, sampled_inputs) -> (pre_edge_outputs, event, next_state)
```

Read all guards and right-hand sides from the old state and current inputs;
commit the next state simultaneously. Unassigned state holds. Simultaneous
actions must have a defined joint transition: compose disjoint updates, or
write an explicit combined rule. Reject conflicting writes without a rule;
source order is not a scheduler. For a deterministic cycle model there must be
exactly one defined step for every legal state and allowed input, including
idle cycles. Preconditions on an accepted action are not assumptions that
prevent an environment from *offering* that action.

Separate the pure spec IR and concrete interpreter from the solver adapter.
Keep the existing [RTL stepper](DEVELOPING.md#register-transition-foundation)
as the implementation semantics. Neither spec values nor Rosette terms become
RTL values, and ordinary elaboration does not run proofs. The implemented
[spec block](README.md#author-an-executable-spec) binds to a circuit’s inputs and declares state,
cycle observations, guarded events, and simultaneous updates. Refinement bindings
and theorem obligations remain separate proof code; a theorem is not a step.

## Observation, time, and reset

| View | What is observed | What substitution permits |
|---|---|---|
| Cycle | A sample on every edge: named control signals and declared data fields with explicit care conditions. | A cycle-sensitive parent may use the specified signals when cared. An idle edge still counts. |
| Transaction | An event records completed transfers and their payloads. An edge with no visible event may be erased. Simultaneous visible transfers are one event, not two independently reorderable actions. | A consumer restricted to this event stream may use order and values, not exact readiness, latency, or throughput. |

The view names every relevant port and direction, the sampling edge, and any
hidden or conditionally cared values. For example, comparing output payload
whenever `valid` is true is stronger than comparing it only at handshake. A
parent that branches on invalid payload, a hidden sideband, or a count of idle
edges cannot use a view that hides that information. A physical RTL parent is
not transaction-only merely because its ports are called ready/valid.

Initialization is part of the claim. The first FIFO proof starts from arbitrary
RTL bits, applies one explicit sampled reset, and proves that the resulting
state represents the empty sequence. Claims begin after that edge. Later reset
edges emit a public reset event, cancel transfers for this view, and start a
new empty epoch. Reset does **not** imply that physical pre-edge offers are
zero or that unused payload registers are cleared. A parent that observes those
offers during reset needs a stronger contract.

## What the checker must prove

Let `R(r,s)` relate RTL state to spec state; a mapping `s = α(r)` is the common
special case. Use an auxiliary invariant `Inv` if not every bit pattern is
reachable. For a fixed specialization the checker must discharge:

1. **Initialization.** Every permitted RTL start (or every state after the
   specified reset prefix) has a legal related spec start satisfying `Inv`.
   Show that the starting contract is feasible.
2. **Definedness.** Under the established invariant and environmental contract,
   every admitted input has a legal implementation step. Prove partial-operation
   domains and all active ordinary [RTL assertions](../core/README.md#clocked-assertions)
   as obligations. An assertion cannot constrain the search for its own failure.
   The fixed FIFO proof discharges the extracted step obligations at reset
   and on every related edge.
3. **Observation and preservation.** For every related invariant state, allowed
   input, and possible implementation step, find a legal spec step with the
   same observation and a related successor satisfying `Inv`. For an invisible
   transaction step the spec may stay put, but the relation must still hold.
   A visible transfer cannot be matched by stuttering. For a cycle contract the
   spec must account for exactly one cycle.

Bounded exploration is useful for debugging these obligations but cannot
produce a reusable induction result. A failed induction step may start in an
unreachable state: report that state and the failed obligation, not a claimed
RTL execution from reset. A reachable counterexample must replay from the
declared start with the complete inputs, observations, and first difference.
Report infeasible assumptions, unsupported semantics, solver uncertainty, and
replay failure separately; none authorizes substitution.

## The composition rule

For parent wiring and local logic `W`, the intended rule is:

```text
A ⊑ SA       B ⊑ SB       W[SA, SB] ⊑ SP       boundary checks discharged
-----------------------------------------------------------------------
                         W[A, B] ⊑ SP
```

The parent proof state is its local state plus one independent abstract state
per child occurrence. Instantiate a child's spec at the cut **before** lowering
the remaining RTL; flattening all registers and hiding their names afterward
does not qualify. The boundary checks are part of the rule:

- Match specialized interfaces, observation views, clock/reset epochs, and
  legal wiring. The parent may project to a weaker view for its own export;
  it cannot use that projection to erase signals its internal logic consumes.
- Prove each child's environmental assumptions from the parent contract,
  wiring, and already established facts. Check that the parent contract admits
  executions. Checking assumptions for satisfiability is not proof that the
  wiring satisfies them. Reject circular same-edge dependencies between
  assumptions and guarantees in the first checker.
- Bind leaf evidence to the implementation, spec, parameters, view, assumptions,
  and semantics that were checked. The parent proof depends on the child
  **contract**, not the child's implementation fingerprint. An implementation-only
  change requires new leaf evidence for that same contract; changing the view
  or a relied-on assumption invalidates the dependent parent claim.

Cycle-sensitive RTL cuts use the **operational** child spec. Event-only observers
and direct series wiring between two certified FIFO endpoints can use exported
theorems alone. A one-child wrapper with supported local RTL can also use
the child's FIFO theorem if it proves that every transfer is preserved.
General theorem-only composition remains future work. Parent verification
must consider all behavior those theorems permit. A theorem-only contract is
not automatically an executable replacement for simulation.

## Worked example: two queues, two different claims

Use [ShiftQueue](../../flow/shift-queue.rhdl) with fixed depth `N > 0`,
`pipe = false`, `flow = false`, and no flush. The independent model stores
only a sequence `q`, oldest first. In a non-reset cycle:

```text
in.ready  = length(q) < N
out.valid = length(q) > 0
out.data  = head(q) when out.valid             # otherwise not observed
take_in   = in.valid and in.ready
take_out  = out.valid and out.ready
next_q    = (tail(q) if take_out else q) ++ ([in.data] if take_in else [])
```

This defines idle, enqueue, dequeue, and simultaneous transfers without
evaluating `head` or `tail` on an empty sequence. A full queue cannot replace
its head on the same edge in this configuration. Map the compact occupied
prefix of RTL payload slots to `q`; prove compactness rather than assuming it.
If exported in the cycle view, `count = length(q)` and `mask` has exactly the
lowest `length(q)` bits set. Otherwise explicitly exclude those ports and
verify that the parent does not use them.

Connect A's output to B's input. The parent uses the children's **cycle**
contracts to determine all three handshakes; it exports a **transaction**
contract at the two external ports. Its abstract contents are `B.q ++ A.q`.
External dequeue removes the oldest element; external enqueue appends the new
element. Moving A's head to B's tail preserves that concatenation. If a transfer
coincides with either or both external handshakes, it is the *internal part*
that disappears, not the entire edge. Prove ordered payloads and capacity
`2*N` within each reset epoch. This is not a proof of eventual delivery.

**Required negative example:** use two depth-one queues. From empty, accept
`x` into A. Before the next edge A is full and B is empty. The chain reports
`in.ready = 0` even though occupancy is one and an ideal depth-two queue
reports `in.ready = 1`. On that edge A can move `x` to B, but cannot accept
`y`. This trace must refute the stronger readiness claim while leaving
transaction-order refinement intact. The transaction spec accepts idle steps;
it does not promise admission whenever space exists.

## Later extensions

Concrete simulation executes the spec directly. For future nondeterministic
`choose`, a simulation policy selects a legal outcome and records the choice
for replay. For example, “grant any requester” permits a lowest-index policy;
that one simulation does not establish anything about all arbiters. A theorem
about the spec must hold for **all** legal choices. Refinement instead requires
**each** implementation behavior to have **some** matching legal spec behavior;
the matching prefix must remain consistent. Reject nondeterminism in the first
checker rather than accidentally equating these quantifiers. Mixed RTL/spec
simulation must respect the same observation boundary as formal substitution;
a functional FIFO model is not a performance model without a timing contract.

The implemented reorder-buffer demonstration covers fixed tags A and B and
their first two-bit completion results, including stability under backpressure.
One-bit issue tokens distinguish adjacent generations within a reset epoch.
Rejection of old responses across token wrap or reset, and architectural squash,
remain beyond that proof. Unbounded
liveness, fairness, general multiport memory, multiple clocks, parameter-universal
proofs, and RTL generation from specifications are outside the first delivery.
