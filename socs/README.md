<!-- Documents the repository's concrete coherent SoC compositions and integration contracts. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# SoC compositions

This directory owns system composition: processor instances, CHI endpoints and
routing, Homes, platform devices, memory boundaries, and the common host-facing
interface. Hardware-core compositions are synthesizable; the Spike-backed
composition remains simulation-only because its named core contains DPI. This
layer does not own executable wrappers, target loading, or simulator policy;
those belong to the [`sims/` harnesses](../sims/README.md).

Start with the comparison below, then read the section for the selected system.
For component internals, follow the owning guides for
[RV5Stage](../cores/rv5stage/README.md),
[RV2Wide](../cores/rv2wide/README.md),
[RV3Wide](../cores/rv3wide/README.md),
[Spike](../cores/spike/README.md), [CHI](../chi/README.md),
[NoC planning](../noc/README.md), and [platform devices](../devices/README.md)
instead of treating this page as a component catalog.

Contributors changing a composition should read
[`DEVELOPING.md`](DEVELOPING.md) and the
[source documentation requirements](../AGENTS.md#source-documentation),
including the `tests/` exemption.

All three RV5Stage profiles enable
[Zawrs reservation waiting](../cores/rv5stage/README.md#reservation-waiting),
the [Zihintpause hint](../cores/rv5stage/README.md#pause-hint), and
[Zihintntl locality hints](../cores/rv5stage/README.md#non-temporal-locality-hints).
Their device-tree ISA extension lists and UDB configurations derive this claim
from the same profile that selects the hardware decoder and wait controller.

All three RV5Stage profiles also advertise the [Ziccif and Ziccamoa main-memory guarantees](../cores/rv5stage/README.md#coherent-main-memory-guarantees).
Their coherent RAM maps support instruction fetch and all A-extension AMOs;
these claims do not apply to BootROM or device regions.
All three RV5Stage profiles additionally advertise [Ziccrse LR/SC
eventuality](../cores/rv5stage/README.md#lrsc-eventuality-ziccrse) for their
cacheable coherent RAM.

## Choose a system

### Typed config selection

[`configs/selection.rhm`](configs/selection.rhm) defines `SoCShape`
(`Mini`, `Simple`, `Tiled4Core`, `Tiled8Core`), `CoreKind` (`RV5Stage`, `RV2Wide`, `RV3Wide`, `Spike`), and `IsaPreset`.
[`configs/resolve.rhm`](configs/resolve.rhm) provides `resolve_soc_config`, which
resolves a `SoCSelection` into a `ResolvedSoCConfig` containing one hart binding,
shape configuration, architectural description, and UDB projection.
Canonical identities are `<shape>-<core>-<isa>`; exported metadata records
that identity under the `config` key.

`RVA23` publishes the mandatory RVA23U64/S64 architectural capabilities with
RV64D, VLEN=128, and Sv39 on all RTL cores and Spike. The independent
[mandatory-requirement gate](tests/udb-test.rhm) checks versioned UDB declarations
and required architectural parameters for all sixteen shape/core configs. This
includes Ssccptr, Sstvecd, Sstvala, Sscounterenw, and Ssu64xl in the hart's
published capabilities. Declaration completeness
is not an external certification or an exhaustive system validation;
firmware and the execution environment retain their own obligations.
`RV32Int` selects the
integer RV32/Zve32x architecture; `RV32Max` adds scalar F and Zve32f, without D,
Zfa, or half precision. Both use VLEN=64, ELEN=32 and Bare translation and retain
the same integer/system extensions. RV5Stage uses a 32-bit SIMD lane for both.
All four hart implementations bind these exact profiles on Mini and Simple; their common BootROM
detects XLEN at runtime using shared RV32/RV64 reset code, while the boot-entry
register stays 64 bits and the CHI fabric retains its existing widths.
Mini RAM and reset-program addresses must fit the hart's
address range. Simple retains its 1-GiB external RAM window at `0x80000000`
and its inclusive LLC with either RV32 hart. All Mini RV32 bindings
participate in simulation CI; all Simple RV32 configs select platform,
native ISA, and ACT lanes. See the [ACT guide](../sims/README.md#architectural-certification-tests)
for reference-model restrictions and validation status.
Spike executes `RVA23` with explicit VLEN=128/ELEN=64. Its ACT/UDB projection
preserves this broad profile and implementation-specific parameters; see the
[Spike projection limits](../cores/spike/README.md). It never substitutes a narrower architecture.

`RV64Max` (`rv64max`) retains RVA23's scalar, vector, and supervisor features,
including D/Zfh/Zfa, V with VLEN=128/ELEN=64, and Sv39, but disables H and the
dependent Sha/Sh* guarantees. It is not an RVA23-compliance profile.
It is selectable with either core on any shape. Its focused CI policy lives in the
[simulation contributor guide](../sims/DEVELOPING.md#software-suite-and-artifact-maintenance).

`RV64IMACB` (`rv64imacb`) and `RV64IMAFDCB` (`rv64imafdcb`) are lean scalar
presets with M/S/U modes and Sv39, without V or H. The latter adds F/D; neither
enables Zfh/Zfa, extended compressed instructions, optional hints, cache-block
operations, pointer masking, or optional supervisor extensions. Both retain
the core's fixed Zicsr/Zifencei, Zicntr/Zihpm, Zicond, Zimop, Zkt, Za64rs,
Zic64b/Zicclsm, B constituents, and the validated Sv39 supervisor guarantees.
Their names describe the scalar baseline, not an exhaustive extension string.

RV2Wide binds all six ISA presets on Mini and Simple, and all four RV64 presets on Tiled:
`mini-rv2wide-rv64imacb`, `simple-rv2wide-rv64imacb`, and their
`rv64imafdcb` F/D counterparts. Its profile uses Sv39,
the shared CSR bank and caches, and a pipelined multiplier on every shape.
The `mini-rv2wide-rv32int` and `simple-rv2wide-rv32int` bindings use Bare
translation and Zve32x/VLEN64 with Zvbb/Zvkt. Their `rv32max` counterparts add
F and Zve32f with the same VLEN64 and Bare platform. `rv64max` enables F/D,
V with VLEN128, Zfh/Zvfh, and all scalar/supervisor features of the exact preset.
`mini-rv2wide-rva23` and `simple-rv2wide-rva23` additionally enable H/Sha and
the guest-supervisor guarantees. Mini selects 32-set direct-mapped private caches; Simple selects
64-set four-way private caches; Tiled selects 64-set direct-mapped private caches,
matching the other RTL core's shape policy. The default Tiled configuration has
eight RV2Wide harts sharing the same four LLC slices and CHI mesh.
These bindings use the same BootROM, devices,
host interface, and harness as the other harts. See [RV2Wide](../cores/rv2wide/README.md).

RV3Wide exposes the same shape/ISA selections through `rv3wide` keys and an
independent `RV3WideConfig`/`RV3WideHart` binding. It currently uses the same
fixed-two-wide superscalar pipeline as RV2Wide, not a three-lane backend.
Its CI enrollment and software selection mirror RV2Wide; see
[RV3Wide](../cores/rv3wide/README.md) for the current implementation boundary.

The presets are `RV32Int`, `RV32Max`, `RV64IMACB`, `RV64IMAFDCB`, `RV64Max`,
and `RVA23`. Config selection requires an
explicit ISA, either in a complete key or as a typed selector; there is no
shape/core-only architectural fallback. Concrete source specializations author
their preset explicitly. Cache geometry,
multiplier choice, and queue depths remain shape-specific implementation
policy. See the [simulation inventory](../sims/test-configs.txt) for the
explicitly selected test configs; selection is not a passing-suite claim.

The `RV32Int`, `RV32Max`, `RV64Max`, and `RVA23` presets enable Sscofpmf with one implemented HPM counter on both
cores. Counter 3 supports mode filtering and overflow interrupts; the
[RV5Stage](../cores/rv5stage/README.md) and [Spike](../cores/spike/README.md)
contracts define their implementation-specific cycle events. The shared ISA
does not imply equal performance counts between hardware and a functional model.

Named source specializations in `configs/mini-rv5stage-soc.rhdl` and
`configs/single-core-rv5stage-soc.rhdl` export an elaborated `program`. Pass it
to a compilation target; consumers needing concrete RTL select
[`rtl_target`](../rhodium/compile/README.md#targets-and-compatibility).

### Composition choices

The local Moon entry points accept three independent host-side axes:
`mini`, `simple`, `tiled4core`, or `tiled8core` selects the memory/fabric topology,
`rv5stage`, `rv2wide`, `rv3wide`, or `spike` selects the hart implementation, and `ISA` selects the
required architectural preset. A
[`RiscvHartImplementation`](harts/implementation.rhdl) binds its profile,
architectural description, 64-byte CHI cache-line contract, attachment
factory, and circuit factory. Each shape derives its device tree and
hardware from that same binding. See the [simulator selector](../sims/README.md#choose-a-harness)
for the config selectors. Spike configs are simulation-only; their execution
configuration and architectural description come from the same selected preset.

| Shape | Harts | Normal-memory termination | Coherence structure |
| --- | ---: | --- | --- |
| `MiniSoC` | 1 | Internal 64 KiB `CHIRam` | Forwarding HN-F, BootROM, ACLINT, PLIC, and UART on one physical router |
| `SingleCoreSoC` | 1 | External line-capable SN-F; 1 GiB window | One 512-set, eight-way inclusive LLC with eight Home transaction slots, BootROM, ACLINT, PLIC, and UART on one physical router |
| `TiledSoC` | 4 in `tiled4core` (5×3), 8 in `tiled8core` (5×4) | One external line-capable SN-F channel; 1 GiB window | Four inclusive LLC slices plus BootROM and routed memory, device-home, ACLINT, PLIC, and UART tiles |

Each shape accepts RV5Stage, RV2Wide, RV3Wide, or Spike. The selected
profile determines its ISA, caches, MMU, and device-tree properties; the shape
determines the fabric and memory topology. All configurations expose the same
[`SoCHostInterface`](platform/host-interface.rhdl): a
non-caching RN-F port for coherent RAM and non-snooping MMIO access.

Mini's [memory service](mini-soc/main.rhdl) connects the noncaching Home
directly to RAM. Its [requester contract](mini-soc/main.rspl) checks aligned
`ReadOnce`, `ReadClean`, `ReadUnique` and `WriteUniquePtl` transactions on
the Mini RV5Stage RVA23 configuration. The requester supplies legal packets
and acknowledgements. The Home must preserve the return route and beat order;
reads must return all known bytes. A complete dirty snoop response supplies
the older line underneath a pending partial write, so only lanes outside
the write mask retain the cache's data.
These are safety checks at the Home, not a proof of router behavior, requester
compliance, maintenance operations, copybacks or eventual service.

Each author-facing SoC parameter object owns one hart binding, which projects the same implementation-neutral
`RiscvHartDescription` consumed by platform generators. `SingleCoreRV5StageSoC`
defaults to RV64D, V 1.0 with VLEN 128,
and the full C composition; its device tree and UDB configuration advertise
`V`, the implied Zve32x/Zve32f/Zve64x/Zve64f/Zve64d closure, `Zfh`, `Zvfh`,
`Zvkb`, `Zvbb`, `Zvkt`, the cumulative `Zvl32b`/`Zvl64b`/`Zvl128b` closure,
`Zcb`, `Zfa`, `Zicbom`, `Ssnpm`, and the validated `Supm` user-environment
contract, plus `misa.V` from that same profile. `TiledRV5StageSoC` uses the
same architectural ISA fields while retaining its independent direct-mapped
L1 and tiled-system configuration. `MiniRV5StageSoC` uses the same architecture
with 2 KiB direct-mapped L1s. SingleCoreRV5StageSoC and TiledRV5StageSoC
also select the feed-forward pipelined integer multiplier, while MiniRV5StageSoC
selects the compact iterative multiplier. The single-core and tiled profiles
provide four authorized L1D service entries, while the compact mini profile
provides one. All three enable compressed instructions and Zcmop, and select Sv39;
Zicbop and Zicboz are enabled in each default profile. All three also enable
scalar `Zfa` and `Zfh`, Zcb, Zicbom, Ssnpm/Supm with selectable PMLEN 0, 7, and
16, vector `Zvfh`, vector `Zvbb`, and the intrinsic vector timing guarantee
`Zvkt`. Supply an alternate `RV5StageConfig` through the owning SoC parameter
object to change those selections. `SingleCoreSpikeSoC` requests the same
authored architecture without importing RV5Stage's implementation configuration.
Zicboz-capable CPU nodes advertise `riscv,cboz-block-size = 64`; normal RAM
permits block zero, while ROM and peripheral regions reject it.

Every system also exposes the shared [`SoCUartInterface`](platform/peripherals.rhdl)
containing RX, TX, and interrupt signals.

## Architectural host description

[`description.rhm`](platform/description.rhm) defines the immutable
`RiscvSoCDescription` consumed by architecture-facing generators. It combines
the model and compatible strings, hart IDs and an implementation-neutral
`RiscvHartDescription`, clock and
timebase frequencies, architectural memory regions, BootROM layout, ACLINT,
an optional PLIC, and an optional UART. The PLIC description identifies every
source and orders machine and supervisor contexts for each hart. Address regions retain their originating `AddressSet`,
so later PMA, CHI, and device-tree projections can share exact address values;
LLC ownership stripes remain distinct from architectural memory regions.

Construction rejects inconsistent frequency ratios, non-contiguous or
overlapping architectural regions, duplicate harts and compatible strings,
reset vectors outside the BootROM, and payload addresses outside memory.
Derive a description variant with `description with (field = value)`; the
replacement is reconstructed through these same whole-description checks.
`MiniSoCConfig`, `SingleCoreSoCConfig`, and `TiledSoCConfig` each expose a
`.description` projection. The projection reuses the CHI subordinate service
address sets; TiledSoC describes its single external memory channel as one
contiguous architectural region, independently of LLC ownership stripes.

Calling `.description.to_device_tree()` produces a deterministic generic
`DeviceTree`. It describes the root identity, architectural memory, clock and
timebase frequencies, every hart's ISA, MMU, L1 caches, and local interrupt
controller, plus the shared CLINT-compatible ACLINT. Each SoC serializes this
same description directly into its BootROM at offset `0x100`; the reset program
passes the resulting eight-byte-aligned address to hart zero in `a1`.

The projection emits a `sifive,plic-1.0.0` interrupt controller and enables the
16550-compatible UART with its input clock, reset-divisor-one `current-speed`
(6.25 Mbaud at 100 MHz), byte-wide registers, and PLIC interrupt binding.
`RiscvPlicInterrupt` explicitly references a controller region
and source ID; construction rejects missing controllers, mismatched regions,
and undeclared sources. PLIC contexts retain their description order as MMIO
context indices, and `riscv,ndev` is the highest supported source ID, including
unused IDs below it. The default UART uses source 1.

The PLIC uses the standard driver-compatible string; there is not yet an
upstream platform-specific DT schema entry for Rhodium. Interoperability tests
check DTS/DTB encoding and bindings, not full Linux `dt-schema` acceptance or
an OS boot. Enabling the node does not select a console, add BootROM UART code,
or connect a simulation PTY.

## RISC-V UDB configuration catalog

[`udb.rhm`](configs/udb.rhm) catalogs concrete RISC-V Unified Database configurations
for repository SoC and processor combinations. It joins a named core's UDB
projection with platform facts. All three core bindings disable PMP in SoC configs.
RV32 Bare configs use 32-bit physical addresses; both RV64 RTL cores project the
CHI fabric width and Spike projects its model's 56-bit physical limit, even
though its SoC fabric has a narrower mapped address range. The
generic writer and Moon task know only the catalog key, so a
future processor adds its own projection and a catalog entry rather than a new
command.

Generate one entry from the repository root:

```sh
RISCV_UDB_CONFIGURATION=simple-rv5stage-rva23 moon run rhodium:riscv-udb-config
```

Keys are explicit `<shape>-<core>-<isa>` selections, with the same support
checks as hardware selection. `RISCV_UDB_CONFIGURATION` has no default. Output defaults
to `/tmp/rhodium-udb/<key>.yaml`; set `RISCV_UDB_OUTPUT` to choose another path.
Configurations with Ssnpm publish `SUPPORTED_PMLEN_SSNPM: [0, 7, 16]`, so
architectural tests cover every implemented mask length rather than one
preselected software mode.
Generated configurations are build artifacts and must not be committed.

## Common host and platform contract

The external host loads and observes memory with coherent `ReadClean` and
`WriteUniquePtl` transactions, so its requests snoop private caches and
simulator mailboxes may live in ordinary coherent memory. Every hart starts at
its configured reset address when reset is deasserted; hart zero waits in the
ROM while the host loads the payload and publishes its entry address.
No SoC contains FESVR behavior, DPI calls, or a simulator-specific
loader.

The same host RN-F reaches the device HNI with `ReadNoSnp` and
`WriteNoSnpPtl`. Per-Home capability projections preserve its physical identity
while keeping coherent operations on HN-F paths and non-snooping operations on
the device path. Physical maps and Home service descriptions are also exposed
to external host adapters for permission and transfer-size checks.

[`boot.rhdl`](platform/boot.rhdl) owns the shared reset address, payload address, ROM
layout and finalized image, and executable instruction-cacheable PMA entry.
Mini and single-core SoCs use an 8 KiB BootROM at
`0x00010000..0x00011fff`; tiled SoCs use a 16 KiB BootROM at
`0x00010000..0x00013fff` to hold their larger device tree. Every hart waits in
the ROM with its own ACLINT MSIP enabled as a wake source while global
interrupt delivery remains disabled.
After a selected hart wakes, it polls the shared boot-address register while
MSIP remains pending. Once the host publishes a nonzero entry, the hart clears
its MSIP and jumps with `mhartid` in `a0` and the embedded DTB address in `a1`.
Instruction misses fetch full 64-byte lines through
HN-I with `ReadNoSnp` and install them in L1I; resident instructions use the
ordinary cache-hit path. The ROM is immutable and does not acquire coherent
ownership. ROM data accesses and the boot-address load remain uncached.

Every SoC maps the 64-bit boot-address register at `0x1000` in the
`0x1000..0x1fff` device window. Its reset value is zero;
`boot.boot_address_register` configures its base.
The register is non-cacheable, non-executable, and has idempotent reads.
It is reachable through both the core RN-I and the host RN-F via the existing
device HNI. After all payload writes complete, the host publishes the entry
only after asserting MSIP for every selected hart. The complete eight-byte
publication avoids a partially updated pointer and provides one release point
after the blocking wakeup writes. Without publication and a wakeup, every
hart remains in the ROM; zero is reserved and cannot be a payload entry.
The simulator's FESVR adapter
programs the ELF entry automatically; see the [execution contract](../sims/README.md#run-a-target).
Concurrent updates and warm reboot are not supported.
The boot layout describes the register's service region for overlap checking;
no operating-system device-tree binding is introduced for it.

[`peripherals.rhdl`](platform/peripherals.rhdl) aggregates the boot-address register, BootROM, ACLINT, PLIC, and UART
service occurrences into one platform HN-I map and owns the UART pin interface.
The ACLINT occupies `0x02000000..0x0200ffff`. Its `mtime`
counter drives RV5Stage's `time` CSR, while each hart's MTIP and MSIP levels
drive the corresponding machine interrupt inputs. The PLIC occupies
`0x0c000000..0x0fffffff`; UART is source 1, and every hart has a machine-external
context followed by a supervisor-external context. The UART occupies
`0x10000000..0x10000007`. Its interrupt remains visible at the pin boundary and
also drives the PLIC source. The platform
owns the explicit ACLINT tick policy through `SoCClockConfig`; the same clock
and timebase frequencies drive the hardware divider and appear in the
architectural description. The default `SingleCoreRV5StageSoC` and `MiniRV5StageSoC` use a 1:1
ratio, while default TiledSoC divides 100 MHz to 1 MHz. Supervisor software and
timer interrupt lines remain low; PLIC context outputs drive both external
interrupt lines.

## SingleCoreRV5StageSoC

[`single-core-rv5stage-soc.rhdl`](configs/single-core-rv5stage-soc.rhdl) selects RV5Stage for the core-neutral
[`SingleCoreSoC`](single-core-soc/main.rhdl). Its hardware composition is:

```mermaid
flowchart LR
  Host["External host RN-F<br/>NodeID 1"]
  Core["RV5Stage<br/>L1I RN-I 2<br/>L1D RN-F 3<br/>Device RN-I 4"]
  Fabric["SimpleRouter x 4<br/>REQ / RSP / SNP / DAT"]
  MemoryHome["Inclusive HN-F<br/>NodeID 5"]
  ExternalMemory["External SN-F<br/>NodeID 9"]
  DeviceHome["HN-I<br/>NodeID 6"]
  BootAddress["Boot address SN-I<br/>NodeID 14<br/>0x1000..0x1fff"]
  BootROM["BootROM SN-I<br/>NodeID 12<br/>0x00010000..0x00011fff"]
  ACLINT["ACLINT SN-I<br/>NodeID 10<br/>0x02000000..0x0200ffff"]
  PLIC["PLIC SN-I<br/>NodeID 13<br/>0x0c000000..0x0fffffff"]
  UART["UART SN-I<br/>NodeID 11<br/>0x10000000..0x10000007"]

  Host <--> Fabric
  Core <--> Fabric
  Fabric <--> MemoryHome
  MemoryHome <--> ExternalMemory
  Fabric <--> DeviceHome
  Fabric <--> BootROM
  Fabric <--> BootAddress
  Fabric <--> ACLINT
  Fabric <--> PLIC
  Fabric <--> UART
  UART -. source 1 .-> PLIC
  PLIC -. MEIP / SEIP .-> Core
```

The RN-I, three RN-F, and five subordinate relationships reuse one physical
single-router topology but independently compile validation, route keys,
buffering, and allocation for the four CHI channel planes. REQ is 5-to-7, RSP
is 11-to-7, DAT is 12-to-12, and SNP is 1-to-2 (host and data cache).
Router arity follows the permitted protocol paths.

The [fabric theorems](single-core-soc/main.rspl) check transfers from each
injection adapter's CHI input to the corresponding ejection adapter's CHI
output. With legal destination offers, each source–destination path preserves
flit order and payload across both queues. A reset discards outstanding work.
Independent paths may stall or drain in different orders. This contract does
not assert eventual delivery, correctness of an endpoint's target choice, or
coherence of the participating agents.

RV5Stage exposes ready-valid `CHIRNChannels` bundles directly at its hierarchy
boundary, so the SoC connects both cache endpoints to the NoC without internal
credited links. The multi-slot inclusive HN-F caches subordinate lines, snoops
coherent requesters before replacement, and writes dirty snoop data back to the
subordinate. The external SN-F must accept native 64-byte reads and writes, so
this direct path needs no fragmenter.

Device addresses instead leave RV5Stage through its uncached RN-I, cross the
HN-I, re-enter the same physical fabric through the Home's subordinate-side
attachment, and terminate at the CHI-native boot-address register, BootROM, ACLINT, PLIC, or UART SN-I
attachment. Both paths are derived from one physical-region table. Each region pairs
RISC-V read, write, execute, cacheability, and atomic attributes with its CHI
Home; the SoC derives the `CHIHomeMap` from those entries. Requests outside the
table therefore trap in RV5Stage instead of entering CHI without a Home.

The [device transaction theorem](single-core-soc/main.rspl) checks the
platform windows, sizes and supported operations against the elaborated
[HN-I contract](../chi/home/home.rspl). It checks both ends of each device
route and proves that requests, DBIDs, data and completions use the retained
owner. Read data returns to ReturnNID/ReturnTxnID; write responses return to
SrcID/TxnID. The Home releases its single slot on the last required read
transfer or the write completion, not on a stalled offer.

This guarantee assumes supported aligned requests and protocol-correct write
data and subordinate replies at the Home. It preserves data and byte enables;
it does not verify the device's register contents, requester behavior, or
eventual delivery. In particular, decoding the boot-address window does not
make offsets past its first eight bytes implemented registers.

`SingleCoreSoCParams` couples the shared `SingleCoreSystemParams` contract to
the inclusive LLC geometry and one implementation profile. The RV5Stage
binding's default profile selects separate 16 KiB, four-way
set-associative instruction and data caches, each with 64 sets and 64-byte
lines. The default also selects a 512-set, eight-way (256 KiB) LLC with eight
coherent transaction slots and exports line-capable `CHISNChannels` for SN-F
NodeID 9 over the 1 GiB range
`0x80000000..0xbfffffff`. The SoC contains no RAM, fragmenter, or simulator
binding; an external subordinate owns memory contents and response timing.
The Simple RV3Wide Home has eight completion-acknowledgement entries; the other
Single configurations have four. These entries track outstanding read grants
until CompAck, independently of the eight transaction slots.

## SingleCoreSpikeSoC

[`single-core-spike-soc.rhdl`](configs/single-core-spike-soc.rhdl) reuses the shared
single-core composition with `SpikeCore` in place of RV5Stage. The coherent
fabric, inclusive LLC, external SN-F memory boundary, BootROM, ACLINT, PLIC,
UART, host interface, address map, and NodeIDs are the same concrete platform
contracts as `SingleCoreRV5StageSoC`. A hart-neutral
[`RiscvHartCHIAttachment`](../cores/common/chi-hart.rhdl) supplies the named
core's endpoint capabilities and Home-facing contracts without moving
transaction policy into the SoC helper.

The selected core profile is `RVA23`, shared with the RV5Stage configs.
The runtime preserves its complete ISA string and exact VLEN=128/ELEN=64;
its ACT/UDB projection preserves that architecture without a scalar substitute.
Scalar and production projections remain covered by Spike-owned unit tests.
Its architectural description declares 16 KiB instruction and data caches with
64-byte lines; the Spike runtime models those private caches and services their
coherence through the three CHI ports. Because `SpikeCore` contains a DPI
boundary, this SoC is a simulation-only reference-core composition rather than a
synthesis target. Its simulator harness supplies external CHI memory
and the ordinary coherent FESVR host; it does not bypass the SoC memory system.

## MiniRV5StageSoC

[`mini-rv5stage-soc.rhdl`](configs/mini-rv5stage-soc.rhdl) selects RV5Stage for the small,
self-contained [`MiniSoC`](mini-soc/main.rhdl) used for compact RTL and physical-design experiments. It
uses a 64 KiB range, replaces the inclusive LLC with the single-transaction forwarding `CHIHNF`,
and terminates the native memory boundary directly in an on-chip, line-capable
`CHIRam`. Its RV64 instruction and data caches are each explicitly 32-set,
one-way direct-mapped caches with 2 KiB of line storage; SingleCoreRV5StageSoC's larger
L1 defaults are described [above](#singlecorerv5stagesoc).

`MiniRV5StageSoCParams` owns its `CHIRamParams`; `SingleCoreSoCParams` instead
consumes an external `CHISubordinateServiceParams` through its shared system
parameters.
The SingleCoreRV5StageSoC simulation harness selects the DPI memory implementation.
Neither shape imports or instantiates another SoC. They share
[`populate_single_core`](one-hart/system.rhdl), which instantiates components
directly in its caller without an intermediate `fabric/` or `system/` module.
TiledSoC keeps its independent tile and mesh composition. See the
[development guide](DEVELOPING.md#architecture-and-ownership) for shared source ownership.

## TiledSoC

TiledSoC exposes one author configuration and privately derives its network and
hardware parameters during elaboration:

```mermaid
flowchart LR
  Config["TiledSoCConfig<br/>layout, NodeIDs, memory, LLC, and timebase intent"]
  Compile["private compiler<br/>placements, routes, and component parameters"]
  RTL["TiledSoC(config)<br/>structural RTL composition"]

  Config --> Compile --> RTL
```

The author-facing layout uses rows in visual north-to-south order and supports
compact runs of like tiles:

```rhm
def layout = tile_grid:
  row [llc(4), memory]
  row [host, device_home, aclint, plic, uart]
  row [hart(4), transit]
  row [hart(4), transit]
```

`TiledSoCConfig` combines that immutable `TileGrid` with `TiledNodeIds`,
`StripedMemory`, `LLCGeometry`, a `RiscvHartImplementation`, `SoCClockConfig`, the boot
configuration, and the CHI flit parameters. The public
`TiledSoC(config)` circuit accepts this author value directly. The
author value can be varied immutably with `config with (field = value)`, which
reruns all tile, memory, LLC, and core-profile validation. The private
compiler derives mesh coordinates, occurrence ordering, endpoint IDs, CHI
relationships, routes, the shared physical-link manifest, and all component
parameters in one pass. There is no public intermediate TiledSoC plan or
second compiled configuration for authors to manage. The default
[`configs/tiled-rv5stage.rhdl`](configs/tiled-rv5stage.rhdl) supplies the repository's
default 5x4 RV5Stage config; other
rectangular layouts use the same entrypoint when they satisfy the tile-count
invariants. Exactly one `memory` tile owns the external memory channel.
The `tiled8core` selector uses this eight-hart layout. `tiled4core` omits the
second hart row, yielding a 5×3 mesh with four harts and one transit tile.
Both selectors support all three core implementations and the four RV64 ISA
presets, retaining the same four LLC slices, cache geometry, memory map, and
device policy. Litmus testing uses `tiled4core`; eight-hart benchmarks use
`tiled8core`.
`StripedMemory(~base: ..., ~size_bytes: ..., ~stripe_bytes: ...)` specifies
total architectural capacity independently of the number of LLC slices;
striping selects the owning LLC, not separate physical memory banks.

The package lives under [`tiled-soc/`](tiled-soc/): `main.rhdl` is the public
entrypoint, `layout.rhm` owns the immutable configuration and macro-phase
tile-grid language, `compile.rhdl` owns private derivation, `time.rhdl` owns
the rotating platform-time stream, and `tiles/` owns the concrete tile
implementations.

The default layout places eight `HartTile`s in the lower two rows, five
service routers in the middle row, and four `LLCTile`s plus one `MemoryTile`
in the upper row, with two transit tiles completing the rectangular mesh.
The middle row contains the external host RN-F, a `DeviceHomeTile` with both
sides of the shared HN-I, an `AclintTile`, a `PlicTile`, and a `UartTile`. The HN subordinate
side reaches all five device SN-Is through the same CHI mesh rather than direct
wires. The system allocates 16 RN-F NodeIDs for the eight L1I/L1D pairs, eight
RN-I NodeIDs for
uncached device traffic, one host RN-F, four HN-Fs, one HN-I, one external SN-F, one
boot-address SN-I, one BootROM SN-I, one ACLINT SN-I, one PLIC SN-I, and one UART SN-I. The BootROM and boot-address register (default NodeID 56) are colocated with
the device Home and use that router's composable local SN attachments.

One 1 GiB memory channel covers `0x80000000` through `0xbfffffff`, with
64-byte cache-line striping across the LLCs. Each LLC tile contains a 16-set,
four-way cache, giving 4 KiB per slice and 16 KiB of aggregate inclusive LLC capacity. One shared
physical-region table maps successive lines to successive HN-Fs and derives
the CHI Home map. Each LLC indexes its sets with the dense per-slice projected
address while retaining the complete global line address as its tag. Its
subordinate port rejoins the same CHI mesh and sends unchanged global addresses
to the single memory SN-F (default NodeID 48). There is no backing RAM or
address-compacting adapter inside an LLC tile. The 16 coherent requester endpoints
plus the host RN-F connect to all four HN-Fs, while the eight instruction
endpoints, eight uncached requester endpoints, and host RN-F connect to the
device HN-I. Its subordinate side connects to all five SN-Is.

Each tile owns one `CHIRouter`, containing independent REQ/RSP/SNP/DAT
`SimpleRouterFamily` instances and site-keyed CHI adapters. Every hart tile
uses one shared RTL specialization per selected implementation, every LLC tile uses another, and the
service row adds one `DeviceHomeTile`, one `AclintTile`, one `PlicTile`, one `UartTile`, and
one `HostTile` specialization. Their implementations and parameter contracts
live under [`tiled-soc/tiles/`](tiled-soc/tiles/). The parent drives one constant
identity bundle per occurrence containing its router site, hart ID, endpoint
NodeIDs and striped service base; tiles contain no system-wide
identity table or runtime routing-mode selector. A `HartTile` attaches one
selected hart's instruction RN-I, data RN-F, and uncached RN-I ports. A
`LLCTile` attaches both sides of one `CHIInclusiveHNF`. `LLCGeometry` selects
one through 64 transaction slots per slice and defaults to eight. The `MemoryTile`
exports `TiledSoC.memory`, a single `CHISNChannels` port in the `icn` role.
Its external SN-F must support one-byte through 64-byte `ReadNoSnp`,
`WriteNoSnpFull`, and `WriteNoSnpPtl` transfers, with DBID-associated write data
and responses routed to the originating Home. Arbitration and return routing
use the existing CHI fabric; LLC-local TxnIDs need not be globally unique.
This is a memory-controller-facing protocol boundary, not a DDR controller or PHY.
The simulation harness supplies one sparse `CHIDPIMemory`; a hardware integrator
supplies the off-chip memory controller. The device HN-I is reachable through
the instruction RN-I, uncached RN-I, and host routes. The
ACLINT computes the MSIP and MTIP vectors centrally, and a standard
`StateChangeSource` emits only changed `(hart, interrupt-state)` entries. Its
shared `mtime` value enters a separate narrow ready-valid stream. The default
timebase produces one tick every 100 SoC cycles, and ACLINT emits an update
only for that tick or an `mtime` MMIO write. `TiledTimeSweeper` freezes one
snapshot, uses the standard `Packetizer` to send its four 16-bit framed flits
to each hart in index order, and retains only the newest snapshot that arrives
while a sweep is active.

The PLIC tile similarly converts its per-context levels into changed
`(hart, external-interrupt-state)` entries, preserving machine-before-supervisor
context ordering for every hart. All three streams enter a tiled-platform distribution overlay compiled from the
same mesh placement as CHI. Typed tagged-union messages share one routed beat
format, while time, ACLINT interrupt, and PLIC external-interrupt traffic retain distinct injection and
ejection terminals. Each directed mesh edge carries one narrow one-VC
`VcLink`; ordinary ready-valid backpressure is preserved across every hop.
At each hart, a standard `Reassembler` publishes `mtime` only after its final
flit transfers, and a standard `StateReplica` retains the latest delivered
MSIP and MTIP state; a second `StateReplica` retains MEIP and SEIP independently.
Harts therefore converge on the latest interrupt state
and receive each time snapshot with bounded index-ordered skew without global
interrupt vectors or a 64-bit time bus. This overlay is structurally
independent of CHI routing. The UART tile passes its serial boundary to the
SoC.

Every tile exposes the family's uniform maximum of four incoming and four
outgoing physical links, each bundling the independent REQ/RSP/SNP/DAT
transports. `TiledSoC` alone applies the compiled
`RouterFamilyLinkConnection` manifest and explicitly closes unused edge and
corner slots. There is no whole-network CHI router wrapper under `noc/rtl`;
the separate platform distribution network is owned and composed by
`tiled-soc/` from the generic NoC planning, routing, router, and `VcLink`
pieces.

## Focused validation

Contributor configuration, tile, and hierarchy validation is documented in
[`DEVELOPING.md`](DEVELOPING.md#focused-validation). Executable build, run,
smoke, and lowering workflows belong to the [`sims/` guide](../sims/README.md).
