<!-- Defines shared vector ownership, extraction boundaries, and focused behavioral validation. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing shared vector execution

Read [README.md](README.md) for the public service contract and
[core ownership rules](../DEVELOPING.md) before changing this family.

## Architecture and ownership

This package may consume architectural `riscv/` types, shared processor
components, HardFloat contracts, and Rhodium/Flow. It must not import a named
core, its configuration, pipeline payload, or retirement policy. The
[package graph](../../../rhodium/DEVELOPING.md) is authoritative.

`VectorExecution` accepts already nonspeculative descriptors. Its opaque
`Context` travels with memory tokens; scalar retirement records do not belong
in shared bundles. Integer service tags use `../integer-execution.rhdl`, and
GPR writes use `../register-write.rhdl`. They are independent of register-file
port counts and scalar scheduling.

Keep instruction IDs, completion slots, and the sequencer cursor distinct.
Size macro state and owner-age comparisons by instruction-owner depth, but
size response tags, service queues, and slot reclamation by completion depth.
The `vector-four-owners-eight-tags` fixture fills both rings independently and
returns load tags in reverse order across owner wraparound.
Return routing uses retained slot ownership, never the live descriptor. A retry
restores the unauthorized checkpoint without deleting accepted memory ownership.
Both modes restart numbering from the rejected beat's feedback. The sequencer
independently counts authorizations to assert that feedback names the oldest
unauthorized beat.

Local ALU beats bypass the slot ring at read scheduling, issue, EX resolution,
and completion. Their tag field is unused. The registered EX owner covers the
last issue-to-maturity cycle for retirement and cancellation; destination
claims advance at maturity, never at issue. Keep masked or empty service beats
in their original route, including SIMD multiply. The `vector-local-alu-rv32`
and `vector-local-alu-rv64` fixtures exercise independent and dependent compute
while all eight accepted memory tags are live.

Each physical completion slot owns one XLEN word. Tagged results use it for
retained write data (notably a multiply-accumulate addend); non-direct packed
loads use it until byte assembly drains. An ordinary resolution and an immediate
packed hit are mutually exclusive, but a delayed packed return may write a
different slot on that same edge. Keep both write paths, the direct-row bypass,
and the separate per-slot completion and ownership state.

Each ordinary tagged beat records its destination row at resolution. Row-hazard queries
use it while a write is outstanding; delayed writeback reads the same row by
return tag. Keep immediate writes on the live result and release the row hazard
at writeback, even when an older slot delays metadata reclamation.

The sequencer uses a combinational 32-register destination mask. From the same
bounds, the owner table captures a 16-bit mask of register pairs and two flags:
omit the first pair's even register or the last pair's odd register. Interior
pairs always claim both. Owner age, progressive row release, and exact
outstanding writes still decide whether a particular read must wait.

`VectorInstructions` owns the lifetimes and qualifies pending claims and
slot writes. [VectorRowHazards](row-hazards.rhdl) compares those claims
against every row, sharing matches across two queries. The sequencer
excludes its own writes. Splat only waits for older owners, with ages
measured from the drain cursor. Keep the separate packed and splat row
inputs at the caller. The [cycle spec](row-hazards.rspl) accumulates both
masks by visiting active owners and slots.

The issue descriptor keeps the integer base or scalar separate from a single
`stride_or_fpr` word. Memory takes the stride, including its sign; FP scalar
instructions take raw FPR bits without unboxing. Superscalar selects at EX
before the group MEM register; RV5Stage selects at WB when its FPR read arrives.
At admission the sequencer consumes the original memory base and captures one
`operand_word`: the stride for memory, raw FPR bits for FP scalar operands,
otherwise the GPR operand. The scheduled VRF read carries one word in the same
field: a final compression suffix takes precedence over prepared packed data,
and ordinary reads carry the resident word. Only the offer changes, never the
resident descriptor. A returning read uses its captured word even if the next
descriptor has already arrived. Direct packed stores still use aligned VRF data.
SIMD FP moves check NaN boxing after the read; the FP arithmetic service
performs its own checks.

The sequenced descriptor and scheduled reads retain the low byte of `vtype`
and one flag for any set upper bit. Use the flag for geometry legality, alongside
the low SEW/LMUL checks. Architectural CSR reads, configuration forwarding, and
the admission trace use the original XLEN state, not this execution encoding.

Element moves capture the full unsigned XLEN comparison `vstart >= vl` on
that same admission edge. A move to a vector element uses the bit to suppress
its write; a move from element zero to a GPR or FPR still runs. Keep the
comparison ahead of any narrowing to the sequencer's cursor width.

The sequencer keeps two independent XLEN addresses: the speculative issue
address and the retry address. Contiguous packed mode initializes both to
the aligned word containing `vstart` and advances one word per transfer.
For a certified strided segment each address instead holds a segment base.
Align the current field address for transport, stop at the segment boundary,
and add the signed stride only when that frontier crosses the boundary.
Recompute the leading lane from the next base, including for negative strides.
For ordinary non-indexed transfers these are element bases: both step from the
scalar base to `vstart`, then advance by the element step after the last segment
field at their respective frontiers.

Packed preparation derives the byte-to-row layout from the sequencer's held
descriptor and cursor, including while mask reads, alignment, or issue stall.
Keep the expanded layout on the read offer only. Before the VRF read,
encode the enabled row claims and compute direct-load eligibility once for
both the write calendar and the returning beat. Direct stores capture a
rotation and a source-row selector per byte. On return, combine the saved
field, byte, and leading count with the beat's own element bounds to form
its checkpoint. Allocate the completion slot at issue, never at read launch.

On retry, the rejected slot supplies its element, field, byte, and leading-byte
position. The sequencer restores the issue address from its authorization
frontier, not the slot or a younger offer. A new descriptor admitted on tail
authorization initializes both addresses for the new mode.

The sequencer selects the address owner of each general VRF read port before
launch. Packed store preparation owns port 0 in its registered `Read` phase;
a vector-index gather owns port 1 for its VS1 index. For strided segment
stores, ports 0 and 2 fill one row per field in pairs. A beat may issue as
soon as its own fields are present. Retain the rows across word and segment
boundaries until the element advances to a new VRF row; discard them on
retry, cancellation or tail transfer. All other reads, including both
direct packed-store reads, belong to operand fetch.
Keep hazards, cancellation, and issue readiness on read validity. Route the
one-cycle result by the client that launched it, not by the current owner.

Packed preparation keeps one byte mask per offered beat. The low v0 read
supplies the low row's live lanes; the high read fills only lanes outside that
row. When both reads name the same row, the second contributes nothing.
An unmasked unit-stride segment store captures live lanes at Map; a strided
one uses the held layout directly.
Keep the completed mask stable through store gathering and issue stalls.

Ordinary mask operations keep only the beat's bounds across the VRF read.
On return, operand fetch enables bit `i` when the beat is nonempty and
`minimum <= first + i < end`, using the captured bounds rather than the live
cursor. Integer scans and mask logic carry their element enables in the same
EX word that integer MACs and fused FP use for old `vd`. For a masked scan the
word already includes the v0 predicate. Packed transport byte enables remain
separate.

For a vector gather, extract the selected VS1 element on the VRF return and
compare the full index with VLMAX before narrowing it. Bypass that result to
the dependent VS2 read; only a stalled beat needs the saved index and range flag.

For `vcompress`, the sequencer keeps the descriptor until the last write is
authorized. Operand fetch returns only the sequence number, source end, and
partial destination word (data, count, and destination); the sequencer issues
it under the resident descriptor without another VRF read. At EX, compression
selects the left operand for the destination write, leaving the right operand
for the remainder; non-compressing beats must not authorize their right operand
as suffix data. The speculative remainder and the authorized retry checkpoint
each retain only the low `XLEN - 8` data bits: once a full word is emitted,
at most one word minus one byte remains. Their counts and destinations stay
independent. Cancellation discards the pending write before a new descriptor
can be admitted.

Aligned faultable memory beats may sequence on consecutive cycles.
`VectorMemoryReturns` shares one metadata bank between packed reservations
and checked arrivals from the two-cycle memory pipe. Each completion tag
indexes a common retry checkpoint and a tagged union of packed layout or
checked write placement. Keep the checkpoint outside the union so its
assertion-only sequence number never shares bits with functional payload.
Both paths can write different slots on the same edge. An in-order LSU decision consumes
the arriving element if its tag matches, otherwise the waiting element at
the decision tag. The trace follows the same bypass or tagged slot back to
the original arrival, with waiting bits masking references discarded by replay.
The completion slot supplies the owner and the decision
supplies the PC. Retry, fault, truncation, or cancellation clears waiting
elements, including a simultaneous younger arrival, without disturbing
accepted packed entries or delayed result ownership.

At checked-memory ingress, assert that the compression suffix is empty and
its destination is the beat's first element. Reconstruct that checkpoint
at decision; only compute beats need independent compression state.
The checked beat retains the VRF row and one enable per destination byte,
not result data: hits use decision
data, delayed loads use tagged response data, and store data travels on the
issue token. All vector memory decode rows explicitly disable FP service.
At checked-memory ingress, assert that the VRF write shift is byte-aligned and
the byte enables expand to the original write mask. Retain the byte offset;
arithmetic-service controls are fixed on this route. Compute writes can still
select individual bits. Detect a misaligned element
when its registered index/operands return, suppress that cycle's younger read,
and retain a split barrier until that element's tagged decision. An older
authorization must not release the barrier. Fault-only-first slot exclusivity
and the splat engine's single probe remain unchanged. Both named LSU adapters
must suppress younger attempts on recovery and commit stores only at resolution.

Keep simultaneous fixed result lanes independent; Flow composition must not
introduce buffering or lossy arbitration on a nonstallable return.
Packed store release preserves the ordered completion head and pending-carry
barrier but bypasses VRF write availability: acknowledging a store writes no
register data. Store-hit bookkeeping arrives on a separate Valid tag lane and
never arbitrates against load data. Route it by retained slot metadata, not the
live descriptor. Nonwriting slow returns bypass VRF arbitration as well; they
complete only slot metadata, independently of a simultaneous compute result.
Complete identity-mapped packed rows book the sequence-to-hit
write edge three cycles ahead in the existing calendar, rather than the ordinary
memory path's four. `VectorToken.packed` preserves this timing selection through
LSU retries. Packed loads bypass the LSU's ordinary EX register; sequencing
defers a packed load if an ordinary beat issuing now will occupy its lookup
cycle. Their payload goes directly from the LSU
return to the VRF. A direct write at the ordered head releases its slot on that
same edge, including simultaneous acceptance, when no carry barrier remains.
Other writes retain a written bit until ordered metadata reclamation. Release
and reservation clear completion/written bits ahead of same-edge arrival updates,
so a reclaimed physical slot cannot leak stale state into its next owner. The
accepted-beat trace storage describes same-edge acceptance/release as a bypass,
not as a stored enqueue/dequeue.

Keep the byte layout in request preparation. At reservation, retain the replay
cursor and end element, field-zero base row, EEW, field count, register spacing,
byte enables, and direct-write decision. Encode pending rows relative to the
base: a word can touch two consecutive rows per field across at most eight
registers. Derive claims from enabled bytes, not the whole segment footprint.
Only the ordered assembly head reconstructs byte placement; neither issue
hazards nor direct returns should wait for that reconstruction.

Clear the exact row claim at that write, not at slot release. Partial, rotated,
and segmented words and carry flushing retain their assembly grants. Neither
assembly, splat writes, nor variable element returns may consume another
operation's reserved cycle.
Trace packed VRF writes on `vector/complete` and packed metadata reclamation on
`vector/slot.release`. Never use slot release as a result-completion proxy: it
may follow assembly, include a store, or coincide with another VRF result.

Immediate packed writes follow the live accepted-hit Flow. Delayed direct writes
and assembly pieces select the accepted slot's retained owner. The row-carry
window follows actual byte occupancy, retaining a reference per byte and joining
resident contributors with the current piece only when both supply the write.
Split writes replace the old carry with the current beat's suffix on the same
edge; flushing or writing an older row must not attribute its data to the live
piece. Keep these intrinsic contracts beside the functional controls, without
new payload buffers or instruction-ID reconstruction.

The completion unit records the instruction owner at slot allocation. Packed
loads read that table by tag for live slots. Capture the head slot's owner
alongside any partial row: the slot may be reassigned before the carry flushes.
Packed-load carry retains one mask bit per byte alongside its row and word.
Reconstruct the existing bit-mask view for row assembly and VRF writes, and
assert that both merged and split-suffix masks are byte-granular before capture.
The general VRF write contract still supports individual mask bits. Owner closure
flushes an accepted partial row even after its last slot drains; write backpressure
must retain its mask, data, row claim, and owner until that write occurs.

### Distributed backend

RV3Wide selects [distributed/backend.rhdl](distributed/backend.rhdl) at elaboration.
It owns the row register file and the instruction tracker. Admission allocates
owners in order; load, store, execute and special sequencers issue independently
subject to older claims. A VRF read releases a source at last use, while a
destination stays claimed through its accepted write. A checker-owned memory
operation retains fault and translation-window ownership until its issue or
drain event. Scalar service results carry their original tags back to the VXU.

Scalar store ordering sees queued stores plus the instruction tracker's registered
store barrier. Every nonempty store sets the barrier when its owner is allocated.
Use the live-owner scan to clear the barrier after memory drains, not to drive
the scalar ordering signal: reclamation and physical drain can occur separately.

Both admission paths use [outcome.rhdl](outcome.rhdl) to select and register
early and precise retirement events with their fault payload. Each admission
path owns its own certification state.

Inside `distributed/`, `frontend/` owns precise checks and admission,
`backend/` owns the scheduler, scoreboard, register-file grants and sequencers,
`mem/` owns physical requests and response alignment, and `exu/` owns arithmetic.
After admission, a VLSU cursor can issue within one virtual page or across two
adjacent virtual pages. Keep the running VA at XLEN; read the increment, first
VPN parity, and PPNs from the issued queue slot. Parity selects between the
two PPNs even when the physical pages are not adjacent. The fault checker's
single-page ownership bit qualifies comparison against the MMU window's
registered first VPN. Do not capture a second tag or compare the live offer.

Use the same transport alignment for MEM/WB, retained-window admission, and
dispatch. For ordinary single-field VLE/VSE the distributed merger operates
on bytes: EEW scales the restart offset and extent, not the required alignment.
The store packer rotates byte enables with data and carries the spill into the
next beat; the load merger performs the inverse across ordered returns.
Do not split the stream at element boundaries or advance carry on a stalled
transfer. A declined proof still uses the exact element checker.

For strided segments on both backends, bound the distance between segment starts
and add the entire final segment before certifying the page. Keep overlapping
segments on the field checker. In the distributed backend, keep physical alignment
outside the two-bank transpose buffers in `distributed/mem/segment.rhdl`.
Each bank holds one DLEN row per field. Fill and drain advance independently
on transfers; reserve space before issuing synchronous VS3 reads. Track
segments in the ordinary physical row bitmaps. Release a store claim on
capture and a load claim on its field grant or empty-row skip at bank exit.
A skipped input beat supplies padding, not a destination release; it can
coincide with an older group's field grant.
Keep one field-row byte mask per bank. Every field of an element has the
same predicate and restart/tail bounds. For N fields, stores repeat each
mask bit N times to form the logical stream. Loads recover bit i from
logical byte i*N after alignment; padding and skipped beats contribute
zeros. Fill every slot before sealing, even when a slot needs no memory
response, so bank reuse cannot expose an old mask. Checked single-field
accesses bypass the transpose banks.

The beat packer stops at the next row or segment boundary, whichever comes
first. Retain its field index across logical rows and the AQ base across
physical splits. Load credits name interleaved offsets; the merger assembles
a logical row before transposition. Trace ancestry follows enabled bytes in
memory order, retaining a group through its last field.

The checker holds one XLEN-wide raw address per admitted instruction.
Indexed and single-field unit-stride checks keep the base fixed; strided and
unit-stride segmented checks advance it on seek or element advance, never
between fields. Apply pointer masking after offset and field arithmetic.
A fault on the second page reports the start of the suffix on that page.
Exact translations and segmented I/O prechecks share a pair of PPNs indexed
by virtual page parity. Keep the service per field: two fields on the same
page can have different PMAs. Issue the first device access only after the
remaining fields have passed their checks.

The VLSU has sixteen load metadata entries and buffers twelve returned load beats.
Store acknowledgements use a separate sixteen-entry FIFO of owners and element-boundary
bits so an ACK still belongs to its instruction after the store cursor advances.
`load_data` and payload-free `store_ack` each consume their own metadata head
on transfer, including concurrent transfers. A cached load hit can precede
an older disjoint vector store's ACK. Check each cursor's capacity before arbitrating;
neither a store ACK nor a masked skip needs a load slot. Normally a load reserves
return space at request acceptance. An unmasked, single-field contiguous cached
load may use free metadata without reserving return space if it is oldest,
or if it owns VLSeq and no older VRF access conflicts with its remaining
destination rows. Once AGEN advances past such a drainable VLSeq owner, younger
direct loads share twelve reservations in total: subtract only the drain owner's
pending fragments from the global count. Ordered load replies put that owner's
entire prefix ahead of every younger reply. A masked, segmented, or conflicting
drain owner grants no discount. Recheck the live owners and claims as the cursor ages.
The banked L1D can deliver an older store ACK around blocked load data; a store
that still needs a conflicting operand read is a distinct dependency.
A displaced prefix can enter the merger without its suffix; a completed row
needs only the fair VRF grant, never a later cache reply. Keep every accepted
load in the [pending count](distributed/mem/load-return.rhdl) until the merger
consumes its beat, including replies still held by L1D.

WB validates the full translation context and range. Distributed admission
and VXDQ store only the two physical pages and inclusive page offsets in
[`DistributedMapping`](distributed/common/memory-route.rhdl). The shared
descriptor view after admission exposes offsets, not complete virtual
addresses, in the certificate range. Strided and bounded indexed alias
checks use those offsets. Contiguous ranges and precise checks use the
original base, stride, and vector state. Only `precertified` authorizes the
saved pages; a successful precheck instead uses the pinned MMU window.

At ordered dispatch a direct memory operation takes one VXDQ entry and the
one-entry pipelined VMDQ on the same edge. VMDQ captures the translation;
include its footprint in scalar alias probes until VLAQ/VSAQ accepts it.
Each four-entry AQ holds its envelope until all requests have returned or ACKed.
Keep admission and physical alias probes full-width. After MMU checks, each
address queue stores PPNs sized for the highest mapped address, including devices,
independently of XLEN. Latch the granted slot on cursor launch, not the live
head or drain pointer. A checked stream can replace its closed slot's mapping
after the last fragment transfers; older replies use their own response metadata.
Only the head of the four-entry VXDQ can install register work, including any
paired VPS reader. It bypasses when empty and can accept a replacement on a
full-queue dequeue. Keep VMDQ arbitration eager-ready so that the atomic fork
sees address capacity independently of the VXDQ grant. Once installed, the
row scoreboards enforce cross-sequencer hazards.
VPS uses both operand slots for indices and permutations. During a reduction,
slot zero instead holds the packed identity, VS1 seed, and successive feedback
values until release. A seed return does not make either operand slot valid.
VPS shares one unread-index bitmap between indexed memory (VS2 indices) and
register permutations (VS1 indices or selection mask). A captured index releases
only that claim. Permutation VS2 data claims remain independent, even when both
roles name the same physical row. A replacement installs fresh claims on the
handoff edge, ahead of any return or discard for the old owner.
The permutation cursor's assembly row holds the slide-one scalar or a partially
assembled gather/compress result. Initialize it for the incoming kind only on
install: an outgoing slide transfers its last row on that edge, while compress
must first drain its partial row and transfer its end-of-scan token.
Independently of the VPS accumulator, `VectorRowExecute` shares one DLEN row
between an accepted permutation payload and a returning FP fold source. A final
permutation grant still captures the outgoing owner's data even when a fold
launches on that edge. Only the fold's operand-return edge replaces the row;
FP requests and feedback leave it intact.
For GPR/FPR fold results, reservation delays only the selected valid pulse.
The fold's `rd` and `carry` supply the payload: the last operand return precedes
reservation, and even a successor launched on the result cycle replaces them
only at its trailing edge.
On each granted VXSeq read, retain inclusive first/last bit positions and
eligible bytes with that row's control. VXU refines the boundary bytes and
applies the returning predicate; neither mask may come from a successor
accepted on the same edge.

The shared FP adapter reserves four result rows for one instruction. Three
right/third operand pairs cover the synchronous read and request pipeline.
Reserve both at read grant. A fully masked return refunds its operand credit
without joining the operand FIFO; otherwise release the pair on the last
accepted lane request. Fixed-latency lanes issue in row order and return in
that order, so they need no extra tag besides the owner. Divide and square
root allow only one outstanding lane.
Keep every reserved destination in `fp_rows` through its VRF write, including
fully masked rows and multiple fragments of the same destination. Only the
head can publish its flags or finish the instruction.

A checked macro reserves dispatch at allocation. Older work must still
issue; younger nonempty work cannot allocate until the checker finishes.
Empty owners may precomplete but cannot reclaim out of order. Start the
checker only when its owner is oldest and the memory paths have drained.
Authorization can precede the last VRF write, so it must not release this
barrier. Scalar ordering covers the following reclaim cycle as well.
This serialization and in-order VXDQ installation let the scoreboard use
only live row claims, including booked writes and delayed service results.

Resolved checker address commands use VMDQ. A queued launch and a same-page continuation share one
pre-issue slot. The last physical fragment frees that slot, including for
same-edge replacement; older replies can still be outstanding. There are no
per-sequencer input FIFOs.
The address head can install the next instruction once the cursor issues its
tail. The drain head releases the footprint independently of VRF writeback.
Allocation records older overlapping opposite-kind entries, plus older
overlapping stores for a store; disjoint addresses and load/load pairs
need no dependency. Compare both physical pages, not the virtual address.
VLSeq retains destination geometry and claims through the final granted write.
For an unmasked single-field contiguous load, that grant can also complete
the owner and install its successor. If a store takes the completion port,
retain the load owner without repeating its write. VSSeq retains operand
geometry through capture. Neither queues a second instruction.
Unmasked single-field contiguous loads generate their byte masks
in the VLSU; other loads wait for their sequenced operands. Return credits are
counted by instruction owner, and the merger accepts only the active VLSeq owner.
Checked streams retain exclusive ownership.
On the store side, the VLSU owns both ingress slots. For single-field stores
VSSeq advances on a granted VS3 read or an accepted mask skip. The one-cycle
return stage keeps the row, span, enables and tail for that decision, not a
copy of VS3. Sample one forwarded v0 slice ahead into a mask-only register;
it promises no data slot until the row issues. This keeps VRF grant arbitration
independent of same-cycle forwarded writes. Reserve room for issued skips too:
they carry packing/termination state. Release v0 on its last accepted sample;
release VS3 on synchronous capture or when a sampled mask proves it unused.
These can release different VS3 rows on one edge. Count a merger dequeue as
free space only when the entire buffered source row transfers. For segmented
stores, sample v0 once per group. Save it until all field reads or skips
have issued. Use transpose-bank capacity rather than downstream FIFO credit
to reserve each synchronous return. At a group boundary, issue field zero of
the next bank on the final return if the bank is free and v0 is ready. A
denied read advances neither the field cursor nor the source claims.
The exclusive checker starts only after older row work drains. A streaming
scatter bypasses ordinary store preparation; keep its cached VS3 tag valid
only within that stream, and bypass a fresh return to the current operand.
RV5Stage and RV2Wide continue to use [backend.rhdl](backend.rhdl) and its
single sequencer; neither imports distributed scheduling logic.

Keep the [distributed sequence checkpoints](README.md#distributed-sequence-tracing)
on existing handshakes: shared execute and special read ports in `backend.rhdl` and store
FIFO admission in `backend/row-memory.rhdl`. Streaming scatter observes VS3
capture and reuse in `backend/store-sequencer.rhdl`. The store packer selects
the live row and the retained spill independently according to enabled lanes. Trace the physical
return in `mem/vlsu.rhdl` using the response credit's owner, and the accepted VRF
write in `backend/row-memory.rhdl` using the load chain's write owner. Owner captures must
describe the transferring cursor, including fold selection and same-edge
replacement, rather than the next dispatch offer. The `vector-read-selection`
rsim fixture checks which read supplied each event under backpressure in both modes.
For precheck routing changes, run `vector-precheck-response`. It stalls admission
and the exact checker independently and checks the response parent at each handoff.
The backend captures only `VectorTraceInstruction` at owner allocation and indexes
that bank using each cursor's current owner. Memory sequencers receive the same observation bank;
they must not resample a live descriptor during a checked slice or retry.
These values feed event captures only, never functional controls or payloads.
Forward the core's selected ISA string for disassembly. A PC or owner number
is not an occurrence ID. Trace execute and special reads against the live
allocation; for memory, retain the descriptor through the dispatch head, checked
slices, address cursor, and store row preparation. Keep returned bytes and packed
store rows as the immediate data parents of load writes and store requests.
To validate occurrence identity across slot reuse, run the
[vec-memcpy owner query](../../../sims/tests/check-rv3wide-memcpy-owners.sql)
after [event-tracks.sql](../../../sims/tests/event-tracks.sql) on a regenerated
RV3Wide trace and compare cycles to the unmodified run.

## Implementation map

| Files | Responsibility |
|---|---|
| `decode.rhdl` | Component control relations, operand modes, configuration request formation, and operation legality |
| `bundles.rhdl`, `packed-bundles.rhdl` | Descriptor, beat, response, and packed transport contracts |
| `pipeline.rhdl` | Execution composition, shared-service scheduling, and register-port arbitration |
| `sequencer.rhdl`, `operand-fetch.rhdl` | Single descriptor cursor/checkpoint and fixed-latency operand capture |
| `instructions.rhdl`, `dependencies.rhdl`, `row-hazards.rhdl` | Persistent instruction owners, destination claims and register-row hazards |
| `completion.rhdl`, `slots.rhdl` | Result writeback, accepted ownership, and ordered metadata reclamation |
| `register-file.rhdl`, `packing.rhdl`, `mask.rhdl`, `execute.rhdl` | VRF with dedicated v0 read and packed SIMD operand/result shaping |
| `packed-load.rhdl` | Shared packed/checked memory metadata, packed response assembly, and retained carry |
| `packed-prepare.rhdl`, `splat-load.rhdl`, `load-response.rhdl` | Packed and splat transport preparation and immediate/delayed load response routing |
| `geometry.rhdl`, `precheck.rhdl` | Scheduling geometry and conservative certification footprints; captured-descriptor queries live on `VectorDescriptor` in `bundles.rhdl` |
| `backend.rhdl` | Common admission/execution composition, service forwarding, and precise fault transport; no named LSU protocol |
| `service.rhdl` | Shared arithmetic/result interfaces and lifetime summaries, independent of LSU and scalar scheduling |
| `admission.rhdl` | Descriptor credit, head certification, pinned-window release, queued-kind summaries, and registered outcomes |
| `memory-issue.rhdl` | Shared LSU issue selection, packed-load bypass, ordinary lookup register, and durable capture feedback |
| `memory-controller.rhdl` | WB decisions, split ownership, precise feedback, certified release, and arbitration of tagged data returns |
| `replay.rhdl` | Durable request retention/retry cursors and independent store acknowledgements |
| `instruction-metadata.rhm` | Canonical base decode domains and scalar operand/destination metadata |
| `udb.rhm` | Shared execution geometry and architectural policy for named-core UDB projections |
| `profile.rhm` | Shared scalar/vector capability validation and execution half-precision selection |
| `fp.rhdl`, `muldiv.rhdl` | Shared arithmetic operands and tagged result conversion |

Packed multiply selection is a host choice on `VectorExecution`. Scheduling
and operand issue use the same `vector_packed_multiply` predicate. Once the
operand mask is known, the accepted issue beat carries its FP, multiply/divide,
and packed-product enables through the flushable EX register. EX uses those
enables for result formatting and service dispatch. Packed products use the
per-lane write mask even if lane zero is inactive; singleton services launch
only for an enabled lane zero. GPR and FPR return strobes capture a live
non-memory issue on the same edge as the EX operands, with the same replay
kill. For `vfmv.f.s`, the registered EX destination and VS2 element zero
drive the FPR write directly, with NaN boxing at the element width. Do not
route it through the general VRF write-data mux. The mature beat checks
that neither a return nor a same-cycle owner replacement moved.
Keep source
rows narrow for widening multiplication: the numeric formatter selects the
product half, while operand fetch remaps that half's enables and reads a full
destination-width old-vd row. Do not widen inputs through the ALU packing path.
Normalize uncared MAC product-select fields at the numeric boundary, not in
instruction decode. Scalar returns use the same numeric formatter's lane zero.

`mask.rhdl` uses the standard `prefix_scan` for selected-bit ranks and the
word total. Widen leaves to include the all-selected count before scanning;
the caller still owns cross-word carry and its maturity-qualified update.
The `rv5stage-vector-reduction` fixture checks scan masks, iota/count results,
and compression through the production pipeline and LSU readback.

`pipeline.rhdl` keeps one XLEN continuation for the next dependent beat.
The first scan beat selects its seed in EX (all ones for `vfirst`, zero
otherwise); reductions take the seed from their operand. Admission must not
overwrite the word: an older tail may still need it in EX. Nonfinal integer
folds and scans advance it in issue order at compute maturity. Nonfinal FP
folds advance it at drain only for the still-active sequencing owner. Final
and canceled-owner FP returns complete their tagged slots normally without
changing the continuation. Keep the per-owner interlocks independent of the data.
Use `rv5stage-vector-reduction`, `rv5stage-vector-fp`, and `rv5stage-vector-overlap`
for these paths; the overlap fixture admits a scan alongside a delayed FP return
and repeats through owner-ring wrap. It also returns a canceled nonfinal FP
fold after its successor's first result, and checks back-to-back integer issue timing.

Packed multiplication reserves calendar client 2 before its synchronous reads,
with a six-cycle delay through operand capture, EX, and the four-stage numeric
pipeline. Ordinary local writes continue using that client's shorter delay;
scalar multiply and FP retain clients 0 and 1. Even empty/masked beats finish
on the reserved edge. Completion retains byte enables and a singleton FP-mask
enable rather than a full bit mask. The beat's existing mask-destination flag
and shift select the reconstructed mask; an assertion checks lossless capture.
Immediate arbitrary mask writes bypass this representation. Reconstruct the
physical mask without adding a stage or changing result arbitration, and retain
numeric byte saturation qualification against that mask. Passive cosim reports
packed launch at allocation separately from queued scalar launch; their mutually exclusive
architectural returns use the existing multiplier-return observation.
Local read admission uses `prior_claims_available` for client 2, observing
accepted scalar multiply/FP claims before promising the local return edge.

Scalar-bank results join the same atomic read admission through separate
`scalar_writeback` and `floating_writeback` claims. Both carry the computed
sequence-to-result delay; reject a conflicting claim before any operand read
or reservation advances. The backend forwards these claims without storage.
RV2Wide books the GPR and FPR calendars separately. RV5Stage accepts FPR claims
under its existing exclusive-owner policy. Keep standalone fixtures' unused
claims explicitly ready rather than accidentally stopping their sequencer.

`../mmu/vector.rhdl` owns certification/probe contracts and
`../mmu/vector-window.rhdl` owns the pinned two-page window. The named MMU owns
lookups, walks, permissions context, and invalidation. `VectorBackend` composes
`VectorAdmission` and execution, including the
certified-outcome assertion and queued-kind summaries. Named wrappers connect
its memory streams to their LSU adapter and select WB policy, fault-provenance
types, drain qualification, arithmetic resources, and descriptor queue timing.
Passive execution taps are nested under the backend component; memory taps stay
on the named LSU. Keep their capture bindings aligned when changing hierarchy.
Use the common `service` interface for arithmetic and architectural-result
forwarding rather than redeclaring its ports in each wrapper. Keep the FPR
scheduling claim separate to preserve RV5Stage's exclusive owner and the
superscalar calendar. Wrapper-wide `active` still includes each adapter's own
retained work; it is not merely a backend summary. Disabled variants terminate
the same interface without allocating execution state.

Keep `precheck.rhdl`'s fast start preparation separate from fast range
qualification. RV5Stage registers the start/wrap proof and geometry at EX/MEM;
RV2Wide computes both helpers in EX. Neither helper owns validity, registers,
certificate context, or retirement. Validate changes through
`rv5stage-vector-memory`, `rv2wide-core-vector`, and its RV32 counterpart.
`VectorMemoryIssue` composes `VectorReplay` with certified/direct arbitration,
the ordinary lookup register, packed-load bypass, and delayed capture feedback.
On a certified transfer, capture feedback takes the original VA and PC from the
live offer. The replay slots retain only the physical lookup address; retries
must neither resample translation nor repeat authorization. Faultable attempts
bypass those slots and retain the full VA through lookup.
Do not add buffering or flush the durable-feedback pipe during recovery. An
older registered lookup wins over a packed bypass; the latter retains ready-valid
backpressure until it can launch. Both adapters use `VectorMemoryController`,
which drives this frontend from the WB decision. Each adapter registers a
`VectorLookup` with either load data or guest fault provenance, never both.
The WB `VectorMemoryAction` distinguishes immediate data from split returns,
keeps the exact cause and fragment address on faults, and carries no payload
for admission, split launch, or retry. `VectorMemoryWriteback` holds the WB
payload on a misaligned attempt. All such attempts flush younger work; only
acceptance transfers the payload to the pending split. Keep this write enable
independent of slow-port readiness. `vector_split_writeback` pairs the held
decision with the adapter's reply without another payload register. The controller reports
precise feedback on that edge and queues successful split data for completion.
Only certified hits depend on completion readiness. Keep that ready path out
of precise feedback because the feedback itself can affect write availability.
The replay ring's Decoupled attempt advances only on transfer, so an older registered lookup
can defer a captured packed load without another payload buffer or a lost request.
The backend installs a certified or faultable successor through the ordinary
sequencer handshake, independently of LSU drain. `memory_start_pending` remains
true until the current faultable descriptor's first memory read transfers.
While pending, the backend qualifies the existing `schedule_enable` with the
caller's `memory_start_ready`; subsequent reads retain the normal authorization
and suffix-replay protocol. Replacement clears the started bit ahead of an old
tail transfer, so the next descriptor cannot inherit permission.

The LSU promises next-cycle acceptance only with no older preparation stages,
split owner, or future durable capture. `VectorReplay.empty_after_release`
credits only an empty ring or a real final release, including same-edge capture.
The final certified WB attempt may release capacity on the first-read edge;
retry, blocked completion, and split takeover must not supply that credit.
The last registered operand return is covered by its actual durable capture,
not by a global sequencing-idle summary. Never predict a future cache outcome,
permit a scheduled read to stall later, or wait for accepted slow responses.

## Change workflow

Keep this boundary independent of RV5Stage when adding another caller. Reuse
component decode relations, but compose scalar decode columns in that caller.
Do not add compatibility re-exports through the old named-core paths.
Keep operation modifiers partial behind their consuming discriminator, including
nested scan controls. Widening and narrowing both use signed operand preparation;
do not free those fields on narrowing rows. FP rounding selection remains cared
for dynamic, fixed-RTZ, and round-to-odd operations, but not nonrounding units.
Preserve trace event labels and passive observation fields when moving code;
instrumentation consumers depend on ownership and timing, not source location.

`VectorReplay.skip` resumes attempts after an oldest owner accepted by a split
transaction; `retry` instead rewinds to that owner. Neither event deletes
accepted response ownership. Recovery suppresses attempts while still allowing
durable capture. Keep acknowledgement readiness independent of cache commit.
Preserve caller-selected pipelined versus registered descriptor credit: changing
it can introduce a combinational cycle through WB and LSU readiness.
Descriptor capacity is independently selected with `~dispatch_depth`; size the
queued-kind counters for the full inclusive occupancy range. Capacity changes
must not change faultable-memory barriers, head certification ownership, or
the single sequencer's dispatch order.

Move direct behavioral fixtures with their implementation. Shared fixtures
decode vector controls directly rather than instantiating a named core decoder.
Integrated CSR/decode, admission, MMU/cache, and software tests remain with their
named core. Existing `rv5stage-vector-*` fixture IDs are retained as runner
selectors; the corresponding direct emitters and rsim drivers now live here.
The generic host clock/response scoreboard helper lives in
`../tests/rsim/driver.hpp`; named-core memory encodings remain with their caller.

## Validation

For row hazards, prove the physical geometry and compare substituted C++
against ordinary rsim. The three arguments count rows per register,
instruction owners and completion slots.

```sh
tools/rspecl-prove prove --design cores/common/vector/row-hazards.rhdl --entry VectorRowHazards 2 4 8
tools/run-racket-tests.sh cores/common/vector/tests/row-hazards-mixed.rhm
```

Run `vector-completion-row-rv32` and `vector-completion-row-rv64` when changing
completion-slot row ownership. They check writeback under backpressure, an
older return on the edge a younger row resolves, out-of-order hazard release,
and reuse of both physical slots for different rows.

For VRF storage or forwarding changes, run `vector-register-file-rv32` and
`vector-register-file-rv64`. Their independent word-array oracle covers all
four simultaneous reads, independent valids, partial-write forwarding, v0
versus same-chunk aliases in other registers, immutable read snapshots, and reset.
Run `rv5stage-vector` for VLEN128/256/512 packing and in-place writes, plus
`vector-masked-load-rv32`, `vector-masked-load-rv64`, and
`rv5stage-vector-overlap` for production execution and delayed completion.

For extraction or service-boundary changes, run the existing focused fixtures:

```sh
tools/run-racket-tests.sh cores/rv5stage/tests/vector-ctrl-test.rhm cores/rv5stage/tests/core-ctrl-test.rhm
FIXTURES='rv5stage-vector-overlap rv5stage-vector-packed rv5stage-vector-sequencer-rv32 rv5stage-vector-admission' python3 tools/testing/rsim/run.py
moon run rhodium:check-boundaries
```

The overlap fixture covers persistent response ownership across sequencer
replacement, consecutive faultable indexed stores, middle-element retry/fault
with delayed accepted responses, partial-word compression after a middle-beat
retry, and split authorization/retry/fault behind an accepted prefix.
It compares the owner and sequencer claims at admission and checks that a
five-field load to `v27`–`v31` blocks a read of `v31` but leaves `v26` available.
The `vector-operand-handoff-rv32` and `vector-operand-handoff-rv64` fixtures
hold a successor across memory backpressure, accept it on tail authorization,
and read back the packed load, strided load, integer move, and FP move results.
They alternate descending stores and `vfadd.vf` under sequencing and FP
backpressure, checking both store addresses and the untouched scalar FPR bits.
They also stall a two-field packed store with its successor offered, check both
stored fields, and read back the scalar move accepted on the store's tail.
For a certified store, accept the successor on the final read instead.
Check the old store's byte lane on return and the successor's independent result.
For the shared EX word, these fixtures follow mask logic with `vfmacc.vv`
and `vfmadd.vv`, checking all three boxed operands across FP backpressure.
The RV32/RV64 multiply fixtures check consecutive mask and integer MAC beats
with the multiplier stalled, then read back both destinations.
The `vector-masked-load-rv32` and `vector-masked-load-rv64` fixtures retry
an enabled byte, complete a younger byte first, then read back the whole row
to check that the delayed write preserves its neighbors. They also stall
aligned and split indexed gathers, retry or fault the second element, and
read back the accepted prefix after its delayed response.
The RV2Wide memory adapter fixtures also check consecutive
precise commits and younger-attempt suppression on retry/fault. Packed and RV32
fixtures cover transport and row geometry. The `vector-memory-element-step-rv32`
and `vector-memory-element-step-rv64` fixtures check the issue and retry addresses
across segment fields, strides, nonzero `vstart`, and backpressure.
The `vector-issue-address-rv32` and `vector-issue-address-rv64` fixtures switch
modes at tail issue and tail authorization, stall a retry with younger beats
outstanding, and check packed replay on both sides of XLEN address wraparound.
The `vector-element-move-rv32` and `vector-element-move-rv64` fixtures check
high-bit aliases, scalar destinations, and same-edge replacement of a stalled move.
The `vector-gather-index-rv32` and `vector-gather-index-rv64` fixtures check the
dependent read on the VRF return cycle and after a stall, including high-index
aliases for both ordinary and EI16 gather. They distinguish the policy bits
from every reserved upper `vtype` bit. The RV32/RV64 `rv2wide-core-vector`
fixtures check architectural `vsetvl`, CSR readback, and vector execution
before and after clearing `vill`.
The sequencer fixtures also stall a final compression write, cancel as its port
reopens, and immediately read the old destination with the next instruction.
They separately retry the final write and check that the authorized byte is restored.
For a maximum-length SEW8 remainder, they retry the second source beat and
the final write separately, then read back both rows, including the untouched byte.

The packed fixtures compare the issued claims and replay checkpoint against
the expanded layout sampled at read launch. Sweep direct stores across every
byte rotation with nonzero `vstart`, a replay, and a partial tail.
The fixtures hold the VRF write grant low throughout stores, checking ring
wrap, empty stores, and masked segmented retries with delayed/reordered replies.
They verify memory contents, unchanged VRF state, and complete response drain.
Full-row hit checks require same-edge writes past older pending responses and
while alignment is unavailable. Head hits and delayed head returns must release
on their write edge, including simultaneous acceptance and repeated ring wrap;
younger direct writes retain ordered metadata. Check the release-tag sequence
independently of VRF writes. Delayed full-row producers honor backpressure;
immediate hits require the promised write grant. LSU tests cover concurrent
store-hit bookkeeping and a backpressured load return, same-cycle packed-load
lookup and two-cycle hit return, registered-access priority, and retained mixed
timing retries in both XLENs. Passive cosim capture
must retain both events independently in the same settled sample.

Run `vector-packed-carry-rv32` and `vector-packed-carry-rv64` for partial-row
storage changes. Their public-port oracle stalls partial assembly and closed-owner
flushes, checks foreign-row claims across owner handoff and slot reuse, then
writes overlapping bytes under the next owner without stale enables. Every
split position also exercises same-edge prefix write/suffix capture and a stalled
merge that finishes the next row. Keep both instrumented packed fixtures and
`rv5stage-vector-overlap` for integration and accepted-byte lineage.
Check segment claims at register boundaries with masked holes, and replay
words that split a field mid-element against the original issued byte map.
For the metadata bank, check simultaneous packed and checked writes,
decision bypass, and reuse after replay while a packed load remains pending.
The `vector-packed-carry-reuse-rv32` and `vector-packed-carry-reuse-rv64`
variants force the successor to reuse the same physical slot while the old
carry is stalled; check both owners' row hazards before and after the flush.

The RV32/RV64 packed fixtures also run production event instrumentation. Their
byte-level oracle derives VRF contributors from accepted public transport
addresses and masks, checking exact write-parent sets through reordered returns,
ring reuse, masked/segmented assembly, split rows, carry flush, and replay.

The `event-vector` rsim fixture checks result-completion versus slot-release
site ownership and capture schemas alongside its dynamic sequencing oracle.
The sequencer fixtures force selected uncared decode modifiers high to exercise
their unobservability through legality, operand preparation, and writeback.
Care-mask regressions remain in `../../rv5stage/tests/vector-ctrl-test.rhm`.
The RV5Stage admission fixture checks the caller boundary. Add its vector-memory
and MMU replay fixtures for translation/LSU behavior changes, FP/muldiv fixtures
for shared arithmetic changes, and cosim/event fixtures for observation changes.
Its public-port observations require indexed-store dispatch on the older compute
tail edge and first sequencing before the last arithmetic write. Its certified-
load/faultable-store case installs the successor on the older tail but holds the
first read through final memory preparation and actual release.
Use the managed Racket wrappers and keep generated HDL/native builds untracked.

For packed multiply integration, run `vector-multiply` and
`vector-multiply-rv32` for production-engine data, beat count, consecutive issue,
scalar fallback, masks, vstart, widening, overlapping service returns, and replay
checks; run `rv2wide-core-vector`
and `rv2wide-core-vector-rv32` for caller integration. Shared scalar formatter
changes also require `rv5stage-vector-muldiv`. The native vector cosim adapter
test covers atomic packed launch and same-edge old-result/tag replacement.

For descriptor-capacity changes, run the shared `vector-admission-one`,
`vector-admission-two`, `vector-admission-three`, `vector-admission-four`, and
`vector-admission-eight` rsim fixtures. Their FIFO oracle covers full registered
credit, empty bypass, simultaneous transfers, pointer wrap, immutable snapshots,
full-capacity kind summaries, reset, and the uncertified-memory outcome barrier.

For admission/replay extractions, cover both callers with
`rv2wide-core-vector`, `rv2wide-core-vector-rv32`, `rv2wide-vector-memory`,
`rv5stage-vector-admission`, `rv5stage-vector-memory`, and
`rv5stage-vector-memory-one-slot`. These preserve registered WB credit,
precise versus certified outcomes, split ownership, and depth-one ring indexing.
