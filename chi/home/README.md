<!-- Describes the public boundary of CHI Home engines. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# CHI Home engines

Choose a non-coherent, coherent, or inclusive Home for the requester-to-
subordinate boundary. Shared Home configuration and snoop-target contracts
support these distinct engines. Contributors should read
[DEVELOPING.md](DEVELOPING.md).

## Get started

Import the defining modules directly, or use the package-wide
[`chi/main.rhdl`](../main.rhdl) facade. The
[engine selection table](../README.md#choose-the-transaction-engine) and
[end-to-end path](../README.md#build-an-end-to-end-path) show where each Home
fits; the [delivered profile](../README.md#initial-coherent-home-engines)
defines the supported request and snoop families.

## Public contract

RN-I endpoints may issue coherent non-allocating `ReadOnce` and `WriteUniquePtl`
accesses. They snoop resident RN-F copies without creating an RN-I directory
resident; physical noncoherent regions continue to use NoSnp requests.

`CHIHNI` selects one or more SN-I services for non-coherent traffic. `CHIHNF`
provides a single-transaction coherent Home without an LLC. `CHIInclusiveHNF`
adds bounded transaction slots, set-associative storage, resident tracking,
and buffered dirty-victim writebacks. All three preserve the distinction
between the requester-side Home map and the subordinate service selection.
On `WriteCleanFull`, the inclusive Home absorbs dirty bytes just as on
`WriteBackFull`, but retains the requester's directory entry and permission
information. A later reader must still probe a possible silent writer.

`CHIInclusiveHNFConfig` defaults to four outstanding completion-
acknowledgement entries. Set `~comp_ack_entries` to size this bounded DBID table
for the expected acknowledgement latency and requester concurrency.
Set `~victim_writeback_entries` to the positive number of dirty replacement
lines that may progress independently of their refills; it defaults to one.
Demand slots use the low subordinate transaction IDs and writeback entries use
the following IDs. CHI limits one requester to 1024 outstanding transactions,
so the configuration enforces that combined limit even though TxnID is 12 bits.
`CHIHNFConfig(~transaction_slots: ...)` separately selects one through 64 live
coherent transactions. `CHIInclusiveHNF` uses those slots as Home TxnIDs/DBIDs,
permits distinct sets to overlap, and serializes requests that address an owned
set. An LLC hit may return while a distinct-set miss waits for subordinate
memory. On requester DAT, the inclusive Home selects ready responses round-robin
and sends all requested beats of one response before starting another.
Backpressure pauses that response without changing its owner.

After initialization the inclusive Home accepts one backing DAT and
one backing RSP every cycle, even with all slots occupied, requester outputs
stalled, or the SRAM busy. Each fill packet, including the last, lands in
the issuing slot; accepting it does not mean the line is installed. Once a
buffered writeback owns a resolved dirty victim, its parent
slot may issue the replacement refill without waiting for the backing write
completion. The new line is not installed or returned until that completion
succeeds. A failed writeback drains an issued refill and restores the complete
post-snoop victim in its reserved way. Resident snoops issue on consecutive
accepted cycles with distinct transaction IDs and may complete out of order;
the owning Home transaction advances only after every targeted RN-F completes.
A completed fill can install while another set receives copyback data or issues
a backing request. Installation and lookup still share one line-data port;
neither operation requires an unrelated requester output to drain.
The transaction-slot parameter defaults to one for compatibility. The
[SoC presets](../../socs/README.md) select the capacity for each inclusive Home.

## Inclusive Home resources

This diagram illustrates the current `CHIInclusiveHNF` resource arrangement,
not a separate port or ordering contract. Demand slots retain each live
transaction and own a set while they access the directory and data SRAMs,
issue snoops, wait for subordinate service, and commit final directory state.

```mermaid
flowchart LR
    RN["RN requester"] --> Slots["Bounded demand slots<br/>set ownership and line state"]
    Slots <--> Directory["Combined tag/metadata SRAM<br/>fair lookup or slot commit"]
    Slots <--> Data["Line-data SRAM<br/>paired lookup or data write"]
    Sweep["Reset sweep: one set per cycle"] --> Directory
    Slots <--> Snoop["RN-F snoop targets"]
    Slots <--> SN["SN-I subordinate service"]
    Slots --> Victim["Bounded dirty-victim<br/>writeback buffer"]
    Victim --> SN
    Slots -->|reads requiring CompAck| Ack["CompAck table<br/>granted-set reservation"]
    RN -->|CompAck| Ack
    Ack -. same-set admission gate .-> Slots
    Slots --> RN
```

A buffered victim writeback can overlap its replacement refill, but the new
line cannot be installed or returned before writeback completion. After final
read DAT, a modified directory entry is committed before its demand slot can
be reused. A separate CompAck entry may still exclude other transactions from
the granted set; other sets can continue. Clearing either reservation alone
does not release a set that still has the other owner.

The directory stores each way's line address, valid/dirty bits, resident mask,
and possible-writer mask together. Transactions retain their selected entry
locally. After protocol completion, modified entries wait for a round-robin
commit across slots; lookup and commit classes alternate when both are eligible.
With N demand slots, a continuously pending commit is accepted within at most
2N normal directory operations, independently of external output stalls.
Unmodified transactions need no commit. Directory commits may overlap data
writes; lookup reads launch both SRAMs together.

Coordinated reset clears the directory with one all-way write per set. No CHI
traffic is accepted or emitted during reset or this sweep. Normal operation
starts after `sets` write cycles following reset release (512 cycles for the
Simple SoC). Reset during the sweep restarts it. Data SRAM contents need no
reset because every directory entry is invalidated. Independent requester state
surviving a Home reset remains unsupported.

## Inclusive Home event tracing

The optional event compiler emits `home/transaction[slot]` residency for every
configured transaction slot. Admission captures the request address, symbolic
opcode, TxnID, and SrcID once. Incoming Flow ancestry enters that residency;
requester RSP/DAT and subordinate REQ/write DAT inherit the actual selected
slot's occurrence. Buffered dirty-victim writebacks retain the causing
transaction's occurrence from enqueue through their requests and data beats,
even while another transaction wins the shared outputs. Overlapping
transactions occupy distinct Perfetto lanes, and reused transaction IDs do not
merge occurrences. Residency includes lookup, snoops, refill/writeback waits,
and output backpressure; it ends on final DAT, terminal completion, copyback
retirement, or epoch reset, not on the first response beat. Delayed `CompAck`
retains the separate granted-set reservation described above, after the demand
slot's residency has ended. The private directory-commit wait also lies outside
that public transaction residency.
Ordinary elaboration adds no event instrumentation or functional buffering.
These are transaction lifetimes, not a trace of every internal FSM state.
Separate victim-writeback and CompAck residencies are not yet annotated.

These edges describe request ownership, not backing-memory data provenance.
Incoming subordinate and snoop/data contributions are not incorporated into
requester-response ancestry yet. Callers may observe subordinate transfers
without adding checkpoints inside the Home or victim-writeback buffer.

Home-to-memory request and write-data ancestry is supported in
SingleCoreRV5StageSoC. Its emitter enables
[partial tracing](../../rhodium/event/README.md), so missing contracts such as
the uncached engine's ownership become explicit ancestry gaps instead of
blocking all instrumentation. IO-MSHR and uncached ownership remain unannotated.
This does not establish complete NoC or memory-controller graph coverage;
partial tracing does not change the Home's functional request/response behavior.

## Shared configuration and snoop targets

Import `lib("chi/home/home-common.rhdl")` for shared `CHIHNFConfig`,
`CHIHNFParams`, `CHIHNFIdentity`, and Home request/message policy helpers.
It does not instantiate a Home engine. These types remain available through
`chi/main.rhdl` and their existing coherent-Home exports.

`CHIHNFParams(home, config, subordinate_service)` derives its
`subordinate_endpoint` from that service and validates it against the Home
configuration.

`CHIHomeSnoopTargets(config)` in [`home-snoop-targets.rhdl`](home-snoop-targets.rhdl)
tracks pending snoops in configured endpoint order. Its `load` valid-only input
replaces the target mask; its `target` ready-valid output offers the lowest-index
pending NodeID. An accepted target clears that bit and updates `expected_node`,
which remains unchanged on a later mask load. Reset clears both registers.
Loading takes priority over dispatch; callers should keep these events exclusive.
The Home controls when dispatch is allowed and when responses are complete:
an empty pending mask does not mean the last responder has finished.

## Limits and navigation

Inclusive-Home implementation states are private, not CHI protocol vocabulary.
The noncaching Home remains single-transaction and broadcast-based. General ordering,
broader retry use, same-set parallelism, and additional coherent request
families are outside the delivered profile. See the
[Home engine limits](../README.md#initial-coherent-home-engines) and
[cache maintenance](../README.md#cache-maintenance) contracts for details.
