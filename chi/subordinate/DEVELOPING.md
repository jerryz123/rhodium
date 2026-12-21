<!-- Guides changes to CHI subordinate engines and storage. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing CHI subordinate engines and storage

Read the [subordinate README](README.md) for the public contract and the
[parent guide](../DEVELOPING.md) for package-wide boundaries. This guide owns
engine, controller, and storage-backend maintenance.

## Architecture and ownership

Keep sequencing in shared engines and storage behavior in each backend. The
C++ DPI implementation lives in `dpi/`; platform register policy remains in
[`devices/`](../../devices/DEVELOPING.md). Directory boundaries add no RTL
hierarchy or per-directory facade.

## Implementation map

| File | Responsibility |
|---|---|
| [`subordinate-slots.rhdl`](subordinate-slots.rhdl) | Transaction occupancy, DBID association, and packet receipt |
| [`memory-controller.rhdl`](memory-controller.rhdl) | Shared configuration, native multibeat scheduling, and request checks |
| [`ram.rhdl`](ram.rhdl) | `SyncRam1RW` backend |
| [`ram.rspl`](ram.rspl), [`memory-controller.rspl`](memory-controller.rspl), [`subordinate-slots.rspl`](subordinate-slots.rspl) | Optional contracts for the same-named RTL files; the controller spec includes the scheduler, return path, scheduled backend, and response subsystem |
| [`ram-history.rspl`](ram-history.rspl) | Private slot-custody checks across the controller's queues and expander |
| [`trace.rhdl`](trace.rhdl) | Shared memory REQ, RSP, and DAT capture schemas |
| [`dpi-memory.rhdl`](dpi-memory.rhdl), [`dpi/chi_memory.cc`](dpi/chi_memory.cc) | DPI bridge and bounded sparse native byte store |
| [`single-beat-subordinate.rhdl`](single-beat-subordinate.rhdl) | Common one-outstanding MMIO phases and responses |

## Change workflow

### Memory transactions and backends

`CHISNTransactionSlots` updates receipt masks with independent indexed register
writes. Allocation selects a free slot in current occupancy; accepted DAT
selects an occupied slot, so the writes cannot collide. Do not introduce
same-cycle occupancy bypass without revisiting that invariant.
Packet matching and final-DAT detection use a `CHIDataReceipt` view over the
retained received mask and the request-derived expected set. The view owns no
registers and does not change the allocator's valid-versus-transfer checks.

`memory-controller.rhdl` owns the common `CHIRamConfig`, `CHIRamParams`,
`CHIRamIdentity`, operation/completion payloads, and `build_chi_ram_controller`.
`ram.rhdl` owns `CHIRam` and its `connect_packet_sram` adapter. The
[RAM proof](ram.rspl) cuts the storage and response occurrences on their actual
pins and checks the address and mask wiring in this adapter. Import common controller
bindings from `memory-controller.rhdl`. `dpi-memory.rhdl` imports the controller directly and
owns the DPI ABI, access enable/reset policy, and model-status assertion.
Both native backends select `~synchronous_read_data`: the binder consumes
the issued operation and return-valid status enable and supplies the raw data
word. Keep metadata retention and reset cancellation in `CHIRamReturnPath`,
inside the common `CHIRamScheduledBackend` instance. Custom backends that
own a Valid completion endpoint still use the original binder contract.
Keep the RSP arbiter downstream of the completion router in both paths.
`route_chi_ram_completions` owns this wiring: the synchronous subsystem
exposes the post-arbitration handshakes to its RSPECL observer. The observer's
only stateful cuts are the scheduled backend and the round-robin arbiter.
The [proof matrix](formal.json) selects production specializations through
[scalar factories](formal.rhm), never through test hardware. Discover the
(3,1) return path under DPI memory, (2,2) under SRAM and (1,3) directly.
The DPI host store is outside the controller proof.
`dpi/chi_memory.{h,cc}` owns the bounded sparse byte store shared by DPI and
native simulation adapters. Its process-local model ID is independent of the
hardware NodeID. The reset-only initialization DPI supplies physical base and
capacity and identifies the instance through its DPI scope. Repeated reset
registration must preserve identity, range, and bytes. Invalid registrations
poison the registry so a host consumer cannot silently fall back after a failure.
The native registry freezes before image loading; access requires successful
initialization. Reset suppresses transactions without erasing memory.
The store and registry have no FESVR dependency. Native 8-bit DPI arguments and
returns use `char`, matching simulator-generated `byte` declarations; the one-bit
write flag retains its unsigned `svBit` carrier.
The facade imports shared configuration from its owner, not through SRAM.

Keep the controller as an elaboration helper, not a wrapper circuit or a new
public memory protocol. Its backend factory runs once in the caller's module
and returns the binder for nonstallable issue/completion flows. Preserve the
operation metadata and ordering on every completion. Both current backends
complete one cycle after issue. Independent, non-pipelined read and write
`CompletionQueue` lanes own registered capacity reservations and isolate DAT
backpressure from RSP progress. DPI memory reserves at least three read beats
so issue can proceed while a beat completes and another retires. Write
reservations and CHI transaction slots still follow `max_outstanding`.
Non-pipelined operation and DBID queues prevent
response readiness from propagating into CHI request admission. The shared
scheduler fairly selects one backend issue per cycle. Transaction slots accept
simultaneous read and write retirements. Storage and DPI policy remain
backend-owned. The read expander captures lineage when it accepts an allocation
and releases it when the final DataID enters the operation queue. On that
same edge, a new allocation may take ownership: the enqueued beat still
belongs to the old request. A stalled final DataID does not release ownership.
Each queued beat carries its own copy through backend issue, completion, and DAT stalls.
For writes, sample the arbitrated RSP transfer to mark the DBID visible. The
slot's awaiting-DAT bit defines that grant's lifetime. Its receipt mask counts
earlier packets until acceptance of the last expected DataID. The operation
queue then owns the complete parent set through backend issue and RSP stalls.
Static configuration checks run in the shared constructors; request alignment,
range, mask, and poison assertions remain runtime controller checks. Do not
repeat constructor invariants in either concrete memory circuit.

RAM range checks use the protocol-neutral `transfer_in_range` helper from
`rhodium/std/interconnect.rhdl`. It widens exclusive ends, allowing a valid
window and transfer to end exactly at the address-space boundary. Keep size
and alignment policy in the controller.

### Single-beat devices and event ownership

`CHISingleBeatSubordinate` owns the shared five-phase MMIO transaction lifetime.
Its port remains `CHISNChannels`; devices forward their native port directly.
Device policy supplies request acceptance, the combinational read snapshot,
extra write legality, and write readiness. The engine's acceptance pulses are
edge events, not a second memory protocol. Do not feed acceptance back into its
own readiness predicate. Devices decode the incoming request for reads and the
retained request for writes. Read side effects occur on request acceptance;
write side effects occur on DAT acceptance, never on completion acceptance.
Snapshot storage and all responses are engine-owned. Keep register masks,
read-to-clear effects, interrupt state, and FIFO backpressure device-owned.

Boot-address, ACLINT, PLIC, and UART16550 all use this engine. Preserve their
existing gating versus assertion-only mask policies; sharing sequencing is
not permission to strengthen protocol checks. BootROM's multibeat read engine
and RAM's queued transactions are separate.

The engine's intrinsic `responses` tracing contract connects one input to both
outputs using the named `request` retained scope. Capture on `device.decode.accepted`, not ungated REQ
fire; release on final RSP or read DAT, never DBID or incoming write DAT. Keep
these metadata declarations beside the production phase controls.

## Focused validation

Keep host tests and authoring fixtures in [`../tests/`](../tests/), and
behavioral benches in [`../tests/circt/`](../tests/circt/).

- Slot/controller changes: RAM configuration and DPI ABI host tests,
  `chi-ram` including simultaneous allocation/DAT, incomplete reset, and the
  expected invalid-request assertion, native DPI memory, and Mini/Single SoC smoke.
  Run `chi-dpi-memory-read` for consecutive line throughput and `chi-ram-read-trace`
  for per-beat ancestry across stalled DAT and same-edge allocation handoff.
  Run `chi-ram-write-trace` for interleaved DAT, stalled
  DBID and Comp responses, and slot reuse.
  Run `moon run rhodium:check--formal-chi` for production contracts and
  public theorems. Across the slots and width cases, require `CHIRam` and
  `transaction_identity` at limits 1–3 on 128-, 256- and 512-bit links.
  The two-slot width cases also require `masked_readback`.
  Run `moon run rhodium:check--formal-mini-rv5stage-rva23` for the contract
  and both theorems on the 64 KiB instance discovered inside MiniSoC.
  Keep symbolic masks, adjacent-beat preservation and overlapping snapshots
  in [the theorem](ram.rspl). Run
  `python3 tools/testing/rsim/run.py --fixture chi-ram` for slot reuse timing
  and to check that a stalled DAT holds the old word across a masked write
  to the same beat, even after Comp.
  Test public behavior, not incidental hierarchy or instance counts.
- Range handling: RAM and BootROM top-of-address-space windows, plus the
  standard-library `transfer-range` arithmetic fixture.
- Single-beat sequencing: boot-address, ACLINT, PLIC, and UART simulations;
  boot-address negatives cover association and early DAT.
- Event ownership: `event-subordinate` compares the production engine's
  external occurrence graph across reused IDs, credit returns, write stalls,
  response stalls, and reset in all four non-idle phases. Run it with device
  simulations. Include SingleCoreRV5StageSoC instrumentation when changing
  composed network ownership.

For source moves, update direct consumers, docs, and build/CI paths together.
Run `moon run rhodium:check-boundaries` after module or dependency changes and use the
repository wrappers for affected host and behavioral checks.

The backend-owned [SV-hosted rsim memory qualification](../../rhodium/backend/DEVELOPING.md#validation)
reuses the production 512-bit controller and native store. Its launch-register
harness checks cycle timing against direct SV, stalls, masks, reset registration,
and retained bytes. Run it when changing the controller, DPI ABI, or registry.
