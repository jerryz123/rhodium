<!-- Documents Superscalar's byte-oriented fetch, two/three-lane execution, and precise retirement interfaces. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Shared superscalar pipeline

This package owns one shared pipeline, used by both
[RV2Wide](../rv2wide/README.md) and the experimental
[RV3Wide](../rv3wide/README.md) entry points. Each has its own configuration class and hart wrapper. Their
`pipeline` fields contain a `SuperscalarPipelineConfig`, which owns shared
parameters, defaults, validation, and architectural descriptions. The named
wrappers do not duplicate those fields or reconstruct the pipeline config.
The supplied issue module selects two or three instruction lanes. RV3Wide adds
an integer ALU lane that can also own the existing shared services and branches.
Both cores fetch eight bytes per
cycle; RV2Wide uses a 4R2W register file and RV3Wide uses 4R3W. The examples below use RV2Wide; replacing `rv2wide` with `rv3wide` selects
the corresponding independently named hart with the same CI workload policy.

Superscalar is an in-order, two/three-issue processor under construction. `Superscalar`
fetches instructions through a shared L1I and executes through the shared L1D;
it supports Bare/Sv39 addressing with shared M/S/U CSR/trap state and optional
H/Sha guest execution with Sv39x4 translation. `SuperscalarCore` remains the
independently usable RR-through-WB execution slice. It executes scalar RV32IMACB or RV64IMACB, optionally RV32IMAFCB or RV64IMAFDCB:
integer arithmetic, word arithmetic, LUI/AUIPC, branches, JAL/JALR, and scalar
loads/stores, including retained misaligned accesses in cacheable normal memory.
It also executes Zicond and Zimop, plus Zicsr, ECALL/EBREAK, MRET/SRET, WFI,
SFENCE.VMA, FENCE, and FENCE.I at WB.
See [DEVELOPING.md](DEVELOPING.md) for ownership and validation.

For complete BootROM/FESVR execution, select `mini-rv2wide-rv64imacb` or
`simple-rv2wide-rv64imacb` through the existing [simulation harness](../../sims/README.md):

```sh
SOC=mini-rv2wide-rv64imacb moon run rhodium:local-simulator
SOC=simple-rv2wide-rv64imacb moon run rhodium:sim-isa-smoke-test
```

Both use the exact lean RV64IMACB preset, M/S/U, and Sv39. Mini has 32-set,
direct-mapped L1s; Simple has 64-set, four-way L1s. Both retain the three-stage
feed-forward multiplier. `SuperscalarPipelineConfig` owns this architectural projection and
private-cache geometry; each named hart starts once at the platform reset vector
after reset. The shared SoC BootROM performs normal FESVR entry publication and
ACLINT release. The corresponding `mini-rv2wide-rv64imafdcb` and
`simple-rv2wide-rv64imafdcb` selections add F/D and compressed FP loads/stores.
`mini-rv2wide-rv32int` and `simple-rv2wide-rv32int` select the existing RV32
integer preset with Bare translation, Zve32x, VLEN64, Zvbb, and Zvkt. They use
the same shape/ISA-selected software policy as the other core implementations.
The corresponding `rv32max` selections add scalar F, compressed FP loads/stores,
and Zve32f with 32-bit FPRs, keeping VLEN64 and the same integer/system features.
The `mini-rv2wide-rv64max` and `simple-rv2wide-rv64max` selections enable the
maximal RV64 preset: F/D, full V with VLEN128, Zfh/Zvfh, Zvbb/Zvkt, and the
preset's scalar and supervisor extensions with Sv39.
The corresponding `mini-rv2wide-rva23` and `simple-rv2wide-rva23` selections
add H/Sha and the guest-supervisor guarantees to that same architecture.
All four RV64 presets also have `tiled4core-rv2wide-<isa>` and
`tiled8core-rv2wide-<isa>` selections; TiledSoC requires RV64 for every core
implementation. Both sizes use 64-set direct-mapped L1s, four shared LLC slices,
and the ordinary coherent CHI mesh. Their RVA23 CI lanes run the same platform
and ISA smoke as RV5Stage: four-core runs litmus smoke, while eight-core runs
the eight-hart benchmarks.

## Entry point

```rhdl
import:
  lib("cores/superscalar/core.rhdl") open
  lib("cores/superscalar/bundles.rhdl") open
  lib("cores/rv2wide/issue.rhdl").RV2WideIssue
  lib("riscv/isa/xlen.rhm").XLen

inst core(SuperscalarCore(~issue: RV2WideIssue(XLen.X64)))
```

Select `SuperscalarPipelineConfig(~xlen: XLen.X32)` for scalar RV32 with Bare translation.
The default remains RV64/Sv39; `~mmu_type: RiscvMmuType.Bare` also selects
Bare-only RV64. RV32 excludes H and pointer masking; add
`~floating_point: FloatingPointProfile.F` for scalar F. Translation
extensions require Sv39. Add `~vector: VectorProfile.Zve32x,
~vector_length: 64` for integer vectors; SoC preset selection remains separate.

Pipeline and retirement payload constructors take `xlen`; architectural PCs,
GPRs, arithmetic, and scalar memory beats use that width. Fetch blocks and the
boot-address input remain 64 bits; CHI flit widths are also independent of XLEN.
RV32 uses the low 32 boot-address bits. Bare mode has no TLB or walker: PMA
permissions, ordered IO, and independently checked misaligned fragments remain
active. CSR `satp` reads zero and ignores mode writes in this specialization.

The standalone `SuperscalarMemoryPorts` uses equal round-robin service for
accepted scalar and vector memory requests by default. Pass
`~request_weights: [2, 1]` for two scalar beats per vector beat under
continuous contention. This does not affect fixed-cycle lookup priority,
split-transaction ownership, or the default core configuration.

The core-facing `SuperscalarMemory(xlen, Context)` carries `GuestMemoryReq(PhysicalMemoryReq(xlen, Context))`.
Its `memory` field holds the native access with an XLEN virtual address, and
`translation` carries guest access intent. Both translation specializations produce
`PhysicalDataReq(xlen, Context, 64)` for the physical router. Its `memory` field
carries the 64-bit physical address, XLEN data, byte enables, and return context.
Its `pbmt` field qualifies the physical access. Translation preserves access
size, store byte placement, and response ordering.

For the fetching core with both shared caches, import
`cores/superscalar/superscalar.rhdl` and `cores/common/cache/config.rhm`, then instantiate
`Superscalar(CacheConfig(64, 2), ~chi: config, ~issue: RV2WideIssue(XLen.X64))`.
The supplied issue circuit must match the selected profile's XLEN. Optional `~instruction_cache`
selects different L1I geometry; otherwise both use the supplied geometry.
`SuperscalarPipelineConfig(~btb_entries: 32, ~ras_entries: 6, ~bht: #true)` selects predictor
capacities and enables three 4,096-counter tournament tables. BTB capacity must
be positive. Set `~ras_entries: 0` to omit the RAS or `~bht: #false` to use
BTB-local direction counters without the tournament tables.
`Superscalar` and `SuperscalarFrontend` accept `~l1_btb: #true` to add a
[512-entry backing BTB](../common/bpred/README.md#second-level-target-buffer).
This defaults to `#false` regardless of issue width. RV3Wide enables it;
RV2Wide keeps the default.
Connect separate `instruction_chi` RN-I, `data_chi` RN-F, and `uncached_chi` RN-I
endpoints with distinct `instruction_node_id`, `data_node_id`, and
`uncached_node_id` inputs. Pulse
`start: Valid(Bits(64))` with the initial physical PC after reset. `halted`
is initially true and clears at start; starting again requires reset. Connect
architectural `interrupts: RiscvInterrupts()`, `hart_id`, and `time_counter` inputs.
`sleeping` reports WFI or reservation wait, not permission to start again. A reset must reset
the external memory-service epoch too.

Retirement, completion, redirect, and issue-count outputs remain observable.
Branch prediction corrections, memory replays, traps, and privilege returns redirect fetch
internally. Software programs mtvec/stvec and supplies its trap handler.
`cores/superscalar/memory/attachment.rhdl` owns the standalone `SuperscalarL1D` adapter.

When using `SuperscalarCore` directly, provide
`instructions: Decoupled(SuperscalarPacket(xlen, hypervisor, issue_width))`,
using the fixed [compact-PC contract](../common/README.md#compact-pc-storage). The supplied issue module sets the width. Each packet has a nonzero
`count` and that many oldest-first entries. `SuperscalarInstruction` is the
canonical compact record used by assembly, the issue window and observations:
a `CompactPc`, canonical 32-bit instruction, raw low parcel, successor-step
tag, normal/fault union, RAS metadata and a direction checkpoint.

Construct `SuperscalarInstruction(xlen, hypervisor)` with named fields. Capture
the starting PC with `CompactPc.capture`, use `encode_pc_step` for a successor of
PC+2 or PC+4 modulo XLEN, and set `outcome` with
`SuperscalarInstructionOutcome.select`. Pass the original full PC to the
selector so it can distinguish a sequential boundary fault before truncation.
Successful PCs must fit the fixed RV32/Sv39 domain before capture;
sequential-boundary faults use one bit to select zero extension instead of sign
extension. The boundary field is present for both XLENs and is always false for RV32.
Arbitrary invalid redirects are rejected in the backend, preserving
the originating instruction's retirement and the target's precise trap PC. Predictions
cannot be active on faults. Destinations are normalized speculative addresses,
not architectural targets. Executable Bare regions must fit below `2^38` for RV64 or `2^32` for RV32.
Successful guest-Bare translations outside the PC domain fault before fetching;
data-only physical regions remain independent.

Consumers use `.address()`, `.raw()`, `.successor()`, `.fetch_fault()`,
`.predicted()`, and `.target()` without expanding a second instruction type.
`.prediction_value()` formats the shared predictor protocol where needed.
The raw upper half comes from the canonical word for a 32-bit encoding and
is zero for a compressed encoding. An inactive prediction's target is zero.
Direction checkpoints retain row, recovery history and chooser observations;
training derives the parcel/base indices from the owning PC.
Clear `fault.valid` and `compressed_illegal` for successful fetches;
instruction bits are ignored for fetch faults. For a present fault, set
`fault.cause` directly to the shared `ExceptionCause` member:
`InstructionAddressMisaligned`, `InstructionAccessFault`, `InstructionPageFault`,
or (with H) `InstructionGuestPageFault`. Cause zero is a valid misalignment
exception, not an absence marker. Retained tagged-union payloads use the
`Fault` tag for presence instead of storing a second valid bit.
Set `fault.continuation` only when the second 16-bit parcel failed.
`fault.address(pc)` then yields `pc + 2` modulo XLEN; for a first-parcel fault
it yields `pc`. For example, an instruction at `0xffe` that faults fetching
its second half reports `0x1000`, not `0xffe`. The `guest` field exists only with
H and preserves guest provenance. Absent fetch faults are reported as all zero
on the core's MEM observation and retirement ports, regardless of the input's
invalid payload.
Each entry also supplies `prediction: BranchPrediction(xlen)` and
`speculated_ras_action: RasAction`. A nonpredicting packet source clears
`prediction.valid`, uses `RasAction.None`, and zeroes `direction: TournamentPrediction(10)`.
Predicting sources retain the saved direction index and pre-instruction history
even for not-taken conditional branches. For valid direction metadata, the low
two `index` bits must equal `pc[1..3]`, and `base_index` must equal `pc[1..13]`;
inconsistent indices are rejected at admission. Invalid training indices are
unspecified, but histories and all prediction flags remain intact. Prediction metadata belongs to
the instruction, not its packet position, and remains attached after compaction.
The eight-entry instruction buffer retains
unconsumed instructions and coalesces adjacent packets after partial issue.
The integrated fetch assembler can form a two-instruction packet across adjacent 8-byte
blocks, including a 32-bit instruction spanning their boundary. If only one
complete instruction is available, it emits that instruction without waiting
for the next block. Predicted-taken cuts and the single-RAS-action restriction
still delimit packets; cross-block assembly does not waive execution hazards.
The source must follow redirects and supply instructions in program order;
the standalone slice does not fetch instructions itself. `fetch_discard: Pulse()`
immediately cancels younger fetch work, even while a fault is waiting for older
memory work to drain. Stop fetching on that pulse until a redirect or explicit
restart supplies the next PC. Every redirect accompanies discard: a valid
target restarts on that edge, while a rejected target never starts a fetch.
Connect `instruction_invalidate: Pulse()` to instruction-cache invalidation;
it accompanies the successful WB FENCE.I successor redirect and is distinct
from a speculative fetch flush.
The standalone core exports successfully retired `branch_update` records,
`predictor_restore` recovery pulses, and `predictor_clear` context-invalidation
pulses for a connected predictor; `Superscalar` connects these internally.

### Standalone frontend group width

`SuperscalarFrontend`, `SuperscalarInstructionAssembler`, and
`SuperscalarIssueWindow` accept `~group_width: 2` (the default) or
`~group_width: 3`. Connect components with matching group and address widths; their packet type is
`SuperscalarPacket(xlen, hypervisor, group_width)`. For example:

```rhdl
inst assembler(SuperscalarInstructionAssembler(profile, ~group_width: 3))
inst window(SuperscalarIssueWindow(profile.xlen, ~hypervisor: profile.hypervisor, ~group_width: 3))
assembler.instructions |> window.ingress
```

The width counts instructions, not fetch bytes. The assembler scans two adjacent
eight-byte blocks and offers up to that many complete mixed 16/32-bit instructions.
It emits a shorter prefix rather than waiting for an unavailable continuation.
A fetch fault or taken prediction ends the packet after its owning instruction;
a second RAS action starts a later packet. Prediction repair and RAS updates occur
only when the packet transfers. The existing three-block storage and credits are
independent of group width.

The issue window still stores eight compact entries. It exposes up to
`group_width` oldest candidates. Drive `admitted` with the contiguous prefix
of lanes that issue (none through `head.count`); the window coalesces the
surviving suffix with later packets. Ingress readiness
reserves space for a full group after same-cycle consumption, independently of
the offered count. Clear suppresses admission/candidates and discards retained
entries. These standalone options do not enable three-wide execution in either
named core; retirement-history inputs cover the first two branch-capable lanes.

### Bounded scalar read-path borrowing

[`read-operands.rhdl`](read-operands.rhdl) supplies combinational read routing
for two or three candidate instructions with four RF/forwarding paths. Using
one-based lane numbering:

| Physical path | Normal owner | Borrower when unused |
|---|---|---|
| 0 | Lane 1 rs1 | None |
| 1 | Lane 1 rs2 | Lane 3 rs2, or its only unmatched rs1 |
| 2 | Lane 2 rs1 | None |
| 3 | Lane 2 rs2 | Lane 3 rs1, or its only unmatched rs2 |

`superscalar_read_routing(group_width, requests)` selects addresses from decoded
`SuperscalarReadRequest()` validity, source-use bits, and register numbers.
Unused operands and x0 release their path; an operand supplied by forwarding
still occupies it. Lane 3 first shares any active older path reading the same
register (lowest path number wins). Equal lane-3 sources also share one path.
An unmatched source prefers its original donor, then falls back to the other
free rs2 path when it is the only remaining distinct demand. Two unmatched
sources retain their fixed assignment. Paths 0 and 2 are never reassigned,
but their values and readiness can be shared. Sharing a register read does not
waive a dependency on an older instruction's destination. Allocation does not depend on
forwarding readiness: a blocked preferred path does not trigger fallback.
Denied read allocation reports a structural hazard; unavailable data on an
allocated path reports a data hazard.

Before decode, full-XLEN moves normalize internally to `ADDI rd, source, 0`.
This includes expanded `C.MV` and either zero-source `ADD` spelling, keeping
their only read on rs1 and freeing the rs2 donor. `ADDW` and `ADDIW` retain
their sign-extension semantics and are not normalized. Writes to x0 also remain
unchanged, preserving architectural hints such as NTL. Raw fetched encodings,
instruction length, PCs, tracing, and trap instruction values remain unchanged.

`superscalar_issue_reads` adds same-group move-source forwarding over this bounded
allocation. A younger consumer, including lane 3, may select the older move's
already-resolved physical path instead of its normal path. Full-XLEN `ADDI` with
zero immediate and `ADD` with either source x0 qualify, including expanded `C.MV`;
word operations do not. Move chains preserve the original captured value even
when another instruction overwrites its source register. The nearest writer to
the copied destination wins, and an unavailable source still blocks issue.
No extra RF ports or independent forwarding comparators are introduced. Moves
retain their own retirement and ordinary write-port requirements.

Use the four selected addresses for both RF reads and forwarding comparisons,
then pass the four resolved `SuperscalarOperand(xlen)` values to
`superscalar_prepare_operands` in the datapath. Issue receives only their
`blocked` flags through `read_blocked`.
A needed operand without an allocated path reports
`blocked`; unused/x0 operands report ready zero. Forwarding selects the youngest
matching older producer, including blocking on an unavailable or replaying
producer instead of exposing an older value.

The integrated backend supplies two or three active candidates. These helpers do
not independently grant issue: the issue module below combines their constraints
with dependencies and all other resources. Both keep four read paths; each lane has its own write port.

### Unified issue decision

[`RV2WideIssue(xlen)`](../rv2wide/issue.rhdl) takes two decoded candidates;
[`RV3WideIssue(xlen)`](../rv3wide/issue.rhdl) takes three. They share the
[issue contract and dependency helpers](issue.rhdl), not a width-switched
admission circuit. Each combines candidates with external scoreboard/service
readiness and returns one largest legal oldest-first prefix: `decision.count`, its per-lane
admission mask and stall reasons. Each lane has a fixed write port, so issue needs no write-port allocator.
There are no independent per-lane grants that can bypass a blocked predecessor.
The separate `instructions` output carries unchanged instruction bits, decoded
controls, and RR/EX/MEM mux selectors. No register values, selected operands,
constants, or composed-immediate values cross the issue boundary. The admission
mask qualifies which records are captured.

The current combinational path is:

```text
decoded candidates + service state --> Issue --> decision / bookings
                                        |
                        reads / instructions + mux controls
                                        |
                                  RR datapath --> EX/MEM
                                        |
                                  read_blocked --> Issue
```

Read ownership depends on candidate source demand, never the final issue count.
The module combines that readiness with same-group RAW/WAW checks, the existing
first-pair operand rewrites, shared scalar/FP/vector resource limits, ordered
memory, serialization, PAUSE, and PC-region constraints. A third candidate can
consume older move sources. Its zero-offset scalar load/store can also use lane
2's ALU result directly as the address, just as lane 2 can use lane 1's result.
This route needs no address read port and bypasses the consumer's address adder;
unrelated operands still require their allocated paths. RV3Wide can also
schedule [one dependent integer operation](../rv3wide/README.md) on a shared
MEM ALU using registered EX results. Neither core chains two ALUs within EX.

Every admitted lane can own the existing shared memory, FP, vector, or integer
arithmetic service. Service bandwidth is unchanged; issue prevents conflicting
owners in one group. WB permits side effects only after the entire older prefix
succeeds. Branch resolution and age-ordered predictor training cover every lane.

Issue selects the constant/register/PC mux routes and immediate-composition
enable. The RR datapath extracts constants, adds immediates, and selects
operands according to those controls, without recognizing pairs or deciding
eligibility. EX/MEM apply only local mux controls for the later
ALU result, store data, vector scalar, and branch operands. The signed composed
immediate retains 33 bits on RV64 and wraps at 32 bits on RV32. Both instructions
keep independent execution and retirement records.

Each lane writes through its own fixed port: RV2Wide has two and RV3Wide has
three. Three independent writers can issue together when their read paths and
other resources permit. At WB, the youngest actual successful write to a shared
destination wins, without merging retirement records. A faulting, replaying,
deferred, or retained younger load does not suppress an older write.

Delayed load, integer arithmetic, late FP-to-GPR, and vector scalar returns share
the last physical port. The completion calendar reserves that lane ahead of the
write edge, leaving the older prefix available: one lane on RV2Wide and two on
RV3Wide. The booking conservatively excludes the last lane even for nonwriters.
Scoreboarding still orders later writes against accepted deferred owners.

The named hart/factory supplies its issue module through `~issue`; shared
pipeline configuration remains parameter data, not an implementation selector.
RV3Wide supplies three real candidates and carries each admitted instruction
through RR/EX/MEM/WB. No write-port routing metadata advances with the group.

## Floating point

Select `SuperscalarPipelineConfig(~floating_point: FloatingPointProfile.D)` for RV64D,
or `SuperscalarPipelineConfig(~xlen: XLen.X32, ~floating_point: FloatingPointProfile.F)`
for RV32F; the default remains integer-only. RV64D implies F. Architectural
FPR width is 32 bits for RV32F and 64 bits for RV64D. Controls, decode, the three-read/two-write
FPR file, numerical execution, boxing, and flag behavior come from
[`cores/common/fp/`](../common/fp/README.md).

Add Zfa 1.0 with
`SuperscalarPipelineConfig(~floating_point: FloatingPointProfile.D, ~zfa: #true)`.
Zfa requires FP and defaults to disabled; the existing lean SoC presets are
unchanged. The ISA/hart description and UDB projection publish Zfa only when
selected. It reuses the existing FP execution and writeback paths for single-
and double-precision immediates, rounding, min/max, quiet comparisons, and
double-to-word modulo conversion.

Select `~half_precision: HalfPrecisionProfile.Zfhmin` or
`HalfPrecisionProfile.Zfh` on the same D-enabled configuration to add half
precision; the default is `None`. Zfhmin provides FLH/FSH, bit moves, and
single/double conversions. Zfh additionally provides half arithmetic, fused
operations, comparisons, classification, and integer conversions. With Zfa,
full Zfh also enables its half-precision operations. Half values are NaN-boxed
in the existing 64-bit FPRs; loads/stores retain their natural two-byte width,
including through split accesses. ISA and UDB declarations follow the selected
subset. These options do not change the lean SoC presets.

One FP instruction can issue from either age slot alongside an independent
integer instruction. RR snapshots all three FPR operands and checks separate
GPR/FPR dependencies. Fixed operations launch in EX; WB authorizes their
architectural result. Squashed arithmetic drains without writing a register,
setting flags, or dirtying FS. Divide/sqrt launches only at WB. A variable FP
operation does not pair with a memory or integer multiply/divide operation;
independent ordinary integer work can still pair.

`SuperscalarCore(~fp_timing: FpExecutionTiming(...))` uses the execution service's
declared latencies, floored to the two-cycle EX-to-WB distance. It does not assume
all FP returns take two cycles. RR reserves a fixed return slot before launch.
An FP-to-GPR result at its own WB uses that instruction's ordinary write port;
a later result reserves the last slot's GPR write edge and forwards directly
to RR. The earlier lanes retain their independent write ports. Unpredictable integer returns retain
their existing completion pipeline.

FPR arithmetic and loads use separate write ports with same-cycle forwarding.
FP loads/stores reuse the scalar cache, translation, and split-access paths.
Accepted load/divide owners survive flushes; precise trap/interrupt entry and
serializing CSR operations drain older FP effects. FPR writes and completed
exception flags update the shared FS/fflags/frm state, never speculative launch.

## Cache-block zero

Select `SuperscalarPipelineConfig(~zicboz: #true)` to implement and advertise Zicboz 1.0;
it defaults to disabled and does not change the lean SoC presets. `CBO.ZERO`
zeros the 64-byte block containing rs1, which need not be aligned. The shared
CSR bank enforces `menvcfg.CBZE` and `senvcfg.CBZE` using execution privilege;
translation uses the effective data privilege, including MPRV.

Only WB authorizes a mutation. Older memory drains before issue, and younger
memory cannot retire until the accepted zero completes. Independent integer
work can continue. Accepted ownership survives branch recovery and replay;
traps and interrupts drain it. No GPR is written.

The complete aligned block must lie in one writable physical region with
`cache_block_zero` enabled. Atomic permission is not required. Cacheable memory
uses the shared L1D hit/refill zero path; noncacheable memory uses the ordered
CHI service's eight writes. Translation and physical permission failures report
the original rs1 virtual address, not the aligned block base. The operation is
not guaranteed atomic across the block. Zicbom is selected independently.

## Cache-block maintenance

Select `SuperscalarPipelineConfig(~zicbom: #true)` for Zicbom 1.0; it defaults to disabled
and leaves the lean SoC presets unchanged. `CBO.CLEAN`, `CBO.FLUSH`, and
`CBO.INVAL` operate on the 64-byte block containing rs1, without an alignment
requirement or a GPR result. The shared CSR bank enforces CBCFE/CBIE using
execution privilege, including CBIE's invalidate-to-flush conversion.

WB retains the instruction, squashes younger work, drains older accepted work,
and authorizes maintenance exactly once. Acceptance is not retirement: the
instruction retires after its response and refetches its successor. Interrupts
wait for this owner; admission faults report the original virtual operand.
Pipeline registers remain feed-forward.

Translation requires read or write permission (including MXR), not dirty-page
permission. The complete block must be mapped and readable or writable;
atomic and block-zero PMA capabilities are irrelevant. Coherent memory uses
the shared L1D/CHI maintenance engine with requester snooping. CLEAN publishes
dirty bytes and may evict the cleaned copy; FLUSH invalidates after publishing
them. INVAL uses the permitted stronger flush behavior. Statically uncached
regions complete locally after drain without synthetic device reads or writes.
The external Home must implement
CHI maintenance over its coherent domain, including this requester.

## Cache prefetch

Select `SuperscalarPipelineConfig(~zicbop: #true)` to implement and advertise Zicbop 1.0;
it defaults to disabled and leaves the lean SoC presets unchanged.
`PREFETCH.I`, `PREFETCH.R`, and `PREFETCH.W` use rs1 plus their signed immediate
to hint the containing 64-byte block. They write no register, never fault, and
never wait for translation or cache completion. Hints may retire in either
slot; if two retire together, only the older hint is attempted.

The implemented path is:

```text
successful WB retirement -> best-effort selection -> registered TLB probe
  -> physical-region check -> registered hint -> shared L1I or L1D prefetch
```

Only existing translations (or bare addresses) are used: hints never allocate
page walks or update PTE accessed/dirty bits. Translation-context changes and
SFENCE.VMA discard staged hints. The full block must be cacheable, idempotent,
non-device memory with the requested physical execute/read/write permission.
Unmapped addresses, failed probes, and busy cache paths drop the hint without
replay. Demand traffic takes priority; MEM vector certification may also drop a
data hint using its probe port. Accepted instruction hints fetch into
L1I; read and write hints use the shared L1D's read or unique-ownership refill.
No architectural load/store request or delayed completion is created.

## Supervisor and hypervisor options

The following `SuperscalarPipelineConfig` options default to disabled and do not change
the existing lean SoC presets:

| Option | Architectural behavior |
|---|---|
| `~ssnpm: #true` | U-mode pointer masking with PMLEN 0, 7, or 16; applies to explicit scalar/FP data, atomics, CMOs, and prefetch addresses, not fetches or PTE reads |
| `~supm: #true` | Publishes user pointer-masking support; requires Ssnpm |
| `~sscofpmf: #true` | Counter 3 counts cycles or retired instructions, including two in one cycle; privilege filtering, overflow state, and LCOF interrupt use the shared CSR bank |
| `~smstateen: #true` | Smstateen/Ssstateen CSR access gates, including lower-mode environment configuration |
| `~hypervisor: #true` | H: VS/VU execution, Sv39/Sv39x4 two-stage translation, virtual interrupts, guest CSRs, HLV/HLVX/HSV, and HFENCE |

Selecting both hypervisor and state-enable support publishes Sha and the
shared bank's guest supervisor guarantees. The Mini/Simple/Tiled `rva23` presets
combine these with full V, half-precision FP, and the maximal scalar and
supervisor configuration; `rv64max` retains the same features except H/Sha.

HLVX uses execute permission at both translation stages while retaining load
fault classification, and bypasses pointer masking. With H and Svinval enabled,
HINVAL.VVMA/GVMA use the same serialized full-invalidation boundary as HFENCE.
With H and Sstc, the shared bank also supplies virtual-supervisor timer state.

Guest provenance accompanies fetch, MEM, admission, and split-access faults
until WB, including faults on implicit VS PTE reads. An older successful slot
retires before a younger fault; accepted deferred work drains before trap entry.
Page-table response ownership survives translation cancellation.

Standalone compositions instantiate `SuperscalarMemoryAdapter(specialization)`
with `SuperscalarIdentitySpecialization(xlen, config)` or
`SuperscalarSv39Specialization(config, svnapot, hypervisor)`. The specialization
supplies architectural XLEN for the adapter's interfaces and the physical map for
all adapter permission checks. Identity supports RV32/RV64; Sv39 uses RV64.
Connect the core's `translation_state` to the adapter's `state` and its `split_guest_access` to the
matching input; the latter remains the retained split owner's access mode through
completion. The composed `Superscalar` selects the specialization from its profile
and connects these automatically.
The state uses shared `RiscvTranslationState(xlen)` from `cores/common/mmu/context.rhdl`;
its registered context-change pulse discards staged hints in either resolver.

## Supervisor timer

Select `SuperscalarPipelineConfig(~sstc: #true)` to implement and advertise Sstc 1.0.
The default is disabled; existing SoC presets are unchanged. The shared CSR
bank supplies the 64-bit `stimecmp` register and compares it against the core's
existing `time_counter` input. No additional timer device or interrupt input is
required.

M-mode can always program `stimecmp`. S-mode access requires both
`menvcfg.STCE` and `mcounteren.TM`; U-mode access remains illegal. With STCE set,
STIP reflects unsigned `time_counter >= stimecmp`, and software cannot clear it
by writing `sip`/`mip`. Moving the deadline into the future clears the pending
condition. Clearing STCE restores the legacy supervisor-timer pending path.

Ordinary interrupt enables and delegation govern delivery. WFI can wake on a
locally enabled timer even when global interrupt delivery is disabled. When
delivery is enabled, Superscalar traps at a precise instruction boundary after
accepted deferred work drains. Timer expiry never discards an accepted load or
partially retires a two-instruction group. Selecting H also exposes the shared
bank's virtual-supervisor timer and its H/VS enable/delegation controls.

## Pause hint

Select `SuperscalarPipelineConfig(~zihintpause: #true)` to implement and advertise
Zihintpause 2.0. It defaults to disabled and leaves the lean SoC presets unchanged.
The exact `PAUSE` encoding is treated as a hint rather than a full FENCE.
It writes no architectural state and imposes no memory ordering or prior-work
drain: an older accepted load may complete while the hint executes.

A PAUSE can pair with an older instruction, but younger instructions stop
issuing until it retires and a 16-cycle cooldown ends. Buffered instructions
are preserved; the hint neither flushes fetch nor enters WFI/WRS sleep.
Interrupts and redirects can end the cooldown early, and a killed hint never
starts one. Accepted memory and arithmetic completions remain live throughout.

## Non-temporal locality hints

Select `SuperscalarPipelineConfig(~zihintntl: #true)` to implement and advertise Zihintntl
1.0. It defaults to disabled. NTL.P1, NTL.PALL, NTL.S1, and NTL.ALL, including
their compressed aliases, apply to the immediately following instruction, not
the next memory instruction. Consecutive hints replace one another. Hints do
not serialize issue or require prior memory work to drain.

Ordinary integer and FP loads/stores carry the selector at WB, including a
younger target retiring alongside its hint. Replay preserves it for the same
target; split accesses retain it across their fragments. A successful non-memory
target consumes it, and trap or interrupt entry clears it.

The shared L1D currently treats all four non-default selectors alike: an ordinary
load miss returns data without installing the line. Hits, stores, atomics, and
cache-management operations retain their existing behavior. Translation,
permissions, ordering, and coherence are unchanged; no lower-level cache policy
is promised. See the [shared L1D contract](../common/cache/l1d/README.md).

## Instruction fetch

Superscalar requires C and optionally adds Zcb and Zcmop using the shared compressed
instruction catalog:

```rhdl
SuperscalarPipelineConfig(~compressed: compressed_extensions(CompressedExtension.C, CompressedExtension.Zcb, CompressedExtension.Zcmop))
```

Import `compressed_extensions` and `CompressedExtension` from `riscv/isa/c.rhm`.
The default remains C only. Zcb supplies compact byte/halfword memory operations,
integer extensions/inversion, and multiplication using the existing scalar
execution paths. Zcmop's eight C.MOP encodings retire as operand-free no-ops,
without modifying their encoded register. Unselected encodings trap as illegal
instructions with the original 16-bit encoding. ISA/UDB and CSR configuration
use the same selection as the frontend. With D enabled, C also includes its
compressed double-precision loads/stores. The lean SoC presets are unchanged.

The current frontend/caches implement this pipeline:

```text
IF1: PC / L1I array admission -> IF2: ITLB / physical permission / tag resolution
  -> ID: 64-bit result / ordered packet assembly -> issue window -> RR -> EX -> MEM -> WB
```

Each aligned eight-byte block supplies two to four mixed 16/32-bit instructions,
low address first. Restart may select any halfword. The shared compressed expander
supplies canonical instructions to the ordinary composed decoder, while original
bits and sequential PCs remain attached through retirement. Delayed completion
retains the original PC and raw encoding, not the entire fetch record.
An instruction may cross a block, cache line, or page; each block is independently
translated and checked. The assembler retains a lone unfinished halfword until
the following block arrives, including across a fetch replay.

Consecutive hits can sustain two instructions per cycle. Three Flow-owned block
slots reserve space for in-flight SRAM reads and excess compressed instructions.
Empty-buffer bypass avoids adding a hit-path stage. The assembler sends up to two
instructions per cycle to the existing eight-entry issue window; downstream stalls
retain both blocks and parcel position. Admission uses registered block credits,
not the current issue decision. The execution slice still exposes
`instruction_capacity: Bits(4)` for direct packet producers.
Compact block storage preserves exact faulting PCs, continuation fault addresses,
and the predicted target actually followed. Faulting blocks ignore speculative predictions;
live bypass and retained delivery use the same normalized metadata.
Block producers identify a valid prediction by an aligned halfword in the current
block or the final halfword of the preceding block (a straddling instruction).
The assembler retains this relative ownership without another full-width PC.
Each failed fetch reports its own requested PC as its fault address. Assembly
preserves that address when a continuation fault belongs to an earlier instruction.
Valid direction metadata uses PC-derived bimodal/chooser indices and parcel bits;
the four current-block predictions share the lookup row supplied by parcel zero.
The preceding prefix has its own lookup row. A block's recovery history starts
before that prefix; each valid conditional appends its predicted outcome before
the next parcel. Every instruction sees the same pre-instruction history and
chooser observations whether bypassed or buffered, including nonbranches.
Inconsistent histories, invalid producer addresses, and incorrect indices on valid
predictions are rejected; indices on invalid predictions are unspecified.
Integrated predictions sign-extend destinations from the fixed RV32/Sv39 PC
width. Unrepresentable targets may
alias; execution still resolves against the exact architectural target and
squashes wrong-path instructions. Architectural recovery and faults remain full-width.

L1I misses restart the failed fetch attempt and discard younger attempts,
preserving older buffered instructions. A MEM prediction correction or WB redirect clears speculative fetch
and issue storage, but accepted CHI refills continue draining. Wrong-path
errors cannot become architectural faults. A failed block produces one fault
token at the first requested instruction PC, not an illegal instruction derived
from undefined data. For a straddling instruction, its original PC identifies the
faulting instruction and the continuation address identifies the faulting portion.
WB preserves age ordering and drains older accepted data
transactions before reporting the fault.

Translation, physical permission, and address-width checks happen before cache resolution.
Only executable, instruction-cacheable, idempotent memory is fetched: coherent
RAM uses `ReadOnce`, immutable ROM uses `ReadNoSnp`. Other regions report an
instruction access fault without CHI traffic. Odd starts report instruction-address-
misaligned faults.

## Branch prediction

The default frontend uses the shared 32-entry L0 BTB, a six-entry RAS, and a bimodal/gshare
tournament predictor. BTB source admission uses the fixed successful-PC
bound: out-of-range lookups miss, and source writes or invalidations never
alias an in-range entry. Architectural fetch and fault addresses remain exact.
S1 reads the PC-indexed bimodal table alongside the BTB
and selects the earliest predicted-taken
instruction at or after the cursor. Its combinational result selects the next
S0 cache request in that same cycle, without an intervening PC register. A 32-bit
instruction at byte six requests its continuation block before the target.
The retained prefix preserves the exact successful PC and accepts a saved target
only when its prediction names that uncompressed prefix. A mismatched continuation
address cannot reuse the prefix merely because its low address bits match.

S1 hashes `PC[12:3] XOR history[9:0]` and registers that row and the observed
bimodal bits with the lookup. The bimodal and chooser rows use `PC[12:3]`.
Fresh S2 cache data is predecoded at real instruction boundaries, independently
of assembly backpressure. The branch PC's bits 2:1 select one of four counters
in that row. S2 reads gshare and the PC-indexed chooser, selecting either the
captured S1 bimodal bit or the gshare bit. All branches in a block
share the saved S1 hash, a block-based gshare approximation. S2 appends their
predicted outcomes in address order, stopping at the first predicted-taken
control transfer. Only conditional branches enter global history.

S2 conditional directions override provisional BTB decisions, including
not-taken corrections and taken predictions on BTB misses. Targets come from
instruction immediates. Corrections select a replacement S0 cursor in that
cycle and cancel younger lookups while preserving the current block. The
replacement issues immediately when block credits and cache admission permit;
otherwise its cursor is retained until capacity returns. A byte-six branch waits for its upper parcel
but keeps its original row and bimodal bit; fetch replay preserves that prefix. Direction-only
overrides do not invalidate an otherwise valid BTB target.

Assembly checks actual boundaries, instruction length, and control-flow encoding.
It emits the prefix through the predicted branch and discards only its fall-through
suffix. At S2 assembly, JAL/C.J uses its encoded immediate target even without a
BTB entry. With the BHT disabled, predicted-taken conditional branches retain
the BTB's direction and use their encoded targets. A missing direct-jump prediction
or stale immediate target redirects on packet acceptance, selecting the corrected
target for the S0 request in that same cycle, ahead of the S1 prediction.
Cache backpressure can delay the actual lookup; the selected cursor is retained.
Buffered blocks undergo the same correction when their packet is accepted;
an incomplete straddling instruction waits for its continuation. RAS-backed
returns refresh the target from the live stack on packet acceptance, including
warm BTB hits whose lookup preceded an older call's stack update. A changed
return target uses the same redirect path without invalidating the BTB entry.
Stale instruction boundaries, lengths, and immediate targets invalidate the exact entry;
only direct-jump and return fallbacks discover entries. Local repair discards
younger fetch blocks, not instructions already accepted by the issue window.
General JALR targets still require BTB/RAS prediction or execution. Disabling the
BTB retains the existing no-direct-jump-fallback behavior.

MEM compares predicted and actual successors. Correct taken predictions retain
target-stream work, including a target instruction paired in the younger lane.
Wrong direction, wrong target, or unmatched RAS action recovers once at MEM;
older WB recovery has priority. Only successfully retiring branches generate
resolved predictor updates, separately from assembly discovery. A two-entry
ordered buffer accepts the retiring group's BTB/tournament training records and emits
one per cycle; RR projects queue occupancy through the in-flight retirement
groups, including one table write per cycle, before issuing.
BTB/tournament training may lag retirement. Both direction components train
using saved indices and current counters. The chooser trains only when the
instruction's saved component predictions disagreed, toward the correct one.
Committed conditional history appends both retirement
outcomes in age order immediately, and resolved RAS actions also apply at WB,
so recovery never waits for table training. Speculative redirects preserve
queued training; predictor invalidation discards it. Each instruction carries
its pre-instruction history checkpoint. MEM restores the correcting branch's checkpoint plus its
actual conditional outcome; older WB rejection restores before the rejected
instruction. Local assembly repairs retain only the accepted prefix's history.
Standalone integrations connect the core's serialized `branch_update` and
`direction_update: Valid(TournamentUpdate(10))`, immediate
`ras_resolution: Valid(RasResolution(XLen.X64))` and
`history_commit: Valid(SuperscalarHistoryCommit())`, and
`history_restore: Valid(Bits(10))` to the frontend, alongside predictor restore
and clear events. `prediction.valid` still means predicted-taken;
`direction.valid` means a conditional lookup exists, including predicted-not-taken.
Direction mismatches reconcile history even when target and fallthrough coincide.
The speculative stack changes once per accepted complete
call/return; two actions are emitted in separate packets. Recovery restores the
resolved stack and reconciles through the surviving branch's WB retirement.
Frontend start, instruction invalidation, and predictor context invalidation
clear the BTB, RAS, and history, not the learned direction counters.
With tournament prediction enabled, S1 uses bimodal bits instead of BTB-local
counters; `~bht: #false` restores local-counter BTB-only behavior. Each of the
three tables has 1,024 rows of four two-bit counters: 3 KiB of counter data and
no per-row validity. Only hardware reset starts their shared 1,024-cycle scrub.
Fetch continues with weakly not-taken direction counters and a strongly bimodal
chooser during warm-up; training offers in that interval are discarded. The
predictor has ten-bit speculative history and no
ASID tags. Its asynchronous tables are an
initial implementation, not a physical SRAM guarantee.

## Execution and ordering

Zicond's CZERO.EQZ/CZERO.NEZ use each slot's shared ALU and ordinary GPR
interlocks/forwarding; the condition observes the full XLEN-wide rs2. All 32 MOP.R
and eight MOP.RR encodings implement Zimop's zero-result behavior. Their encoded
source fields are ignored, but destination reservations and x0 rules still apply.
MOPs are ordinary dual-issue ALU work, not serializing system instructions.

Current implementation:

```text
instruction packets -> eight-entry buffer -> RR -> EX -> MEM -> WB
                                            ^     |      |     |
                                            +-----+------+-----+ forwarding
```

RR consumes zero, one, or two instructions. Two instructions may issue together
only if their starting virtual PCs are in the same aligned 4 KiB region or the
younger starts in its immediate successor, modulo XLEN. They need not be
consecutive. A backward or more distant region leaves the younger in the window,
even if it carries a fetch fault. These are virtual PC regions, independent of
physical mapping or translation permissions; fault and redirect rules still apply.
Independent ALU operations can issue and retire two per cycle.
Immediate-only integer producers such as LUI
and ADDI from x0 can supply either younger GPR source directly at RR. This
includes LUI+ADDI/ADDIW constant construction, binary ALU inputs, store data,
and scalar operands captured by FP/vector work. Both architectural instructions
remain distinct; normal resource, destination, and fault/replay checks still apply.

AUIPC can pair with a dependent ADDI, including an ADDI overwriting the same
destination. A full-width ADDI or AUIPC can also pair with a scalar load/store
using its destination as the base, with any decoded displacement. RR combines
the immediates and supplies the producer's original base or PC, so the two EX
additions execute independently. This covers stack adjustment followed by a
register save, as well as PC-relative data accesses. The folded sum preserves
signed carry and XLEN wrap; a nonconstant ADDIW producer cannot use this
composition because its intermediate word truncation must remain visible.

A slot-0 ordinary integer ALU producer can also pair with a slot-1 scalar
load/store using its result as the base with zero decoded displacement,
including FP memory operations and HLV/HLVX when enabled. EX sends the producer's
result directly to the lookup without a second dependent address addition or
an extra stage. Loads may overwrite the producer's destination; stores can
simultaneously consume its result as their integer data. Atomics do not use
address composition or EX address bypass, but may consume an early RR constant.
Deferred, FP, CSR, or control-transfer producers retain their ordinary interlocks.
Arbitrary nonconstant ALU producers still cannot supply a nonzero-offset address.

An older ordinary integer ALU producer can also pair with a younger integer
store consuming its result as store data. EX forwards the selected ALU result
before byte-lane shaping and retains it through WB authorization. The store
address uses its own valid route when dependent; positive, negative, and zero
store offsets are supported. Deferred producers and FP store data retain their
ordinary interlocks. Faults and replay preserve the successful older prefix
without authorizing a rejected younger store.

An older ordinary integer ALU producer can also pair with a younger conditional
branch consuming its result as either or both comparison operands. EX calculates
the target independently; MEM compares registered operands, substituting the
older lane's registered result. There is no dependent ALU-to-comparator path
in EX and no extra redirect cycle. Other comparison operands retain normal
interlocks. Load, M, FP, CSR, and control-transfer producers do not use this
bypass. Dependent JALR targets require an early constant or ordinary interlocking,
not an EX ALU-to-target bypass. Older faults and replay suppress the
younger branch's recovery, retirement, and predictor training.
Vector arithmetic also supports an older ALU-produced integer scalar operand;
see [vector execution](#vector-execution). Other same-group RAW dependencies split the pair.

Same-destination writes can pair when the older writer is guaranteed to use
normal WB, even if the younger writer completes later. An older memory, M, or late FP-to-GPR
writer can defer its result and still splits a same-destination pair. An
instruction that cannot pair stays at the head for the
next cycle. Each slot has a branch resolver, so two independent branches may
issue and retire together, including two predicted-not-taken branches. At most
one instruction with an actual or speculative RAS action may issue per cycle;
two such instructions split the pair. Ordinary dependency checks still apply,
and an older misprediction suppresses the younger instruction.
Pairing otherwise defaults to allowing independent work. A pair splits on an
unresolved GPR/FPR dependency, a resource conflict, return/training capacity, or
an ordering barrier—not because its instruction-class combination is absent
from a permitted list. Shared limits are one scalar WB service (memory, integer
M, or variable FP), one vector descriptor, one CSR command, one FP operand/control
read bundle, and one RAS action per group. Scalar and vector services may pair
in either age order. WB admits the older service before offering the younger:
older rejection suppresses the younger service, while younger rejection preserves
the accepted older instruction and replays only the suffix. A non-memory vector
instruction need only enter its descriptor queue, not finish execution.
Memory ordering and unresolved vector-memory authorization can still reject
the younger service at WB. An explicit bypass can waive only the dependency its
physical path supplies.
The shared `cores/common/alu.rhdl` and `cores/common/branch-resolver.rhdl` own execution.
Each slot uses one composed structured decoder, with the shared component
relations joined to Superscalar operand/writeback controls.

The complete B extension (Zba, Zbb, and Zbs) uses that same ALU and EX timing in
any integer lane. Independent B instructions can coissue, and their results forward
through the ordinary integer paths. Unary/immediate instructions do not create a
false dependency on their encoded subopcode or shift amount. `.UW` instructions
zero-extend rs1's low word before full-width arithmetic; word rotates and counts
have their own word-result semantics. There is no separate bit-manipulation unit
or additional execution stage. The CSR bank declares Zba/Zbb/Zbs and the MISA B bit.

EX, MEM, and WB use feed-forward Flow `ValidPipe` registers. Forwarding searches
all integer lanes, preferring the youngest older producer. A matching unavailable
result blocks instead of exposing stale register data. There are four GPR reads
and two GPR write ports. A shared scoreboard
reserves accepted slow-load and multiply/divide destinations at WB. RAW and WAW interlocks cover
all older pipeline lanes and outstanding destinations. Returned values forward
from completion arbitration through the reserved write edge. Independent work
continues while results are outstanding.
GPR storage is not reset; x0 reads as zero and ignores writes but does not suppress memory
accesses or their faults. Successful same-group writes to one register preserve
all retirement records, but only the youngest successful value updates the register file.
If the younger instruction faults, replays, or defers its write, the older write
still updates the register file. Outstanding older deferred writes remain WAW
interlocked until their RF write edge.

`retired[issue_width]: Valid(SuperscalarRetirement(xlen, hypervisor))` reports the successful ordered prefix
at WB, including PC, encoding, destination, write enable, and value. `issued`
and `retired_count` report counts from zero through the selected issue width for the current edge.
Outputs have no backpressure. `deferred` means a memory or multiply/divide operation was
accepted at WB and will finish later without retiring again. For a deferred GPR
result, `write` describes the eventual GPR write and retirement `data` is unspecified.
The unbackpressured `completed: Valid(SuperscalarCompletion(xlen))` reports `rd`,
`write`, and `data`. When `memory` is false it also supplies `identity.address()`
and `identity.raw_instruction`; a memory return names only its destination.
FP load results use the FP write port. Plain store ACKs do not appear on
`completed`. Non-writing data is unspecified.

## Multiply and divide

Vector subword multiplies use the dedicated packed pipeline described in
[shared vector execution](../common/vector/README.md#packed-integer-multiplication).
It supports packed low/high products, MAC, widening, and fractional rounding
without occupying the scalar multiplier. Full-width vector elements still
share the scalar multiplier; division remains shared at every element width.

RV32M and RV64M operations, including the RV64-only MULW, DIVW/DIVUW, and REMW/REMUW, use the
shared physical control relations. One M instruction may issue per group and
may pair with independent ALU or branch work. Memory and M instructions split
the group so WB allocates at most one deferred destination per cycle.

The three-stage shared multiplier launches from EX at one operation per cycle.
WB authorizes the surviving instruction and supplies the identity, destination,
and product selection for its write one cycle later. RR books the shared younger
GPR write port for EX+3, alongside fixed FP returns. The product writes and
forwards directly on that edge, without a result queue or deferred-return
pipeline. Conflicting fixed returns wait at issue,
before execution. Rejected owners leave a harmless unused booking; the physical
product continues without an architectural write. The iterative divider
accepts only at WB; a busy divider causes replay before acceptance. Word divide
operands are sign- or zero-extended independently of final word sign extension.

Only unpredictable load and divide completions use the round-robin Flow arbiter
and last-slot reservation pipeline; their admission waits for a cycle not
already booked by fixed multiply/FP work. Completion order may differ from
retirement order; each result carries its original instruction identity. The
scoreboard blocks reads until the result returns and younger writes until the
reserved last-port write. Independent instructions continue. Accepted work survives redirects, and precise
trap/interrupt entry drains all accepted results and completion-pipeline writes.
Division by zero and signed overflow return the architectural M results.

## Atomic memory operations

RV32A supplies LR.W, SC.W, and all nine W AMOs; RV64A additionally supplies
their D forms. Both use the shared
coherent L1D. The composed decoder selects cache ownership, AMO function, and
natural transfer width; there is no second atomic execution unit. LR and AMO
word results sign-extend their prior 32-bit value. SC returns zero on success
and one on failure. x0 suppresses only the GPR write, not an atomic effect or fault.

Atomics can occupy either issue slot and pair with independent integer work.
They drain older memory before issue, authorize only at WB, and prevent younger
memory retirement until their response is consumed. This conservative ordering
supports every aq/rl combination; independent integer instructions can continue.
Responses carry their accepted owner through memory and use the same scoreboard, completion arbiter, and
two GPR write ports as loads and M operations. Accepted owners survive redirects.

LR/SC reservation matching, invalidation by stores, AMOs, snoops, and replacement,
and unique ownership belong to the shared L1D. Atomics require naturally aligned
addresses in atomic-capable coherent cacheable RAM. LR requires read permission;
SC and AMO require write permission as well. Noncacheable/device accesses fault
without issuing CHI traffic. Misalignment and permission failures retain the
original VA and use the architectural load versus store/AMO exception classes.
The CSR bank publishes the A bit in MISA.

## Branch recovery

EX calculates branch targets; MEM compares operands and corrects mismatched
successors or RAS actions in that same cycle.
An older correction suppresses the younger slot; a younger correction preserves
the older peer. A correct taken prediction keeps the target-stream younger slot. Both the
branch and any older peer still retire at WB. MEM recovery clears younger EX,
RR, and fetch work, not older WB work or accepted memory transactions. WB faults
and replays take priority over simultaneous MEM recovery. An older same-group
memory operation can still fail authorization at WB on the following cycle;
that recovery overrides the earlier branch target and prevents branch retirement.
Every redirect rejects instruction admission on that edge. A not-taken branch
corrects a predicted-taken path to its sequential PC. A corrected branch does not
redirect again at WB.

## Pipelined memory and deferred completion

The integrating MMU uses separate ITLB and DTLB banks and one shared walker.
For data, EX launches the virtual page-offset SRAM lookup. MEM translates the
registered VA and combines its physical tag and permissions with the SRAM result;
translation never gates EX array admission. WB authorizes stores and slow
transactions. A speculative DTLB miss reports Slow without launching a walk;
its WB retry requests the translation. An older WB request takes priority over
a concurrent speculative MEM lookup, which replays.
`SuperscalarL1D` exposes `pipeline_lookup: Valid(CachePipelineReq(XLen.X64))`
for the early index and `pipeline: CachePipelineAccess(XLen.X64)` for next-cycle
physical resolution and following-cycle store authorization. The MMU provides
the fixed-latency `SuperscalarPipelineAccess` boundary used by the execution core.

The CSR bank supplies satp, current privilege, and mstatus (including MPRV,
SUM, and MXR). SFENCE.VMA serializes at WB, invalidates both banks, cancels stale
walk publication, and refetches younger instructions. It conservatively flushes
all entries even for address/ASID-selective encodings. Accepted PTE replies
continue draining across cancellation. Ordinary branch/fetch/WB replays do not
cancel walks; pending WB translations take priority over further fetch walks,
and a fetch walk never owns the physical data port for its entire lifetime.
Faults retain the original virtual address through retirement in either slot.
Sv39 uses software-managed A/D bits; absent A/D permission produces a page fault.

Select `SuperscalarPipelineConfig(~svnapot: #true)` to implement and advertise Svnapot 1.0;
it defaults to disabled. The shared walker accepts level-zero 64 KiB NAPOT
leaves, and both TLBs retain the full mapping with subpage offsets preserved.
Reserved NAPOT encodings fault. Permissions and software-managed A/D checks
remain unchanged; SFENCE.VMA invalidates the complete mapping in both banks.
No neighboring-PTE scan or new pipeline stage is introduced.

Select `SuperscalarPipelineConfig(~svinval: #true)` to implement and advertise Svinval 1.0;
it defaults to disabled. SINVAL.VMA conservatively invalidates both entire TLBs
and cancels stale walk publication, like SFENCE.VMA. SFENCE.W.INVAL and
SFENCE.INVAL.IR use the same drained, single-slot WB boundary without
invalidating translations. All three are illegal in U-mode; mstatus.TVM
additionally disallows SINVAL.VMA in S-mode, but not the ordering instructions.
This implementation does not pipeline invalidations or implement HINVAL forms.

Select `SuperscalarPipelineConfig(~svpbmt: #true)` to implement and advertise Svpbmt 1.0;
it defaults to disabled. The shared CSR bank supplies `menvcfg.PBMTE`, and a
change flushes translation state. Both TLBs retain the leaf's PMA/NC/IO selector.
NC and IO accesses bypass allocation; IO retains strong ordering. Physical
mapping, read/write/execute permissions, and the CHI coherence Home are not
overridden. Unsupported PBMT encodings and nonleaf PBMT bits raise page faults.

Noncacheable instruction blocks use the existing fixed-cycle replay contract:
one retained read shares the uncached CHI requester with committed data, with
data priority. Redirects detach fetch consumers while accepted traffic drains.
Data requests retain exact widths and complete through the existing IOMSHR.
PBMT aliases of coherent RAM use `ReadOnce`/`WriteUniquePtl`, not NoSnp.
Cache maintenance still reaches cached aliases using physical cacheability.
Prefetch drops noncacheable mappings, and misaligned NC/IO accesses remain
unsupported. Page-table reads use physical attributes rather than the leaf's
PBMT selector.

One memory operation may issue per group, in either age slot. The memory service has
the same lookup-versus-authorization split as RV5Stage:

```text
EX -- Valid lookup --> memory service -- fixed MEM result --> WB
                                                            |
                        hit-store commit / slow admission <--+
                                                            |
              context-bearing request <-- WB acceptance --> scoreboard set
                      |                                      |
ordered data + context --> result projection --> reserve younger RR slot
                                            |
                             unflushable completion pipe --> shared WB write
```

`pipeline: SuperscalarPipelineAccess(xlen)` carries an EX request and the next cycle's
MEM result. Its byte address, positioned store data, and byte mask describe
one access within an aligned XLEN/8-byte beat. A speculative lookup must not
allocate, mutate memory, or perform device reads. The service returns:

- `LoadHit`: an aligned raw beat, normalized by the shared `LoadGen` for normal
  MEM forwarding and WB writeback. Independent hits sustain one per cycle.
- `StoreHit`: a candidate retained by the service for exactly the following WB
  cycle. Only `commit & commit_ready` authorizes its effect; rejection replays.
- `Slow`: WB attempts the separate authorized transaction path.
- `Replay`: resource contention retries the instruction, without slow admission.
- `PageFault` or `AccessFault`: WB reports the appropriate load/store cause and
  original byte address. On `PageFault`, WB selects the guest-page cause when
  `guest.page_fault` is set and takes the trap provenance from `guest.details`.
  Missing MEM feedback on a granted scalar lookup triggers replay.

When scalar and vector request the same lookup cycle, scalar wins and vector
receives an explicit `Slow` result for WB transaction admission.

LR/SC/AMO use Slow after successful checks, never a speculative load/store hit.

`memory: SuperscalarMemory(xlen, Context)` accepts WB `Decoupled` virtual requests.
Each request carries caller-owned `memory.context`; the successful response is
`MemoryResponse(Bits(xlen.width), Context)` with `data` and unchanged `context`.
The memory implementation treats that context as opaque. Admission is
non-speculative and resolves synchronous exceptions **before acceptance**:
`fault.valid` supplies a Fault resolution, including its precise address, and
the service must deassert request readiness. Otherwise a transfer irrevocably
owns one successful response. Unaccepted offers are withdrawn and replayed.
Ordinary loads return the addressed value, extended to XLEN according to the
request. LR/AMO return the normalized old value and SC returns status. Plain
store replies are acknowledgements; their data is ignored. A disjoint load may
return ahead of an older store ACK.
The service must preserve architectural memory ordering and prevent stale hit
results from bypassing older overlapping writes, using forwarding or replay.
Device accesses must use Slow, never a speculative hit.
Requests retain `CacheOperation`, AMO function, natural `MemoryWidth`, and
byte masks. Ordinary store data is positioned within its aligned beat; atomic
operands are unshifted, and the cache performs their natural-width projection.
Uncached transport must not widen a byte access into a full-beat device read.
`memory.ordered_busy` blocks younger memory retirement, including already
resolved cache hits, while an ordered transaction awaits completion. Independent
integer instructions may continue. This signal must describe retained service
state, not depend on the current request valid or pipeline commit.

Four scalar transactions can await responses. A registered credit counter
limits admission. Loads carry their GPR or FPR destination, not a PC,
instruction, or completion-table index. Full capacity replays a new attempt
before acceptance; it never cancels older requests. Accepted loads (including
loads to x0) and store acknowledgements
continue draining across younger branch/replay redirects. `memory.drained`
must also include internally buffered committed hit stores.

A returned load needing a GPR write reserves the last issue slot at RR.
The older prefix may still issue; the unconsumed last instruction stays
in the window. The response follows an unflushable three-cycle Valid pipeline
to the reserved last WB write port. Thus WB never needs to backpressure
instructions, and a delayed response cannot collide with a previously issued
last-slot write. Plain store and block-zero acknowledgements drain independently
of both register-write ports. LR/AMO/SC use the same reservation rules for their
optional GPR result.
The scoreboard remains set until the actual WB write, and fault drain
includes completions already in this pipeline.

Fault entry waits for accepted memory work to drain. The core immediately
squashes younger instructions and retains the fault report, then emits it after
all older effects and deferred GPR writes complete. This also covers an accepted
older load paired with a faulting younger instruction. Ordinary cached misses
do not globally serialize independent ALUs or cache hits; ordered uncached
transactions block younger memory operations only.

## CSR, traps, and interrupts

The shared `cores/common/csr` bank owns architectural state and permission checks;
Superscalar owns precise ordering. Except for pure CSR reads and the non-draining vector configuration
path described under [vector execution](#vector-execution), system instructions issue alone only after older
pipeline work and accepted deferred operations (including GPR completion writes)
drain. They execute once at WB. Younger instructions may execute speculatively,
but WB system recovery squashes them and overrides same-cycle MEM branch recovery.
A successful state-changing CSR instruction refetches its successor; returns select mepc/sepc.
CSR register-source and immediate-source forms retain the architectural source
index, so CSRRS/CSRRC with a nonzero source register containing zero still attempt
a write, while a zero source index suppresses it.

Pure reads issue alone within a pair but overlap surrounding pipeline work.
They sample permissions and values at WB, forward their GPR result there, and
do not restart fetching or drain unrelated deferred memory. Reads of implicit
FP/vector status wait for the relevant older writers, using the
[shared CSR policy](../common/csr/README.md#pure-reads-and-ordering). A denied read,
including one with `rd=x0`, retains its precise fault until older work drains.

WB retires only the successful prefix: an older instruction still retires if its
younger peer faults. `minstret` receives an explicit count of zero, one, or two;
delayed completion is not a second retirement. Counter writes take priority
over that instruction's count. RR samples an eligible interrupt before issuing
the oldest buffered instruction. Instructions already past RR can retire. An
empty or sleeping hart uses the last retired successor as the boundary PC.
An older redirect, replay, or exception discards the speculative interrupt;
dropping the interrupt pin alone does not. WB enters the sampled handler only
after older work drains. The interrupted instruction has not retired and can
be fetched again on return. No handler observes an outstanding older GPR write.

WFI retires once and flushes younger work, then sleeps until a locally enabled
interrupt is pending. A globally enabled interrupt takes the normal trap path;
otherwise fetch resumes at WFI's successor without an interrupt trap. Trap entry,
return legality, delegation, and direct-vector semantics come from the shared
bank. The integrated top connects the bank's privilege and translation state to
the shared Bare/Sv39 MMU.

Select `SuperscalarPipelineConfig(~zawrs: #true)` for optional wait-on-reservation support;
the default and lean SoC presets remain unchanged. `WRS.NTO` and `WRS.STO`
issue alone after older work drains and retain their unretired WB owner while
waiting. Both complete when the shared L1D reservation is absent or a locally
enabled interrupt is pending, independently of global interrupt enable. They
never create a memory transaction or clear a surviving reservation. An enabled
interrupt is taken at the successor after the wait retires.

`WRS.STO` also completes after a 4096-cycle wait bound. `WRS.NTO` has no timeout
in M-mode or when `mstatus.TW` is clear; with TW set below M-mode it instead
raises an illegal-instruction exception at the same bound. Reservation loss or
interrupt wakeup wins over a simultaneous timeout. These instructions are
legal in U, S, and M modes, subject to that NTO timeout rule. `sleeping` includes
a retained reservation wait, as well as WFI sleep.

FENCE conservatively orders all predecessor/successor classes: it issues alone
after older cache stores, accepted transactions, and deferred GPR writes drain.
FENCE.I additionally invalidates instruction-cache residency and prevents old
refills from installing, flushes younger fetch/pipeline work, and refetches its
successor. Both actions occur once at nonspeculative WB. Instruction snapshots
are replenished through coherent `ReadOnce`; system integration must supply the
latest coherent data, including dirty data held by L1D.

The boundary requires admission-certified aligned transactions, not an arbitrary
bus that may raise a late synchronous exception. Split accesses use a separate
retained-retirement contract; they cannot reuse the successful deferred-response
contract.

### Ordinary misaligned accesses

Naturally misaligned integer loads/stores use
`split: RiscvSplitAccess(XLen.X64, Bool)` on the standalone execution slice.
The integrated top connects this to the shared `RiscvMisalignedEngine` through
its MMU. The request retains the original virtual byte address, natural width,
signedness, and unshifted store data. The one final Valid response carries either
the assembled load value or a page/access fault and its exact virtual address.

WB retains the instruction, flushes younger work, and drains older accepted work
before split dispatch. A successful older peer may retire immediately; the split
instruction retires exactly once on successful completion and redirects to its
successor. A late fault enters the existing precise trap path without writing
the destination or retiring the instruction. No deferred RF owner or third
register-file write port is introduced.

Each aligned XLEN/8-byte fragment is translated (or directly resolved in
Bare mode), checked, and completed before
the next fragment issues. Only cacheable, idempotent normal memory is supported;
misaligned device/uncached accesses report access faults without device effects.
The first fragment reports the original VA on fault; the second reports the
next aligned word's VA. An accepted store prefix remains visible if the second
fragment faults. Split accesses are not atomic, and accepted prefixes are never
replayed or rolled back. LR/SC/AMO still require natural alignment.

## Resolution and restart boundary

`memory_stage[2]: Valid(SuperscalarInstruction(xlen, hypervisor))` identifies each current MEM token.
The corresponding `resolution[2]: Valid(SuperscalarResolution(xlen))` may qualify it in
the same cycle with Continue, Fault, or Replay. This is a synchronous stage
qualification boundary, **not** an asynchronous memory response interface.
A Fault supplies a `ExceptionCause` synchronous exception. Interrupts are selected
by the CSR unit and use the separate `redirect.bits.interrupt` flag; they never
occupy the synchronous cause field. On a trap redirect, `redirect.bits.trap_cause`
reports the architectural XLEN-wide cause image, including the interrupt bit.
`redirect.bits.resolution.cause` is meaningful only for synchronous faults.
Absent qualification means Continue. Inputs for nonexistent or WB-squashed
tokens have no architectural effect. This cut uses the boundary to exercise
ordering before connecting a real memory subsystem.

An internally detected instruction fault takes precedence over external
qualification. Faults and replays never retire or write their destination.
WB chooses the oldest fault/replay, allowing a preceding successful instruction
to retire exactly once. `redirect: Valid(SuperscalarRedirect(xlen))` reports recovery:

- Continue: a prediction correction at MEM; `target` is the actual successor
  (the taken target or sequential PC). This
  is speculative recovery, not a retirement notification.
- Replay: restart at `pc`; the instruction has not committed.
- Fault: a synchronous trap; `pc`, cause, and fault value are reported, and
  `target` is the architectural trap vector.
- System: WB serialization/return recovery, successful retained-memory resume,
  WFI wake, or an interrupt boundary.
  `target` is the selected successor, return PC, or trap vector. For an interrupt
  trap, `trap_cause` has its interrupt bit set and `resolution.value` is zero;
  `resolution.cause` is not an interrupt number.

Instruction PCs require two-byte alignment. JALR clears bit zero; compressed
JALR writes `pc + 2`, while a full-width jump writes `pc + 4`. The shared CSR bank
advertises C and preserves bit one in exception PCs and privilege-return targets.
Unmatched canonical or compressed encodings report an illegal instruction fault
with the original encoding. Reset clears queued/pipelined
work, completion ownership, scoreboards, and architectural registers. It is a
coordinated epoch boundary: the memory service must reset with the core and
must not return pre-reset responses afterward.

## Pipeline event tracing

Mini/Simple/Tiled bindings support the existing event-trace compile pass with `TRACE=1`.
It is independent of `COSIM=1`; both can be enabled on Mini/Simple simulators.
See the [simulator commands](../../sims/README.md#export-soc-events-to-perfetto).

`frontend/s0.request` captures the admitted PC. `frontend/s1.lookup` captures
that PC's effective `predicted` and `target` fields, alongside permission outcomes;
`frontend/s2.outcome` captures the returned block or fault.

Each age slot has separate `core/s1.rr.slotN`, `core/s2.ex.slotN`,
`core/s3.mem.slotN`, and `core/s4.wb.slotN` tracks with raw instruction and PC
captures. The stage prefixes order the execution pipeline in Perfetto. RR records
actual issue and blocked offers. WB records successful retirement only, including
the later retirement of a retained split access; traps, replay, and speculative
multiply launch are not retirement.

Both WB slots capture `branch_prediction`: `NotBranch`, `Correct`, or
`Mispredicted`. Conditional branches, JAL, and JALR (including compressed forms)
are correct when the effective frontend next PC matches the resolved successor.
This includes frontend prediction repairs, not just the original BTB lookup.
The independent Boolean `ras_mismatch` compares predicted and resolved stack
actions; a RAS-action-only repair does not count as a next-PC miss. These captures
use the retained WB owner, including split-access retirement, rather than host-side
PC correlation. The [shared accuracy report](../../sims/README.md#branch-prediction-accuracy)
analyzes both slots without counting deferred register writes as retirements.

```text
fetch S0 → S1 → S2 → assembly packets → issue window → RR[0/1] → EX[0/1] → MEM[0/1] → WB[0/1]
                                                         EX multiply ──authorization──→ scheduled direct RF write
                                                                      WB load/divide ──→ completion arbitration
                                               completion arbitration → three-stage completion pipe → deferred RF write
```

This illustrates the current implementation. Packet ownership survives compacting,
one/two-slot consumption, compressed assembly, and flush. Accepted loads carry
their destination in memory, authorized multiplies retain their WB identity until the scheduled
write, and divide owners remain with the shared divider until accepted completion.
Scalar pipeline trace checkpoints end at architectural retirement. Later GPR
writes still appear on the functional `completed` interface and passive cosim
observations, without a separate scalar completion trace checkpoint.
Vector `vector/s1.sequence` transfers and stalls inherit the selected
`core/s3.mem.slotN` occurrence through WB admission and the descriptor queue.
This follows the accepted instruction, not its PC: faultable vector memory can
start sequencing before its later WB retirement event.
RR inherits the one or two `frontend/s2.outcome` blocks contributing to its
assembled packet through the assembler and issue window. Packet assembly has
no separate trace checkpoint. RR stall observations share their corresponding
`core/s1.rr.slotN` track and remain named `stall`. Frontend stage numbering is
local to fetch.
RR captures two boolean stall categories: `data_hazard` covers RAW/WAW
dependencies, including same-group conflicts; `structural_hazard` covers
resource capacity, shared execution/write ports, serialization, atomic draining,
and fault/illegal-instruction ordering. A younger offer also inherits the older
offer's blocking categories. Both can be true together. Changing categories
split the continuous stall slice; issued RR events have both false.
Shared cache/CHI events retain their existing annotations. Partial tracing still
reports unmodeled fetch-cursor and external response provenance; it does not
invent ancestry from equal PCs or reused transaction IDs.

## Vector execution

`SuperscalarPipelineConfig` selects optional `vector`, `vector_length`, and
`vector_completion_slots` parameters. `vector_instruction_owners` limits live instructions
independently and defaults to four; completion slots default to eight. Select `vector_extensions` for optional
Zvbb, Zvfhmin, and Zvfh operations. The default remains `VectorProfile.None`.
Zvfh requires scalar Zfhmin or Zfh. The shared FP datapath supports the union of
scalar and vector half-precision operations without widening scalar decode.
RV32 supports integer Zve32x or Zve32f with scalar F. RV64 additionally supports
the embedded 64-bit profiles and V, with scalar D required for vector floating point.
VLEN must provide at least two XLEN-wide rows per register.
For example, `SuperscalarPipelineConfig(~floating_point: FloatingPointProfile.D,
~vector: VectorProfile.V)` selects VLEN=128 and eight completion slots.
The `rv64max`, `rv32int`, and `rv32max` presets enable vector execution and the shared vector
cosim observer. RV32Max uses the existing shared FP service for scalar and
vector FP without adding another execution unit or FPR write port.

`vector.rhdl` also exposes `SuperscalarVectorPipeline(xlen, vlen)` as an independently
usable service. It composes the shared sequencer, VRF, SIMD datapath, and
completion scoreboard with Superscalar lookup, ordered-memory, and split-access
interfaces. Its shared arithmetic, results, and lifetime summaries use
[`VectorExecutionService`](../common/vector/README.md) at `service`; the FPR
scheduling claim remains separate. `SuperscalarCore` supplies the architectural integration:

- At most one vector operation issues per cycle. Its partner follows the
  common [dependency and resource checks](#execution-and-ordering), not a vector
  instruction-class whitelist. Independent ALU, no-op, branch/jump, configuration,
  and fixed-FP work can share its group when those checks permit. Branch
  correction remains speculative: older rejection or a fault overrides it at WB,
  and the branch trains the predictor only after successful retirement.
  Operations snapshot CSR/scalar operands and enter the descriptor queue only
  through successful WB dispatch.
- The queue stores six descriptors by default, in addition to the active
  sequencer. `SuperscalarPipelineConfig(~vector_dispatch_depth: 6)` selects its positive
  capacity independently of `vector_completion_slots`. The standalone
  `SuperscalarVectorPipeline` exposes the same selection as `~dispatch_depth`.
  A full queue replays the WB instruction; it never drops accepted work.
- Faultable memory instructions retain their architectural owner until page
  certification or precise execution determines the outcome. Younger eligible
  scalar instructions may execute meanwhile, but replay from their own oldest
  blocked WB PC if authorization is still pending. They cannot commit stores,
  registers, CSR state, or service requests ahead of that owner. Accepted vector
  elements survive scalar replay. The refetched retry waits in RR for the outcome
  rather than repeatedly replaying while authorization is pending.
  Successful authorization removes this barrier
  without an unconditional frontend restart; no scalar result queue is added.
- Aligned, nonempty, single-page vector memory footprints can be certified in
  scalar MEM using a current DTLB hit (or Bare identity translation) and normal
  cacheable-memory permissions, independently of simultaneous demand lookup.
  WB validates the captured translation context;
  accepted certified instructions retire without flushing younger work or
  waiting for older sequencing to drain. The descriptor carries its mapping
  through later TLB replacement. Both backends also certify ordinary unmasked,
  single-field unit-stride loads and stores crossing into an adjacent page
  when pointer masking is disabled and both pages pass their checks.
  Bare identity mappings need no second lookup. Under Sv39, two DTLB hits
  can certify even nonadjacent physical pages. On RV3Wide this permits a disjoint load to issue
  before an older vector store drains; an overlap on either page still waits.
  Other cross-page or rejected checks keep the retained precise path.
  A speculative check never starts a page walk.
- A faultable vector-memory descriptor may replace the older sequencer on its
  final read edge. Its first memory read waits until the LSU can accept the
  fixed-latency issue next cycle, crediting successful final certified release
  without waiting for already accepted slow responses. Retry and split handling
  retain their existing isolation, with no additional request or result queue.
- Younger scalar memory waits for older vector stores; younger scalar stores
  also wait for older vector loads. CSR writes and traps drain accepted work;
  pure reads wait only for relevant implicit state updates.
- Scalar EX multiply and fixed-FP reservations remain feed-forward. Vector
  operations share the same arithmetic units with retained completion tags.
  Fixed vector FP results write directly on the VRF edge reserved at launch,
  using the core's selected FP timing; no response queue adds a return cycle.
  Variable divide/sqrt results remain backpressurable at the arithmetic unit
  until a free write edge is available.
- Scalar-result writes reserve the existing younger GPR port. Vector-to-FPR
  moves reserve the arithmetic FPR port at sequencing and write directly on
  that edge, independently of load writes. A pending FPR move does not block
  unrelated vector descriptors or scalar arithmetic; real register dependencies
  and another vector-to-FPR owner's capacity still interlock.
- One nonzero vector-to-GPR result may be outstanding. Only another
  GPR-producing vector instruction waits for that owner; unrelated vector
  descriptors can enter the queue subject to ordinary dependencies, credit,
  and memory ordering. Results targeting x0 do not occupy the owner. A real
  return permits replacement on the same edge without buffering the value.

For example, `vmv.v.x v8, a0` followed by `li a0, 7` can issue and retire
together: the vector descriptor captures the old value of `a0` before the
younger write. Independent pairs work in either order; same-numbered VRF and
GPR operands are separate registers. Vector operations that produce a GPR
result retain their true RAW/WAW interlocks with younger scalar work.

`addi a0, a1, 7` followed by `vadd.vx v8, v9, a0` can also issue and
retire together when otherwise unblocked. The older ALU result is captured in
the vector descriptor; it is not fed through a second dependent scalar ALU.
This includes integer-scalar arithmetic using the shared vector multiply/divide
services. Loads, scalar multiply/divide, FP, system, and control-transfer
producers retain their existing interlocks. Early RR constants can also supply
vector memory base/stride and configuration operands; general EX ALU-to-vector
memory forwarding and dependent vset VL-to-GPR pairing remain interlocked.

Standalone callers supply WB-authorized, nonspeculative `VectorDescriptor` requests, page-window
certification, shared FP/multiply/divide services, and scalar write reservations.
Standalone `SuperscalarCore` integrations also connect `vector_fast` to their MEM
translation service; withholding a certificate selects the ordinary fallback.
An external service may also revoke a certificate at WB via `candidate_current`.
The integrated hart sets `~owns_translation_epoch: #true`: its core supplies
all MMU context and invalidation, so a surviving MEM certificate is final for
the following WB cycle. Leave this option off for independently managed MMUs.
Only the caller may retire an instruction, publish a fault, or grant a scalar
register write. A scalar redirect must not cancel an accepted descriptor.

`vsetvli`, `vsetivli`, and `vsetvl` do not wait for older vector execution to
complete. A configuration uses the CSR command but not a WB service-admission
slot, so independent scalar or vector work may accompany it in either order,
subject to the common dependency, resource, and ordering checks. Two
configurations or two vector operations still issue separately. An older vset
supplies the paired younger vector operation's configuration; an older vector operation
keeps its pre-vset state. Configurations compute their VL result in EX, forward
the newest state to younger instructions, and commit the architectural CSRs at
WB. Successful configuration does not flush or refetch successors. Retirement
remains an oldest-first prefix: a younger fault/replay preserves the older
configuration, while a rejected older instruction prevents the younger configuration
from committing. CSR writes and precise recovery retain their serialization
rules; pure CSR reads use the normal late-result pipeline.

```text
WB-authorized descriptors -> queue -> shared vector execution
                            |              |
                     page certification   +-> Superscalar lookup -> WB admission
                                           |                     |
                                           +<- feedback    retained response tags
                                                                  |
                                                        vector completion slots
```

The descriptor queue retains instructions and their captured scalar/CSR context,
not fetched vector operands or completed results. Compute acceptance permits retirement before
execution finishes; faultable memory still retains its scalar architectural
owner until certification or precise execution determines the outcome. Greater
queue capacity does not relax that barrier or add another sequencer.

Faultable attempts replay before memory acceptance. Split accesses retain the
attempt through the final outcome and report the faulting fragment address.
Certified beats instead acknowledge durable capture, retain their physical
request through cache retries, and complete through tagged responses. The
sequencer may advance to a successor while older responses remain outstanding.
Speculative hits supply a raw XLEN word; committed subword requests return the
already extracted element. Store-hit acknowledgements cannot backpressure a
committed store.

`outcome` reports fault certainty separately from `execution_done`; `active`
includes retained LSU work. Pending-load/store summaries include queued
descriptors. The scalar integration uses these distinctions for memory
ordering, two-slot retirement, interrupts, and CSR changes. Scalar redirects do
not cancel vector work already accepted at WB.

## Deliberate limits

Optional FP supports F/D, Zfhmin/Zfh, and Zfa.
Misaligned accesses to devices or uncached memory are deliberately unsupported.
The SoC bindings support the lean scalar, RV32 vector, RV64Max, and RVA23 presets. Mini/Simple
bindings support target-selected [Sail cosimulation](../../sims/cosim/README.md)
with `COSIM=1`; CI enables it on their ordinary shape/ISA-selected workloads. Shared ISA
descriptors remain in `riscv/`; named-core execution policy remains here.

The MMU checks the CHI physical map before physical tag resolution; the data-cache
adapter rechecks authorized admission. Early array indexing uses only page-offset
bits and causes no allocation or mutation. Coherent, cacheable, idempotent RAM
uses aligned full-width cache beats. Mapped noncacheable RAM and devices instead
use exact-address, exact-width transactions through
the shared IOMSHR and uncached CHI engine. They drain older cached work before
admission, permit only one ordered transaction, and block younger memory effects
until its response is consumed. Speculative data operations never issue a device
transaction. Statically noncoherent regions use `ReadNoSnp`/`WriteNoSnpPtl`;
PBMT overrides preserve the physical coherence domain as described above.
PMA permission/mapping failures trap without CHI traffic, with the original VA;
page-table reads remain restricted to readable, cacheable, idempotent RAM.

The core defines load extension and completion metadata; memory carries that
metadata unchanged through cached, IO, and local-management completion. Accepted traffic drains
across redirects, and the two-port writeback policy is unchanged. As with the
existing shared ordinary-memory path, admitted transactions must complete
successfully; late CHI errors are protocol assertions, not implemented precise
bus-error traps.
