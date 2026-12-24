<!-- Describes the shared XLEN-wide vector execution engine and its caller-owned integration boundary. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Shared vector execution

This package supplies the reusable RVV execution machinery: decoded controls,
legality checks, one sequencer, a vector register file, packed SIMD execution,
shared arithmetic-service adapters, and persistent completion ownership.
It supports XLEN-wide rows for RV32 and RV64 with configurable VLEN. It does
not select a hart profile or implement scalar-pipeline retirement.
See [DEVELOPING.md](DEVELOPING.md) for maintenance and validation.

## Entry points

```rhdl
import:
  lib("cores/common/vector/pipeline.rhdl") open
  lib("cores/common/vector/bundles.rhdl") open

inst execution(VectorExecution(xlen, vlen, Context, ~vector_completion_slots: 8))
```

`Context` is caller-owned metadata carried with memory attempts. The caller
connects decoded descriptor admission, memory decisions and completions, shared
FP/multiply/divide services, scalar write reservations, and architectural update
outputs. [RV5Stage's adapter](../../rv5stage/vector.rhdl) and
[the superscalar adapter](../../superscalar/vector.rhdl) connect this service to their
respective scalar WB and LSU boundaries through `VectorBackend`.

`~instruction_owners` bounds the number of live vector instructions;
`~vector_completion_slots` bounds outstanding tagged beats. Both depths are
powers of two. The defaults are four instruction owners and eight completion
slots: one load can still use all eight tags. RV5Stage and superscalar profiles
expose the owner depth as `~vector_instruction_owners`.

[`backend.rhdl`](backend.rhdl) composes `VectorAdmission` with `VectorExecution`
for WB-admitted descriptors. It exposes memory issue, decision, completion,
store acknowledgement, and precise-outcome streams, with caller-typed fault
provenance. `~pipe` explicitly selects admission credit timing; `~dispatch_depth`
selects descriptor capacity independently of completion slots. The caller supplies
LSU `memory_start_ready` and memory-drained indications and selects arithmetic timing
and packed multiplication. The composition adds no queues beyond admission and
execution themselves; scalar retirement policy and LSU staging remain outside.

[`VectorExecutionService(xlen, slots)`](service.rhdl) groups the backend's
FP/multiply/divide requests and returns, scalar and floating results, GPR write
claims, architectural update pulses, and lifetime summaries. The backend and
both pipeline adapters expose it as `service`; connect it with one interface
connection. The service adds no state. Descriptor `request`, precise `outcome`,
`precheck`, and wrapper-wide `active` remain separate. FPR scheduling claims
also remain separate: the superscalar core reserves a calendar slot, while
RV5Stage uses its existing exclusive FPR owner and accepts the claim locally.

`decode.rhdl` provides `VectorControl`, authored decode relations, and
`VectorOperationLegality`. A named core composes those relations with its scalar
source, writeback, and system columns. `register-file.rhdl`, `packing.rhdl`, and
`execute.rhdl` can also be used independently.
Its result is `VectorResultBeat(xlen, vlen, VectorRegisterWrite(xlen.width, vlen))`.
`VectorResultBeat` parameterizes the write representation; `.with_write(Type, value)`
replaces that representation while preserving the other result metadata.
`instruction-metadata.rhm` provides the selected base vector instruction domain
and scalar source/configuration/destination roles without choosing core controls.

[`profile.rhm`](profile.rhm) provides `check_vector_profile` for ELEN and scalar
FP dependencies, and `vector_execution_half_precision` for the union of scalar
and vector half-precision execution needs. That execution capability does not
enable additional scalar ISA instructions. Named cores still choose VLEN,
queue capacities, scheduling, and their advertised ISA profile.

Captured [`VectorDescriptor(xlen)`](bundles.rhdl) values expose
`.zero_stride_load()`, `.slide_distance()`, `.scalar_index()`, and
`.beat_limit(vlen)`. These queries use the captured instruction and state;
VLEN remains explicit because it is not part of the descriptor's type.
A descriptor's `scalar` holds the integer operand or memory base. Its
`stride_or_fpr` holds the full XLEN byte stride for strided memory or the
unmodified FPR bits for a floating scalar operand, including NaN-boxing bits.
[`VectorPackedLayout(xlen, vlen)`](packed-bundles.rhdl) exposes `.direct_row(mask)`
to recognize complete lane-aligned rows. These are combinational queries and
do not grant admission or completion permission.

## Ownership and timing

The current implementation has the following structure:

```text
nonspeculative descriptor
  -> single sequencer -> synchronous operand fetch -> SIMD / shared services
        |                         |                         |
        +---- row dependencies ---+--- completion slots ---+-> VRF write
                                  |
                                  +-> caller's LSU -> decisions / tagged returns
```

Local ALU beats reserve their fixed write cycle without consuming a completion
slot. An independent add can therefore issue even when every slot holds an
outstanding load. Its destination remains protected until writeback. Memory
and arithmetic services (including fixed-latency SIMD multiply) still require
a slot. The sequencer releases an instruction
after its sequencing obligation ends; accepted results may remain outstanding.
Instruction owners and completion slots preserve identity across successor
admission. Source/destination row dependencies prevent RAW and WAW violations.
The VRF has three general read ports, one write port, and a dedicated `v0` mask
read port. All four reads use the same storage with one-cycle latency and
same-edge bit-masked write forwarding; mask reads never contend with general reads.

Compute and certified-memory beats may overlap older delayed results. Faultable
memory retains an ordered authorization checkpoint while aligned elements
pipeline within the completion-slot capacity: retry discards only its
unaccepted suffix. Misaligned elements hold younger sequencing until their
split-access decision; fault-only-first elements remain serialized. Accepted
requests and responses survive. A scalar redirect must not cancel a descriptor
that has already become nonspeculative.

`precheck.rhdl` computes conservative memory footprints; the reusable
[MMU contracts](../mmu/vector.rhdl) and [page window](../mmu/vector-window.rhdl)
support certification. The caller owns the DTLB/PTW arbitration and WB context
revalidation. A failed certificate selects precise execution, not an exception.
`vector_fast_start` prepares a pointer-normalized start and wrap proof from the
fast geometry. `vector_fast_range` checks alignment and rounds the range outward
to whole XLEN memory beats. The range is single-page unless the caller explicitly
enables a nonwrapping adjacent-page candidate using `vector_contiguous_crossing`.
All three vector cores use that predicate; it does not grant issue priority. Both helpers are
combinational, so callers can place a stage boundary between them. Empty ranges
are reported separately and must not issue a fast check.

[`VectorAdmission`](admission.rhdl) supplies a descriptor queue, head
certification, pinned-window release, and registered early/precise outcomes.
`~dispatch_depth` is a positive host integer, defaulting to two stored descriptors
in addition to the active sequencer. RV2Wide selects six; RV5Stage retains two.
Its explicit `~pipe` option selects whether admission credit can depend on
same-cycle dequeue. Fault provenance is an opaque caller-supplied type.
`VectorBackend` can install uncertified memory on an older instruction's final
sequencing edge. It holds the first faultable read until `memory_start_ready`
guarantees that the fixed-latency operand result can enter the LSU next cycle.
A successful final certified attempt supplies same-edge release credit; a retry,
split, blocked return, or new durable capture does not. Accepted slow responses
may remain outstanding. Per-row data, index, and mask hazards still apply;
arithmetic results need not drain first. The wait appears as a normal sequencing
stall, without an extra request or result queue.

[`VectorMemoryIssue`](memory-issue.rhdl) supplies the common LSU issue frontend.
Its Decoupled `issue` accepts vector memory tokens; Valid `lookup` presents
ordinary beats one cycle later and packed loads in the issue cycle when no
older registered beat owns lookup. Certified beats remain retained across
retries and report `durable` authorization one cycle after capture, even during
recovery. Faultable beats wait behind retained requests and the caller's
`blocked` condition. The caller supplies recovery, retry, split-skip, and ordered
release decisions and retains responsibility for suppressing younger effects.
`occupied` and `oldest_tag` describe only retained certified requests;
`empty_after_release` accounts for same-edge release and capture, not downstream
lookup stages or accepted responses.

[`VectorMemoryController`](memory-controller.rhdl) combines that credit with
the adapter's MEM/WB and split occupancy to produce `memory_start_ready`.
Adapters report a hit, retry, fault, accepted slow request, split start, or
split return. A split start defers feedback until the final reply. A faultable
hit returns data in precise feedback. A certified load hit competes with
delayed returns on the completion port, while a certified store hit acknowledges
its slot independently.

[`VectorReplay`](replay.rhdl) retains certified requests through local retries;
attempts may run ahead, but release remains ordered. A split takeover can move
the attempt cursor past the oldest retained request without releasing its owner.
Store hits report `store_completed` independently of the backpressurable data
completion port, so load returns cannot postpone store-hit bookkeeping. Accepted
slow stores still complete through the tagged memory-return port, but consume
no VRF write grant when their acknowledgement arrives.

Fixed shared services must honor their declared return latency and reserved
write cycle. Variable services retain tagged results until accepted. Scalar
GPR and FPR results similarly require the caller to honor `scalar_writeback`
and `floating_writeback` reservations respectively. Each claim supplies the
sequence-to-write delay and transfers atomically with the operand read. A caller
with an already exclusive destination port may accept its claims unconditionally;
otherwise it must arbitrate future cycles before granting them. These claims
add no completed-result storage.
Completion, sequencing release, and architectural retirement are separate events.
Packed completion slots are reclaimed in order. A completed store does not need
a VRF write-port grant to release its slot. Complete, lane-aligned packed load
rows reserve their hit write cycle at sequencing and write directly on return,
without waiting for the ordered head or shared byte aligner. Packed loads launch
their cache lookup at issue, without the ordinary LSU's extra EX register. An
uncontended full-row hit writes three cycles after sequencing and reclaims its
slot on that same edge when it is the ordered head and no carry barrier remains.
Writes ahead of the head retain their metadata until ordered reclamation. Delayed full-row
returns remain backpressurable until a write cycle is available. Partial,
rotated, and segmented rows retain ordered assembly and carry arbitration.
Tracing distinguishes `vector/complete` (execution results and actual packed-load
VRF writes) from `vector/slot.release` (ordered packed transport bookkeeping,
including stores). A slot release can coincide with an unrelated result completion.

### Distributed sequence tracing

RV3Wide selects the distributed backend, with independent execution and memory
sequencers. Traced builds expose `vector/execute.sequence` for accepted execute
operand reads (including reductions), `vector/load.sequence` for accepted
load writes to the VRF, and `vector/store.sequence` for captured or
skipped rows entering the store FIFO. On streaming scatter, the same track
records each VS3 row captured from the VRF. Special operand demand and
lookahead reads appear on `vector/special.sequence` and `vector/special.lookahead` respectively.
These are sequencing transfers, not instruction admission or completion.

`vector/load.agen` and `vector/store.agen` instead show physical request
fragments at the VLSU-to-L1D handshake. Each transfer reports the virtual cursor,
aligned fragment VA and PA, byte mask, and whether this is a split suffix.
A fully masked skip has no address event; an access split across two requests
has two. Each store request links to the sequence events that supplied its
enabled bytes. A displaced beat can have two row parents. Split element
requests and subsequent scatter elements can share one captured row. AGEN
stalls begin when the VLSU offers the selected request and L1D withholds ready.
If the other cursor wins arbitration before acceptance, the displaced request
remains pending. Count AGEN transfers, not stall spans, to count issued beats.

`vector/load.return` shows a physical response fragment accepted into the VLSU's
load-return queue, tagged with the original request owner and byte mask.
`load.sequence` reports the physical VRF destination row and bit write mask when
VLSeq takes a formatted result on its VRF grant. Returns can therefore run
ahead of a stalled write. An ordinary load or store cursor can hand off on its
last consumed fragment. With an eligible successor, operands, credits and a
port grant, its first request can transfer the very next cycle. Load VRF writes
remain in instruction order; a disjoint store need not wait for its predecessor's
ACK. The distributed row port accepts load data and store acknowledgements
independently, including on the same cycle. An overlapping load/store pair waits for the older
instruction's physical delivery, not an unrelated VRF write. Split or segmented
accesses need not have one return per write, and a fully masked row produces
no synthetic return or write.
Each load return links to its accepted AGEN fragment; read the virtual and physical
addresses on that AGEN event. Each VRF write links to
the returns that supplied its enabled bytes, including bytes retained across
beats, transposed groups of field rows, or repeated writes from a splat seed.

Each event is named by its disassembled instruction and captures its PC,
instruction-owner slot, and row information. The PC and instruction are
snapshotted at owner allocation, so overlapping sequencers retain the identity
of their own instruction even when a younger descriptor is dispatched. Owner
slots are reused; they are not global instruction IDs.
Stall spans show backpressure on an existing offer, not hazards that suppress
the offer altogether. Observation-only snapshots do not affect scheduling or
add pipeline stages. Partial tracing may mark ancestry unknown across unmodeled scheduler
boundaries; instruction labels do not invent causal edges across those gaps.

### Packed integer multiplication

`VectorExecution(..., ~packed_multiply: #true)` selects dedicated packed
subword multiplication. RV2Wide enables it; RV5Stage retains the default shared
scalar service. A 32-bit row uses `SimdMultiplyAccumulate(32, 16)` and a 64-bit
row uses `(64, 32)`. Full-row-width multiplication and all division still use
the caller's scalar services. These choices do not change the numeric component's
physical-width API or the architectural instruction profile.

Low/high products, MAC/subtract, widening multiply/MAC, and fractional multiply
issue one packed destination beat per cycle when row dependencies, completion
slots, and write reservations permit. Widening issues two half-source beats per
source row, each producing one destination row. Masking, partial VL, and vstart
qualify destination bytes and saturation; inactive bytes remain undisturbed.
The third VRF port supplies old vd for MACs, while the dedicated v0 read port
supplies predication. Full-width fallback and packed multiplication can overlap.

The read scheduler reserves the sole VRF port six cycles ahead: one operand-read
cycle, one execute stage, then the numeric pipeline's four cycles. Tags advance
with the feed-forward result; there is no multiplier backpressure or result
queue. All-masked beats use the same delayed completion path without writing
the VRF or changing saturation. Accepted owners survive successor admission
and memory replay. Variable memory/FP/divide returns wait for unreserved cycles.

## Integration boundaries

The scalar core owns profile selection, vector CSR state, scalar operand capture,
WB admission, memory ordering, precise trap retirement, and interrupt draining.
The LSU adapter owns cache lookup/commit timing, certified-request retention,
physical response routing, and fault provenance. None of these are inferred from
the execution engine's current descriptor.

See [RV5Stage's vector contract](../../rv5stage/vector/README.md) for its supported
instruction profiles and scalar overlap policy, and [shared SIMD](../README.md#packed-simd-integer-alu)
for the underlying integer datapath.
