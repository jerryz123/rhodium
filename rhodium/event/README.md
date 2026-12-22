<!-- Documents event annotations, dependency inference, and supported compiler instrumentation. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Event graphs

A microarchitectural event graph records **what happened and which
transfers contributed to it**. Each node is one occurrence at an annotated
checkpoint, identified by site and sequence within a reset epoch, with a cycle
and optional captured fields. Directed edges connect its nearest contributing
parent occurrences—not every earlier event or every electrically connected signal.

Authors select checkpoints; the compiler derives dependencies from the declared
semantics of [flow](../../flow/README.md). Queues preserve transaction order,
arbiters select a granted input, forks replicate lineage, and joins combine it.
Static analysis identifies possible parent sites. Compiler-inserted metadata
follows the actual transfers and emits DPI callbacks, letting
[RHEG](../../rheg/README.md) build the concrete occurrence graph for Perfetto.

```mermaid
flowchart TB
  subgraph Hardware["Annotated flow: functional hardware"]
    direction LR
    A["A: accepted"] --> Q["queue: FIFO order"]
    Q --> Arb["arbiter: actual grant"]
    B["B: accepted"] --> Arb
    Arb --> C["C: issued"]
  end
  subgraph Static["Static site graph: possible nearest parents"]
    direction LR
    SA["A"] --> SC["C"]
    SB["B"] --> SC
  end
  subgraph Dynamic["Runtime occurrence graph: actual parents"]
    direction LR
    A7["A #7, cycle 10"] --> C3["C #3, cycle 14"]
    B2["B #2, cycle 15"] --> C4["C #4, cycle 15"]
  end
  Hardware -->|"infer from typed flow contracts"| Static
  Hardware -->|"carry lineage with transfers; emit DPI"| Dynamic
  Static -.->|"constrain allowed site pairs"| Dynamic
```

Here, `C #3` inherits `A #7` through the queue; the later grant to B produces
`B #2 -> C #4` on the same cycle. The two possible static parents do not become
two actual parents of every C occurrence. Only annotations emit nodes: the queue
and arbiter carry lineage without creating synthetic events. Unsupported flow
semantics are rejected in strict mode or reported as gaps in partial mode, never guessed. Ordinary, uninstrumented elaboration
is unchanged; tracing builds a separate design.

## Annotate events

The [flow library](../../flow/README.md) exports transparent checkpoints:

```rhombus
import:
  lib("flow/main.rhdl") open

source
  |> trace_event("accepted")
  |> pipe(2)
  |> trace_event("issued")
  |> sink
```

`trace_event` accepts `Decoupled` and `Irrevocable` payload flows and fires on
`valid & ready`. `trace_valid_event` accepts `Valid` and fires on `valid`.
Both preserve protocol and payload; ordinary elaboration adds no trace state
or DPI calls. Bare checkpoints capture identity and timing, not payload fields.
Labels must be nonempty and unique within one module definition. Each concrete
instance of a reused definition has distinct event-site identities.

Both checkpoints accept `~when: predicate` to gate observation with a
hardware `Bool` (default true). Valid events fire on `valid & predicate`;
ready-valid transfers fire on `valid & ready & predicate`;
with `~stalls: #true`, stalls fire on `valid & !ready & predicate`. This does
not gate functional valid/ready, change payloads, buffer, or drop hardware
transactions. It is useful for observing nonfaulting admission after
[`offer_decoupled()`](../../flow/README.md#mapping-and-protocol-conversion).
An observation-gated checkpoint still creates an ancestry cut point: a suppressed event does not
forward its parent's identity. Any downstream traced transaction must have a
recorded parent, for example because faulting transactions never reach it or
because its observation is gated consistently, or because `~parents` selects
an earlier checkpoint across the suppressed one. Missing-parent assertions
remain enabled; observation gating is not a generic trace-sampling mechanism.

Every checkpoint infers available incoming ancestry. A wholly supported region
with no upstream checkpoint is naturally parentless; no source annotation is
needed. Opaque ancestry is rejected in strict mode or reported as unknown in
partial mode. Missing contracts never authorize silently discarding ancestry.
Uncertified structural relationships remain errors.
Every checkpoint can supply its occurrence identity to downstream checkpoints.
Leaves follow from the discovered graph; they need no special annotation.

`trace_event` and `trace_valid_event` optionally accept `~parents: [upstream, ...]`.
Each element is an earlier annotated output endpoint in the same module, not a
label or payload ID. Alternatively, call `trace_parents(child, [upstream, ...])`
after both checkpoints exist; their declaration order then does not matter.
This is the same parent selection as `~parents`, not a functional connection or
a retained-state contract. Bind a child's parents once, either inline or later,
within its declaring circuit and outside hardware control flow. Rebinding is rejected.
The nonempty list replaces ordinary nearest-parent selection.
The compiler searches backward along actual Flow connections, through intervening
checkpoints, and carries the requested occurrence references using existing storage
and routing contracts. Multiple entries request multiple contributing parents;
every requested contribution must be present when the consumer fires. Filters or
observation gating may exclude transactions lacking a parent. Duplicate, foreign, unannotated,
and non-upstream references are rejected. Ordinary topology validation still applies:
parent selection cannot certify missing flow contracts or fanout. Unmodeled branches
retain partial-mode diagnostics rather than acquiring invented parents.

For example, WB can select MEM while a later cache response selects S1, across
the intervening WB checkpoint on the same pipelined transaction. Gate S1/S2 observations
to observe only memory instructions without filtering the functional pipeline.
This changes only
the trace graph and instrumentation, never functional wiring or pipeline timing.
Retained-state `trace_edge` and selected parents cannot both own one child's ancestry.

### Instance context

Use one declaration to group all descendant checkpoints by a runtime identity:

```rhombus
input hart_id: Bits(64)
trace_instance("hart", hart_id)
```

Each module may declare one instance context. Labels are ASCII identifiers;
identities are local unsigned `Bits` of width 1–64. Scopes nest and are inherited
through unannotated descendants.
No metadata is emitted for a scope with no traced descendants.

The instrumented copy samples the identity on the first descendant event
(including a stall) and emits one registration per reset epoch. The identity
may change before that event, but must remain stable afterward until reset;
an RTL assertion enforces this even during idle cycles. It is not a selector
for per-transaction track routing.

Perfetto groups become, for example, `hart[2]/dcache/s1.access`, retaining
the existing event label hierarchy. Use `trace_instance("mshr", slot, ~under: "dcache")`
to place the numbered scope inside a shared display group. An event labeled
`dcache/refill` then appears at `hart[2]/dcache/mshr[0]/refill`; its query
label remains `dcache/refill`. Different hardware instances remain
different tracks even when their identity values match. Instance context does
not change event identity, add causal edges, or propagate along Flow edges:
a shared cache belongs to its own scope, not the requesting hart's scope.
IDs are stored once in the trace envelope, not repeated in event payloads.

### Retained-owner residency

`trace_event("vector/sequencer", ~residency: "macro", ...)` creates one
occurrence when the annotated flow transfers, then closes that same occurrence
when the local named retained-storage scope releases. Declare the scope using
`describe_interface_retained_storage(capture, release, active, ~name: "macro")`;
the declaration may follow the checkpoint. The checkpoint must fire exactly on
capture. Instrumentation checks active ownership, release, and replacement.
Residency does not alter functional wiring or replace the scope's Flow contract.
Descendants still inherit the checkpoint identity through ordinary Flow/storage.

The manifest kind is `residency`. Captures and incoming edges are sampled once
at admission; `rheg_end(site, sequence, cycle)` ends the existing occurrence,
not a second graph node. The graph records those admission and release cycles;
Perfetto displays registered occupancy over `[capture_cycle + 1, release_cycle + 1)`.
Same-edge release/replacement closes the old owner before opening the new one.
Retries keep the identity until the owner actually releases; cancellation belongs
in the scope's release predicate. Reset suppresses callbacks and clears the epoch,
as for other events; streaming reset retains the existing end-stream requirement.
An unfinished residency stays visibly open in Perfetto, rather than acquiring an
invented release at export finalization. Residency cannot use `~stalls`.

Pass `~phase: phase` to a scalar residency checkpoint to show the owner's
progress on its existing track. Supply a local hardware enum that gives the
first resident phase at admission and the current phase while occupied.
The phase is captured at admission as the labeled `phase` field. Afterward,
instrumentation records only changes, including a change on the release
cycle. Every displayed phase slice belongs to the original occurrence and
keeps its sequence and admission cycle. An open residency leaves its final
phase slice open.

For multiple independently allocated owners, use the same annotation with a
named `describe_interface_retained_bank` declaration. A bank expands one
checkpoint into `label[0]`, `label[1]`, etc., so concurrent owners have separate
Perfetto lanes. Only the allocated entry emits at admission; each entry closes
on its own release. `interface_trace_retained_bank` carries those identities to
outputs using the functional per-output selection grants. This is ownership
tracing, not host-side matching by payload or transaction ID. See the
[bank contract](../frontend/layers/README.md#interfaces-and-topology) for the declaration API.

### Stall observations

Enable per-cycle backpressure observations on a ready-valid checkpoint:

```rhombus
def observed = stage |> trace_event("s3.execute", ~stalls: #true, ~fields: payload):
  pc: payload.pc
  instruction(~format: "riscv", ~isa: "rv64imafdc_zicsr", ~pc: "pc"): payload.instruction
```

The original site still fires only on `valid & ready`. Its companion
`s3.execute.stall` fires on `valid & !ready`, with the same selected captures
sampled from that cycle's offer. Neither fires during reset or when invalid.
The graph retains one observation per blocked cycle. Perfetto coalesces consecutive
stalls with unchanged captures and parent identities into a continuous slice;
see the [display contract](../../rheg/README.md#perfetto-display-and-queries).
Stalls share the original event's track and are always named
`stall`; instruction/enum captures remain available as arguments. This traces
local backpressure, not an inferred stall reason or proof that the instruction
will eventually commit.

Stalls are leaf observations: they never advance token metadata, cut ancestry,
or become parents of a later transfer. The compiler reuses the observed
checkpoint's incoming references along certified linear paths, including pipes,
queues, retained windows, and transparent forks, and emits edges only for references actually present. A blocked
offer at an input may have no accepted ancestor. Selection, routing, buffered broadcast,
and join paths currently produce unlinked stall observations; their transfer
events retain their normal inferred dependencies.

`Decoupled` may change or withdraw an unaccepted offer. No identity is inferred
from repeated PC or payload values, and a stall is not a promise of a future
transfer. `Irrevocable` retains its existing stability contract. The option is
false by default and unavailable on `trace_valid_event`, which has no ready
signal. Enabling it reserves both the label and `<label>.stall` locally.

The manifest marks normal sites with `kind: "transfer"` and companions with
`kind: "stall"` plus `observation_of` naming the normal site's string ID.
Companions have independent site/sequence identities and are appended after
normal sites, preserving normal numeric site IDs. Observation dependencies have
no fixed latency. Runtime nodes and DPI packing are unchanged.

### Capture fields

Select observations independently at each checkpoint with a typed binder:

```rhombus
def observed = source |> trace_event("fetch", ~fields: payload):
  pc: payload.pc
  instruction: payload.instruction
  low_pc(~format: "unsigned"): payload.pc[0..5]
```

The `~fields` binder is last in the argument list. Names are unique ASCII
identifiers; `cycle`, `sequence`, `ancestry_unknown`, and `duration_cycles` are
reserved. Values must be local scalar
hardware expressions. Nested selections, aliases, slices, and combinational
expressions are allowed; select aggregate leaves or explicitly cast an aggregate
to Bits for a packed capture. Missing members, duplicate names, foreign-module
values, and incompatible formats fail during elaboration.

| Format | Meaning |
|---|---|
| `hex` | Fixed-width hexadecimal; default for scalar types other than Bool/SInt |
| `unsigned` | Unsigned integer |
| `signed` | Two's-complement integer; default for SInt |
| `bool` | One-bit Boolean; default for Bool |
| `riscv` | Host-disassembled instruction, with explicit ISA and PC reference |
| `enum` | Numeric capture with a compiler-derived hardware enum symbol table (up to 64 bits) |

For disassembly, replace the instruction entry with:

```rhombus
instruction(~format: "riscv", ~isa: "rv64imafdc_zicsr", ~pc: "pc"): payload.instruction
```

The instruction must be 16 or 32 bits. `~pc` names another capture at the same
site with hex/unsigned format and the ISA's XLEN width; it does not capture PC
again. ISA and PC options are invalid for other formats. The compiler validates
shape and references; the exporter validates ISA extensions. Capture names do
not imply formatting. See
[RHEG instruction formatting](../../rheg/README.md#instruction-disassembly) for
mnemonic slice names, full assembly arguments, and fallback behavior.

To name events with a hardware enum member, explicitly select that capture:

```rhombus
opcode(~format: "enum", ~label: #true): flit.opcode
```

The compiler derives `symbols` from the enum declaration; no handwritten decoder
table is needed. At most one field per site may have `~label: #true`, currently
only with `enum` format. Its decoded member name overrides instruction-based
slice naming, while the track keeps its site label. Unknown values use
fixed-width hex labels. Perfetto arguments also display member names or unknown
hex values; graph captures remain numeric. Enum captures without label selection
do not rename events. Ordinary
Bits values cannot request enum format. These options do not infer transaction
relationships or change the captured bit layout.

For an intentional whole-payload dump, use `~payload: #true` to create a single
`raw` capture; do not combine it with named fields. Low-level adapters can pass
`~fields: [event_field("pc", pc), ...]` to `describe_interface_event`, whose
`~payload: value` option is an explicit raw capture. It uses the same incoming
dependency inference as the Flow convenience adapters.

All captures sample with their occurrence's transfer or stall predicate. They are local
observations, not extra values propagated along dependency edges. The manifest's
ordered `sites[].fields` records names, source types, widths, LSB offsets, and
encodings, plus ISA/PC or enum symbols/label metadata when requested. Packing is
most-significant-field first; `payload_width` sums selected widths, not the functional payload width.
No selection means no payload DPI calls. See [named graph access](../../rheg/README.md#named-captures).

## Infer a manifest

```rhombus
import:
  lib("rhodium/event/main.rhm") open

def manifest = infer_event_manifest(logical_design)
def json = event_manifest_to_json(manifest)
```

`infer_event_manifest` verifies the supplied `DesignElaboration`, expands its
reachable hierarchy by instance occurrence, and walks backward from each site.
It stops at the first annotation on each path: `A -> B -> C` yields possible
direct dependencies `A -> B` and `B -> C`, not `A -> C`. Inference is read-only.

The structured result includes:

- `EventSite`: occurrence ID, label, defining module, instance path, local site
  ordinal, protocol, capture schema, and source location.
- `EventDependency`: parent/child IDs, intervening transforms, and
  `latency_cycles` (fixed nonnegative delay, or `false` for variable/unknown
  latency). `trace_stages` describes certified linear paths and is `false`
  across selection, routing, replication, or uncertified paths.
- `EventManifest`: original elaboration, sites, dependencies, and IR-backed
  `trace_plans` keyed by child ID when inferred with `~dynamic: #true`.

`event_manifest_to_json` emits deterministic `rhodium-event-graph`
JSON with the selected top, sites, and dependencies. Dynamic plans stay in the
structured manifest, not JSON; see the [plan representation](DEVELOPING.md#dynamic-lineage-plans).

## Traceable transforms

Static traversal requires explicit `InterfaceTraceModel` routes. Dynamic
instrumentation additionally requires a typed behavioral contract; neither
transform labels nor apparent signal connectivity establish causality.
Contracts may describe a module-local endpoint relation or an inline adapter. A configured
adapter that wraps a self-described module delegates through that module,
including internal checkpoints; direct instances need no extra annotations.
Both forms resolve to the same occurrence-scoped lineage plans. A local
relation can fill an opaque stateful gap while surrounding Flow and checkpoints
remain visible; it does not summarize the whole containing module. See the
[interface API](../frontend/layers/README.md) for declaration and conflict rules.

| Supported path | Runtime lineage behavior |
|---|---|
| Connections, hierarchy, `map_flow`, `map_valid`, `to_valid`, checked `to_decoupled` | Preserve the transferred lineage |
| `offer_decoupled` | Use the same-cycle Valid occurrence for accepted offers; no retained parent for rejected offers |
| `OfferRegister` | Retain the latest update's lineage, replace it even while stalled, and deliver the old owner on simultaneous output/update |
| `filter_flow`, `filter_valid`, `gate_flow` | Preserve surviving transfers only |
| `valid_pipe` | Delay lineage by the certified fixed cycle count regardless of `~hold_invalid`; explicit flush clears pending lineage at the edge |
| Windowed storage | Select retained references and optionally the live input, including simultaneous contributions; release a prefix, append, and flush without resetting history |
| `ShiftQueue`, `shift_queue` | Follow shifting head storage, optional empty bypass, and explicit flush through the intrinsic window contract |
| Ready-valid `pipe` | Advance, bubble, and stall with the functional stages |
| Retained-owner contract | Capture one lineage, reuse it across declared outputs and repeated attempts, and release it on the declared control; replacement exposes the old owner until the edge |
| `queue` | Preserve FIFO order for all `~pipe`/`~flow` combinations, including bypass and simultaneous replacement |
| `arbiter`, `rr_arbiter`, `valid_arbiter` | Select the actual granted input's lineage, including any multiple-parent lineage; Valid arbitration drops unselected occurrences |
| `GrantDemux`, `GrantMerge`, `GrantCrossbar`, `grant_crossbar` | Live grant-selected lineage through composed routing/selection; zero grants block transfer |
| `demux_flow` | Route to the selected output; no selection blocks transfer |
| `atomic_fork`, `fork_valid` | Replicate lineage on synchronous acceptance; downstream buffers may complete independently |
| `broadcast` | Preserve one accepted lineage until each recipient consumes its copy; replacement cannot change old deliveries |
| Atomic `zip_flow` | Combine all contributing input lineages |
| Registered feedback | Carry a bounded parent set through repeated queue/stage and grant-selected traversals to multiple exits without an internal checkpoint |

An annotation emits one node and edges for its incoming parents, then replaces
that lineage with its own identity. Reconvergence may repeat a parent reference;
the collector deduplicates exact occurrence pairs, not site IDs. Distinct
sequences at one site remain distinct parents.

### Explicit edges across retained state

Use `trace_edge(parent, child, ~scope: "request")` when a module retains a
transaction in registers or an FSM and later emits a related Flow event that
static topology cannot connect. Both endpoints must be annotated event outputs
in the same module, and the scope must name that module's
`describe_interface_retained_storage(capture, release, active, ~name: ...)`
declaration. The declaration is the lifetime contract; the edge is only the
causal relation. Instrumentation allocates one retained lineage value per scope,
reuses it for every named child route, and emits the edge only when the child
event fires. Multiple children may share one parent scope, but a child cannot
have two explicit parents. No ready, valid, payload, or state signal is wired by
this API. Keep using ordinary Flow contracts wherever the relationship is
visible in the datapath; reserve explicit edges for opaque FSM/register gaps.

## Instrument storage and selection paths

```rhombus
import lib("rhodium/event/trace-pass.rhm").event_trace_pass
import lib("rhodium/event/instrument.rhm").EventInstrumentationConfig
import lib("rhodium/compile/pipeline.rhm").rtl_pipeline_target
import lib("rhodium/compile/program.rhm").compile_program
import lib("rhodium/backend/verilog-target.rhm").verilog_target

def target = rtl_pipeline_target(verilog_target, [
  event_trace_pass(EventInstrumentationConfig(~partial: #true))
])
def compiled = compile_program(program, target)
```

`program` is the same `DesignElaboration` used for ordinary compilation. Use
`circt_target` in place of `verilog_target` for CIRCT, or `rsim_target` for
standalone C++ simulation. With rsim, link the RHEG runtime directly, bind the
generated descriptor, and query the collector after `tick()` completes; `eval()`
does not emit events. The collector owns one instrumented top per process.
Compilation returns the backend artifacts plus `events.json` (`application/json`) and `events.h`
(`text/x-c++hdr`), generated from one instrumentation result. Compilation does
not write files. Settings belong to the configured pass; omitting it adds no
trace state or descriptors. Repeated compilation leaves the source unchanged.

The `event-trace` stage's `EventTraceReport.manifest` retains inference findings,
including partial-coverage gaps, against that stage's input graph. Other passes
can precede or follow tracing in the explicit list; they must preserve earlier
observers and the identities recorded in their descriptors. The pipeline rejects
duplicate pass names and duplicate artifact names.

For tools that need the transformation itself, `instrument_events(logical_design)`
returns `EventInstrumentedElaboration`, which retains `original`, `instrumented`, and `manifest`.
The original IR and metadata are unchanged. The instrumented graph preserves
extension metadata through the existing `remap_ir` protocol, with live references
rebound to their copied owners. Mutable payloads are independent between
specialized occurrences and instrumentation runs; unchanged shared definitions
remain shared. Instance views retain the selected child occurrence. A bare
reference into a multiply specialized child, a reference outside the copied
subtree, an opaque payload, or a metadata cycle is rejected rather than dropped.

The derived top keeps its functional ports; hidden reference state and passive observation ports track lineage without
driving functional ready, valid, or payload signals. Only affected occurrences
and their ancestors are specialized. Unchanged definitions remain shared within
the derived design, not by object identity with the original. See
[selective rebuilding](DEVELOPING.md#selective-hierarchy-rebuilding).

`EventInstrumentationConfig(clock_port, reset_port, ~partial: #false)` selects top-level `Clock`
and synchronous `Reset` inputs, defaulting to `"clock"` and `"reset"`. Clock/reset
signals for event sites and observed trace controls must resolve to those inputs
through direct wiring or casts. Instrumentation reuses a unique matching control
input when available and adds hidden forwarding inputs otherwise. Preserved
extension certifications are checked again on the instrumented graph. Untouched opaque subtrees may keep private domains.
Assert reset for at least one sampled rising edge before tracing. Reset clears
trace state and the live graph; site/sequence identities are epoch-local.

Each site uses a 64-bit sequence counter. Its current reference is available
to same-cycle consumers; buffered consumers use the corresponding stored
reference. Cycle counts start at zero after reset. Parent-presence,
transaction-completeness, selector-exclusion, and sequence-exhaustion assertions
fail rather than inventing lineage or silently wrapping identities.

## Deliberate limits

### Partial tracing

Pass `EventInstrumentationConfig(~partial: #true)` to `instrument_events` to
observe a partially modeled design. Strict mode remains the API default;
the SingleCoreRV5StageSoC trace harness opts into partial mode. `infer_event_manifest`
also accepts `~partial: #true`.

Partial inference stops at missing, opaque, or unmodeled contracts but retains
every annotated event and all certified nearest-parent dependencies. The
manifest's optional `gaps` array identifies each affected site, boundary, and
reason. It does not relabel gaps as known-parentless traffic.
Supported wholly unannotated input regions retain ordinary inferred-root behavior.

The compiler carries an unknown-ancestry bit through modeled storage and
selection. A join retains known parents even when another contributor is
unknown. Affected occurrences carry `ancestry_unknown: true` in RHEG and Perfetto;
fully known selections do not. This describes immediate
nearest-parent completeness, not transitive graph completeness: the next
checkpoint supplies its own definite occurrence identity to downstream events.
Linear stall observations share their transfer's carried status. Selections
explicitly certified for pending offers also preserve their selected ancestry
through stalls and downstream buffering; uncertified nonlinear ancestry remains
outside the offer-tracing contract.

Partial mode does not relax malformed-contract, clock/reset, unsafe fanout,
same-cycle-cycle, or unbounded-capacity checks. It does not
disable runtime assertions for certified storage and selection.

### Remaining restrictions

- Only flat top-level flow endpoints are traceable, not nested interface members.
- In strict mode, unmodeled, disconnected, opaque, and route-only boundaries are rejected during
  required traversal. Partial mode can observe beyond a boundary while marking
  the missing ancestry, without suppressing available parents.
- In strict mode, if any selectable or joined input has annotated ancestry, all such inputs must
  have it. Missing or unsupported branches still fail.
  Fully unannotated, otherwise supported ancestry establishes a root.
- Multiple child sites require certified routing or replication at divergence.
  For feedback, the compiler checks branches in the finite graph, not decisions
  on different laps. Unexplained fanout remains an error; buffered branches may
  complete concurrently.
- Feedback supports bounded parent sets with multiple downstream
  transfer checkpoints. Every lineage cycle must cross registered storage; a live queue
  bypass does not break a cycle. Joins/windows that grow ancestry on each lap
  are rejected instead of truncating parents. Cyclic static dependencies retain
  one witness path per parent and report unknown latency, not an enumeration of laps.
- Control-only queues/broadcasts, selective/control-only forks and
  joins, and valid-only/control-only/packet arbitration need dedicated adapters.
  Direct `Join` instances are not certified by name. Reordering, arbitrary
  memory traversal, and CDC are not inferred from topology.
- Generated clocks and independent reset domains in traced occurrences are
  rejected. Terminal ancestors are rejected during instrumentation.
- Source locations are retained when supplied through the low-level API; flow
  helpers currently report `<unknown>` pending call-site location capture.

## Runtime handoff

Generate `event_manifest_to_cpp(traced.manifest)` from the **same** instrumented
result used for RTL. Its descriptor and fixed `rheg_*` DPI calls connect to
[RHEG](../../rheg/README.md), which owns binding, timing, reset epochs, graph
access, snapshots, and Perfetto export. Instrumented designs contain DPI calls
and are simulation artifacts; use the original elaboration for synthesis.

Contributors should read [DEVELOPING.md](DEVELOPING.md) for source ownership,
lowering invariants, adapter extension, and focused validation.
