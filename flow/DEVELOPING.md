<!-- Defines flow library ownership, dependency boundaries, and focused validation. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing the flow library

Read [README.md](README.md) for public contracts and the repository
[DEVELOPING.md](../DEVELOPING.md) for contribution rules. This package owns
streaming components and their configured topology stages, not language syntax.

## Dependencies and ownership

Arrows mean “uses.” Keep the dependency direction one-way:

```mermaid
flowchart TD
  Consumers["Cores, SoCs, CHI, NoC, devices"] --> Facade["flow/main.rhdl"]
  Consumers --> Components["Focused flow modules"]
  Facade --> Components
  Facade --> Std["rhodium/std protocols and utilities"]
  Components --> Support["ready-valid-support.rhdl"]
  Support --> Std
  Components --> Std
  Components --> Language["Public #lang rhodium"]
  Std --> Language
```

- `main.rhdl` only aggregates exports. Keep each family independently importable.
- Focused modules own circuit state, handshakes, routing, arbitration, and
  protocol conversion. `ready-valid-support.rhdl` owns shared source
  normalization and configured-stage type information.
- `rhodium/std` retains the nominal ready-valid, credited, and flit definitions,
  counters and generic reductions. Re-export existing types;
  do not duplicate their declarations. Standard-library modules must not import
  `flow/`, including its facade.
- Use the public language and approved `rhodium/std` modules only. Do not import
  compiler implementation, analysis, backend, formal, or downstream domain code.
- Generic interfaces, `InterfaceHandle`, `InterfaceTransformResult`, connection
  checks, and topology metadata belong to the frontend. Flow implements stages
  through those public mechanisms, not its own graph or IR.
- `event.rhdl` owns transparent checkpoint adapters and publishes public
  metadata. Analysis and runtime instrumentation stay in `rhodium/event`; flow
  must not import that package.
  Missing ancestry is reported by the consumer's partial mode. Its `trace_edge`
  helper records a named retained-state causal relation through the frontend;
  it must not add functional wiring or move analysis into `flow/`.
  Checkpoint `~parents` and late `trace_parents` forward existing annotated
  endpoints to the same frontend selection metadata; backward path discovery
  and shadow transport remain compiler-owned. Both checkpoint protocols support
  `~when` without changing functional transfers.
- `offer-decoupled.rhdl` owns best-effort Valid-to-Decoupled wiring;
  `to-decoupled.rhdl` retains the checked same-cycle acceptance contract.
  Keep fault/replay policy downstream. Event observation gating in `event.rhdl`
  changes only the observed valid predicate, never functional protocol wiring.

The exact direct-import inventory lives in
[`rhodium/DEVELOPING.md`](../rhodium/DEVELOPING.md#flow-library-dependencies).
Update it for every import change. The repository
[boundary checker](../tools/check-boundaries.sh) enforces library imports,
reverse-dependency restrictions, and inventory coverage.

## Changing a component

`multi-queue.rhdl` separates the count-based handshake from the compacting
bank. The superscalar issue window uses the bank inline so it can compute
full-group admission directly from a contiguous issue mask and retain its
own trace bindings. Keep the shift predicate equivalent to a nonzero
accepted removal count. `shared-queues.rhdl` instead composes a free list
and per-queue links around a single payload bank; it does not move payloads
between rows.

[`async-queue.rhdl`](async-queue.rhdl) owns the dual-clock FIFO. Keep binary
addresses local, launch registered Gray values, and retire a slot on dequeue,
never prefetch. The memory capture evidence attaches only to the guarded head
register. Run `FIXTURE=async-queue bash tools/testing/circt/run.sh` for independent
clocks, wraparound, stalls, and coordinated flush.

`queue.rhdl` owns single-clock pointer-based FIFOs; `shift-queue.rhdl` owns shallow
fixed-head FIFOs. Keep their handshake options equivalent without changing
the storage architecture of existing `Queue` consumers. The `shift-queue`
backend fixture checks both implementations against a transaction scoreboard.
It also compares configured `shift_queue` stages with explicit instances.
The configured stage uses the common source normalization and dependent
topology result contract; do not attach pointer-queue lineage metadata to
shifted storage. Its intrinsic retained-window contract samples the head-valid
bit, registered count, actual store/removal, optional empty bypass, and explicit
flush. The `event-frontend` scoreboard exercises traced flow-through storage
and cancellation; `shift-queue` covers all handshake options and depths.

1. State the public type, timing, reset, handshake, priority, and invalid-input
   contract in README. Keep application-specific routing and policy downstream.
2. Choose a focused module. Use an inline transform when no additional state
   or hierarchy is needed; use a named generator for state and explicit ports.
3. Preserve public APIs and nominal protocol identity. Add an export to the
   facade only when it belongs to the streaming family.
4. Validate host parameters during elaboration and test observable behavior
   using existing focused simulations. Do not add an elaboration snapshot for
   every circuit. Host tests are for static information, pure host policy,
   protocol compatibility, or meaningful invalid uses.

## Protocol preservation

Keep trace semantics with the implementation. Primitive modules declare
`describe_interface_contract` using local controls; configured adapters describe
their child for presentation without supplying a second model. Inline adapters
use `describe_interface_transform(..., ~trace_model: ...)`. These share one
frontend contract model and occurrence-aware event analysis. Name control
declarations when a module contains multiple independent regions. Do not
summarize composite modules across internal checkpoints or contracted children.
See the [interface API](../rhodium/frontend/layers/README.md) for validation rules.

`CompletionQueue` composes gate/conversion contracts for request-to-issue and
completion-to-response traversal; its child queue owns response storage lineage.
Reservation accounting does not associate requests with completions: the
external execution path must carry that ancestry, including when results return
out of request order. `completion-queue-trace` checks both admission policies,
reordered returns, backpressure, replacement, and reset against public transfers.

The event pipeline, elastic, queue, arbiter, and broadcast fixtures exercise
direct instances against configured reference lanes, actual control sampling,
and traversal through presentation wrappers. Keep those behavioral checks when
changing how contracts are attached; elaboration alone does not establish
reset, simultaneous-transfer, or backpressure correctness.

`ValidArbiter` certifies its actual one-hot grants without introducing readiness
or retaining losing occurrences. Its configured adapter delegates to that
intrinsic contract. The `rv5stage-fetch-source` fixture checks nested Valid
selection through replay/restart replacement and held cursor feedback.
Both fixed-priority payload arbiters also certify pending-offer selection:
their grants select the displayed payload independently of downstream readiness.
This preserves stalled ancestry after merges without promising stable Decoupled
offers or changing hardware.

`OfferRegister` owns its retained trace contract. Capture on every update;
release the old owner on occupied replacement or accepted output, with capture
taking priority. Do not require acceptance before replacing a stalled offer.
`event-offer-register` checks exact parents through replacement, simultaneous
delivery/update, drain, and reset. RV5Stage's core CMO/WRS fixtures check reuse
under completion gating and ownership-selected arbitration.

`retained-selection.rhdl` owns only an occupied bit and an encoded owner.
Its `selected` bypass and registered-only `retained` output must remain distinct:
the latter lets CHI inspect ownership before constructing candidate eligibility
without adding a combinational cycle. Capture does not replace an occupied
owner, and release wins. Keep source validity, payload muxing, priority rotation,
and capture/release policy with the consumer. Do not declare payload-storage
lineage on this control-only component; the caller's existing selection and
transaction-lifetime contracts still own causal attribution.
`retained-selection` checks 1/3/5-way operation, reset, empty candidates,
idempotent capture, event collisions, and invalid capture. `packet-rr-arbiter`
checks that the first stalled offer remains unlocked and that acquired ownership
survives packet bubbles. CHI Home and `event-home` cover its stronger stall policy
and unchanged transaction lineage.

`GrantDemux` and `GrantMerge` own event tracing for their functional grants.
`GrantCrossbar` and its configured adapter delegate tracing to these children.
The [crossbar cycle spec](crossbar.rspl) independently predicts all pin values
and checks transfer conservation. Reuse its `matching` predicate when proving
a grant producer. Run `tools/rspecl-prove check --suite flow/formal.json --case grant-crossbar`
to check traversal under that condition.
Keep `GrantMerge` payload selection independent of input validity: registered
execution grants must permit payload-dependent readiness without coupling WB
replay to the younger EX valid it cancels. RV5Stage FP elaboration exercises
this dependency boundary in addition to the generic crossbar fixture.
`event-crossbar` checks direct/configured traversal through input queues,
simultaneous outputs, changing grants under stalls, and reset with pending work
against a public-transfer occurrence scoreboard.

Keep protocol declarations separate from components that implement them.
Ready-valid transforms must preserve or deliberately weaken the nominal
contract documented in the README. A transform that observes live ambient
hardware cannot claim `Irrevocable` stability unless the caller makes the
explicit stable-function promise already used by `map_flow` and
`demux_flow`.

Treat control-only interfaces as their own member shape. Do not manufacture a
dummy payload or infer that any interface with `valid` and `ready` is a
`DecoupledCtrl`. Keep credited transport's accounting at explicit adapter
boundaries; ready-valid components between those boundaries should not grow
credited variants.

For configured pipeline stages, preserve linear handle and sink behavior. Each
application of a reusable configured function must elaborate fresh wiring and
state. Cardinality-changing stages must describe their exact endpoint-array
result rather than falling back to an untyped host array.

## Static information and topology results

The public flow syntax relies on the frontend interface layer's
`InterfaceTransformResult(source, connected)` dependent result annotation.
Configured stage functions use it to preserve the result shape selected by the
source:

| Source known at expansion time | Result information |
|---|---|
| Concrete endpoint | The connected far-end endpoint surface |
| Concrete endpoint array | The transform's endpoint or endpoint-array surface |
| Payload or interface type seed | A complete disconnected handle |
| Existing handle | A handle extended by the new stage |
| Generic topology expression | A conservative endpoint, array, or handle surface |

Keep shared ready-valid classification in
[`ready-valid-support.rhdl`](ready-valid-support.rhdl). Its
`FlowSource` annotations and protocol-normalization helpers are the common
entry point for configured stages. Individual stage modules should specify
only their connected result shape with `InterfaceTransformResult`.

Use the `FlowSource.to_ready_valid_protocol`, `.to_valid_protocol`, and
`.to_control_protocol` converter annotations for local protocol bindings.
Converters must stay thin wrappers over the canonical helpers so diagnostics
and nominal protocol checks have one owner. Never convert the configured stage
parameter itself: retain the original endpoint, handle, or type seed for
`finish_interface_transform`. Heterogeneous endpoint arrays remain explicit
per-element normalization because their shape is contextual.

Single-source operators with inline payload binders use
`immediate_callee.macro` to receive the left operand's static information.
Resolve only the `bits` member through `flow_payload_static_infos`, then bind
the body through `flow_payload_body`. Missing source information must select
the ordinary binder path; runtime protocol normalization remains authoritative.
Do not expose or inspect interface-layer static-information keys from Flow.
Array-valued or heterogeneous sources need an explicit per-element contract
before they can use this pattern safely.

When adding or changing a configured stage, extend
[`std-flow-static.rhdl`](../flow/tests/std-flow-static.rhdl) and its
loader test so `use_static` covers direct endpoint fields, endpoint-array
indexing or destructuring, disconnected handle sides, and reuse where
applicable. A runtime elaboration test alone cannot catch lost expansion-time
field information.

## Validation and existing test locations

The extraction retains the current test and example locations and runner
names. Compiler-facing composition and static-information tests remain in
[`tests/`](tests/); executable flow examples remain in
[`examples/std`](../examples/std/). The `std` backend group and `examples-std`
target cover both foundational standard modules and flow.

Use the repository wrappers, which select the persistent worktree-specific
compiled root automatically:

```sh
tools/run-racket-tests.sh flow/tests/std-flow-test.rhm flow/tests/std-flow-chain-test.rhm flow/tests/std-flow-static-test.rhm
moon run rhodium:examples-std
moon run rhodium:check-boundaries
```

For cycle-visible behavior, select the relevant existing fixtures:

```sh
FIXTURES='queue-options shift-queue rr-arbiter packet-rr-arbiter selective-atomic-fork selective-join state-flow' python3 tools/testing/rsim/run.py
```

The [rsim test guide](../tools/testing/rsim/README.md) owns component fixture selection and
toolchain requirements. Credited, flit, control-only, valid-only, and event
fixtures provide additional coverage when those contracts change.
Use `moon run rhodium:check--rsim-std` for shared-library behavior and `moon run rhodium:check--circt-std` for CIRCT lowering.
Use `FIXTURE=event-offer bash tools/testing/circt/run.sh` for best-effort offer
conversion and observation-gated transfer/stall lineage; its scoreboard checks exact
current-attempt parents, rejected/replayed offers, reset, and unchanged wiring.

When adding or moving source, update the dependency inventory and ensure the
[moon catalog](../tools/ci/catalog.py) policy selects affected consumers.
Compilation discovers flow transitively through the existing test and example
entrypoints; source annotation hygiene covers the repository root. Do not add
a second source manifest or silently drop downstream coverage.
