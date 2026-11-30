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
winner. The [executable contract](../../examples/formal/chi-ram-scheduler.rspl)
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
