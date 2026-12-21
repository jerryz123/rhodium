<!-- Describes the public boundary of CHI subordinate engines and storage. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# CHI subordinate engines and storage

Use `chi/subordinate/` for native SN channel sequencing: one-outstanding
single-beat devices or multibeat RAM with synthesizable and DPI-backed storage.
Contributors should read [DEVELOPING.md](DEVELOPING.md).

## Get started

Import the defining modules directly, or use the package-wide
[`chi/main.rhdl`](../main.rhdl) facade. Choose
[`CHISingleBeatSubordinate`](single-beat-subordinate.rhdl) for MMIO registers,
[`CHIRam`](ram.rhdl) for synthesizable storage, or
[`CHIDPIMemory`](dpi-memory.rhdl) for sparse simulation memory. The
[backing-memory guide](../README.md#shape-the-backing-memory-boundary)
describes their configuration and shared channel contract.

## Public contract

`CHISingleBeatSubordinate` retains the request and read snapshot, validates
write association, exposes precise read/write acceptance pulses for device
effects, and holds responses under backpressure. `CHIRam` and `CHIDPIMemory`
share one multibeat controller and native `CHISNChannels` semantics but own
different storage backends. Their configuration supports native transfers
from one physical DAT beat through 64 bytes; a narrower service can use the
[transfer fragmenter](../adapters/README.md).

The [memory controller](memory-controller.rhdl) exports
`CHIRamOperationScheduler(p, slot_width, read_completion_depth, write_completion_depth)`.
Each accepted packet reserves a slot in **its own lane** until the response
transfers, including while that response is stalled. A backend return is
routed by the returned operation's write bit, not by the current arbitration
winner. The [executable contract](memory-controller.rspl)
checks the full returned record in arrival order within each lane. It requires
well-tagged request offers and a prior unpaid issue of the tagged direction
for every return; it does not promise a return time or verify memory contents.

SRAM and DPI both instantiate `CHIRamScheduledBackend`. It emits one return
for the preceding edge's issued packet, unless reset intervenes. It retains
the entire operation and pairs it with the storage word sampled on the return
edge (zero for writes). For this closed path each lane's retired records are
therefore a prefix in **request acceptance order**, even across independent
stalls. The caller supplies correctly tagged offers; correctness of the
storage word itself is a separate property.

`CHIRamResponseSubsystem` connects that ordered history to the CHI channels.
Each transferred read beat produces a CompData carrying its return identity,
DataID and data; only a final DAT transfer frees its slot. Intermediate write
beats drain silently. A final write frees its slot on the **external Comp
transfer**, not when the response is offered or when a competing DBID wins RSP.
The [response contract](memory-controller.rspl) covers
active edges and independent DAT/RSP stalls; it does not assert eventual service.
The [slot-bank contract](subordinate-slots.rspl) tracks ownership. The
[production RAM refinement](ram.rspl) composes
it with the response and queue contracts: a stalled DBID does not authorize
write data, and a live slot cannot be reused on its retirement edge. The final
read DataID is computed from the retained REQ address, size and DAT width.

For the SRAM backend, the same contract derives addresses from accepted REQs
and write bytes from transferred DATs. It checks each initialized byte of a
returned DAT against the state at read issue. A disabled byte lane retains its
earlier value; an unwritten byte has no promised value. This property does not
apply to the external DPI backend.
Write data belongs to the request granted that DBID, even if another request
is now on REQ. A read returns one whole-beat snapshot: it cannot mix bytes
from opposite sides of a racing write. A later write can complete while a
previously offered read is stalled. A parent uses only the CHI pins; its
readback seal does not expose when storage issued.

The public `CHIRam` contract checks the origin and identity of valid RSP
and DAT offers even when the receiver is stalled. Only handshakes advance
ownership and delivery; an offer alone does not guarantee progress. DBIDResp
identifies the oldest ungranted write by SrcID and TxnID. Its DBID stays
reserved through the Comp handshake, including after all its write data
has arrived. Comp must match that write and cannot precede any of its stores.
Read responses use ReturnNID and ReturnTxnID, which can differ from the
requester's own IDs. They follow request order and then increasing DataID
within the transfer. A 64-byte read uses DataIDs 0, 1, 2, 3 at 128 bits,
0, 2 at 256 bits, and 0 at 512 bits. The [transaction_identity theorem](ram.rspl)
checks these routes and payloads using only the public contract.

The monitor tracks one arbitrary word through the transaction history,
covering every word at any aligned base. It guarantees readback of
initialized bytes for supported, aligned, in-range requests and legal write-DAT
offers for granted DBIDs. The [masked_readback theorem](ram.rspl) checks the
updated word and preservation of the adjacent beat. A read requested before
the overwrite but transferred after completion may return the old or updated
word; the public handshake history does not distinguish the two cases.
It does not promise eventual response.

### Memory transfer tracing

Pass `~trace: "memory/chi"` to `CHIRam` or `CHIDPIMemory` to observe the
accepted REQ, RSP, incoming DAT and outgoing DAT on `.req`, `.rsp`, `.rxdat`
and `.txdat`. The DBID response inherits the write request. Each write DAT joins
its sender's lineage with the DBID response accepted for that slot. A DAT
credit return keeps only its sender's lineage. Comp
inherits every DAT occurrence for that write, including when packets from
several transactions interleave. A stalled response emits on transfer.

## Single-beat device contract

`CHISingleBeatSubordinate(p, label)` supplies one-outstanding, single-beat
MMIO sequencing on a native `CHISNChannels` port. It returns DBID zero for
writes, validates write opcode/TxnID/source/target association, and holds
responses stable under backpressure. Its `device.decode` port exposes the live
REQ candidate; the device supplies `supported` and the read snapshot.
`decode.accepted` marks the request acceptance edge. The independent
`device.write` port supplies the retained request and the current ordinary DAT
offer. `write.supported` adds device legality; `write.ready` permits a legal
write to stall. Use `write.expected` for phase-sensitive readiness and
`write.accepted` for write side effects.
Credit-return flits are consumed without starting a transaction. Reset aborts
the transaction. Callers must restrict accepted operations and sizes to their
single-beat read/write profile; this engine does not implement retry, coherence,
or multibeat storage transactions.

## Single-beat request lifecycle

The diagram illustrates the current engine's handshake phases; these phase
names are implementation details, not additional CHI protocol states. Each
transition requires the indicated transfer to be accepted, so output
backpressure holds the phase and its retained request or read snapshot.

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> ReadResponse: read REQ accepted
    ReadResponse --> Idle: read DAT accepted
    Idle --> WriteDBID: write REQ accepted
    WriteDBID --> WriteData: DBID RSP accepted
    WriteData --> WriteResponse: write DAT accepted
    WriteResponse --> Idle: completion RSP accepted
```

Reset returns to `Idle`; link-credit returns do not advance a transaction.
The device read snapshot is captured with the read REQ, while the write side
effect occurs when the write DAT is accepted.

## Single-beat request tracing

`CHISingleBeatSubordinate` supplies intrinsic tracing contracts from accepted
ordinary REQ traffic to its RSP and read-DAT outputs. Both outputs retain the
same request occurrence through DBID, delayed write data, and backpressure;
ownership ends on final write completion, read completion, or reset. Credit
returns do not capture or release ownership. These are request-ownership edges,
not separate write-data provenance edges.

The contracts add no checkpoints or functional buffering. Place event
annotations on surrounding Flow routes; optional compiler instrumentation
provides metadata storage and DPI emission.

## Limits and navigation

The single-beat engine does not implement retry, coherence, or multibeat
storage. SN-F selection does not make RAM coherent; a Home owns coherence
before issuing non-snoopable subordinate requests. See the
[non-coherent profile](../README.md#initial-non-coherent-profile) and the
[device guide](../../devices/README.md) for platform register policy.
