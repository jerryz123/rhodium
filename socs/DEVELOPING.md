<!-- Guides contributors through changing and validating concrete SoC compositions. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing SoC compositions

Read the package [README](README.md) for the public system choices, host and
platform boundary, memory hierarchy, topology, parameters, and deliberate
limits. This guide owns implementation placement and contributor validation.

## Architecture and ownership

The SoC layer composes reusable processors, CHI endpoints and routers, Homes,
devices, address maps, PMA, memory boundaries, and common host/UART interfaces.
It owns concrete NodeIDs, address windows, interrupt wiring, clock/tick policy,
and topology. It must not acquire executable drivers, DPI calls, target
loading, or simulator policy; those belong in [`../sims/`](../sims/DEVELOPING.md).

```mermaid
flowchart LR
  Core["cores<br/>processors"] --> SoC["socs<br/>composition policy"]
  CHI["chi<br/>protocol components"] --> SoC
  NoC["noc<br/>validated plans and routers"] --> SoC
  Devices["devices<br/>reusable peripherals"] --> SoC
  SoC --> Sims["sims<br/>executable harnesses"]
  SoC --> VLSI["vlsi<br/>implementation flows"]
```

Keep reusable component internals in their owning packages. A SoC should
configure and connect those public contracts, not fork their behavior.

Import CHI contracts, NoC adapters, selected Home engines, and SRAM only where
the composition uses them; use defining modules instead of the all-CHI facade.
Shared channel interfaces need only their parameter and channel owners.
Keep shared memory configuration separate from the concrete RAM import and
leave DPI memory to the simulator. See the
[CHI import guide](../chi/README.md#package-boundary-and-import).

Mini, Single, and Tiled are independent host-selected SoC shapes. Each circuit
accepts one immutable config that owns its hart binding. The contract in
`harts/implementation.rhdl` contains no named-core import; adapters in
`harts/rv5stage.rhdl`, `harts/rv2wide.rhdl`, `harts/rv3wide.rhdl`, and `harts/spike.rhdl` supply their implementations.
`configs/selection.rhm` owns typed shape/core/ISA selectors, canonical keys,
and conversion from complete CLI keys. `configs/selections.tsv` is the shared
key-to-axis contract consumed by the typed selector and dependency-light Python
CLI. Moon's local entry points delegate validation to that CLI; they do not parse combined names. `configs/isa-profiles.rhm` authors pure
architectural presets without importing a named core. The core-profile
factories apply independent implementation policy and reject a request they
cannot implement exactly. `configs/resolve.rhm` supplies the selected hart,
shape configuration, software-visible description, and UDB projection.
`configs/hart-selection.rhm` requires an explicit typed ISA alongside shape/core
when entering that resolver; concrete source specializations explicitly select
their preset through the same profile factories. No shape
imports a config or a named core. The shared `one-hart/system.rhdl` owns the
single-router memory map, NodeIDs, external service, CHI derivation, and
`populate_single_core_fabric` helper used by Mini and Single. It emits the
hart, routers and devices, connecting them to a requester-facing endpoint.
Single uses `populate_single_core` to add its inclusive Home and external
memory boundary. Mini instantiates [MiniMemory](mini-soc/main.rhdl), which
owns the forwarding Home, on-chip RAM and their private connection. Keep
their identities and service base inside that boundary. Its [refinement](mini-soc/main.rspl)
executes the Home RTL against the RAM contract. Run
`tools/rspecl-prove check --suite socs/configs/formal.json --case mini-rv5stage-rva23`
after changing this link.

The [SingleCoreSoC transport proofs](single-core-soc/main.rspl) select actual
fixed-site adapters and follow their ejection queue drivers. Keep the CHI
terminal index distinct from the NodeID (the device Home has two roles).
Retain all four plane goals in the [production inventory](configs/formal.json)
and check the `simple-rv5stage-rva23`, `simple-rv2wide-rva23` and
`simple-rv3wide-rva23` formal targets after changing attachment logic.

The adjacent `device_transactions` theorem checks the public device windows
and operation sizes independently of HN-I lookup. Resolve routes by both
NodeIDs and the configured terminal ordinal. Check valid, payload and ready
between each endpoint and its actual adapter on unconstrained pins. The
transport goals own the intervening queues; the device theorem owns the
Home's one-request balance and the four outgoing injector premises. Do not
use a current Home verdict to justify the legality of incoming peer offers.

`SoCBootConfig` contains no XLEN specialization: the common reset program
detects XLEN at runtime and selects its entry load. Image finalization validates
boot addresses against the hart description and embeds its device tree.
The boot-entry register remains 64 bits, with RV32 reading its low word. Preserve
the full physical-address CHI interfaces rather than narrowing the fabric to
the scalar register width. Both cores' `rv32int` and `rv32max` configs exercise
this platform path with the same capability-selected smoke payload and
participate in the same shape/ISA-selected software policy. Keep their common
integer/system architecture shared; only RV32Max adds F and Zve32f.
Simple accepts the same RV32 hart bindings without narrowing its CHI fabric,
boot-entry register, LLC, or external-memory service. Its default RAM window
is `0x80000000..0xbfffffff`; target addresses are zero-extended at the hart's
existing CHI boundary. Keep the config contract tests and executable FESVR
checks for both core bindings when changing this shared composition.
The maximal RV64 presets share one scalar/vector/supervisor definition: `RVA23` enables H
and its dependent guarantees, while `RV64Max` disables hypervisor support.
Preserve the extension and MISA equality checks across those presets after
excluding H and Sha/Sh* declarations. Neither copies another
core's implementation configuration. Mini retains its compact
resources. Spike's executable binding preserves the same selected architecture
and exact vector geometry. Its ACT/UDB projection retains implementation-owned
CSR and vector choices. All SoC Spike profiles explicitly disable PMP, matching
the RV5Stage configs; standalone Spike configurations retain their own PMP policy.
Reference-model limitations are documented by the
[Spike package](../cores/spike/README.md). Do not substitute a scalar profile. The intended
paired-config test inventory belongs in `sims/test-configs.txt`, not in
hardware selection or in a Cartesian product of axes. New ISA enablement and
CI rollout are separate from adding an authored requested architecture.
The lean `RV64IMACB` and `RV64IMAFDCB` presets author only fixed core capabilities,
C, and Sv39, with F/D selected only by the latter. Keep their scalar extension
delta and public ABI checks independent of the maximal presets. Disabled vector
profiles must omit vector geometry from both core bindings and UDB projections.
The helper groups its existing router endpoints in CHI's `CHINoCPorts` view and
passes that view to the typed RN/HN/SN attachment helpers. CHI owns the shared
injection/ejection queue policy; this view adds no circuit hierarchy.
`platform/endpoint-params.rhdl` supplies host descriptions shared with the tiled compiler;
it also narrows hart uncached endpoints to nonsnooping opcodes for the device
Home. The memory Home includes the complete uncached endpoint so coherent
nonallocating accesses can reach normal memory without bypassing coherence.
Exact ICN peers are derived through CHI's `node.icn_peer()` method. Home
parameters obtain subordinate endpoints from their services. `moon run rhodium:check-boundaries` rejects config imports from shared code, imports between peer shapes, and named-core imports from neutral modules.

Resolved snapshots belong in `configs/metadata.rhm`: serialize architecture,
the complete implementation profile, platform parameters, device-tree source,
and UDB projection. Public immutable host parameters use Rhombus expression notation inside a
resolved JSON envelope; XLEN and the architectural projections preserve the
public meaning of private host values. Factory functions are represented
by their resolved attachment parameters; executable changes are additionally
bound by the exact source revision. New configuration fields must enter this
projection and its mutation tests. Keep simulation variants out of the architectural
description; the simulator attestation adds the normal/trace variant.
The resolved `csr_warl` map exports the selected core's static delegation masks
and PMM normalization policy for ACT and embedded Sail. Reuse the shared CSR
bank's configuration for RV5Stage; keep Spike's pinned implementation choices
in its own projection. UDB continues to own HPM event IDs and counter presence.

## Implementation map

| Concern | Owner |
|---|---|
| Architectural host description and device-tree projection | [`description.rhm`](platform/description.rhm) |
| RV5Stage processor profiles | [`core-profiles.rhm`](configs/core-profiles.rhm) |
| RV2Wide shape-owned scalar and RV32/RV64 vector policy | [`rv2wide-core-profile.rhm`](configs/rv2wide-core-profile.rhm), [`rv2wide.rhdl`](harts/rv2wide.rhdl) |
| RV3Wide shape-owned policy and named hart binding | [`rv3wide-core-profile.rhm`](configs/rv3wide-core-profile.rhm), [`rv3wide.rhdl`](harts/rv3wide.rhdl) |
| Typed config selection, architectural presets, and shared resolution | [`selection.rhm`](configs/selection.rhm), [`isa-profiles.rhm`](configs/isa-profiles.rhm), [`resolve.rhm`](configs/resolve.rhm) |
| Source inputs that affect native and ACT configuration snapshots | [`inputs.py`](configs/inputs.py); update the appropriate shared, shape, or core group when changing how host configuration is derived. Include mixed config/RTL files conservatively, but not datapaths used only when a circuit factory is elaborated. |
| Spike processor profile | [`spike-core-profile.rhm`](configs/spike-core-profile.rhm) |
| Shared CHI flit profile | [`fabric-profiles.rhm`](platform/fabric-profiles.rhm) |
| Concrete RISC-V UDB configurations | [`udb.rhm`](configs/udb.rhm) |
| Common RAM/MMIO host boundary | [`host-interface.rhdl`](platform/host-interface.rhdl) |
| One-hart fabric derivation and direct composition | [`one-hart/system.rhdl`](one-hart/system.rhdl) |
| Neutral hart contract, concrete adapters, and config selection | [`harts/implementation.rhdl`](harts/implementation.rhdl), [`harts/rv5stage.rhdl`](harts/rv5stage.rhdl), [`harts/spike.rhdl`](harts/spike.rhdl), [`configs/hart-selection.rhm`](configs/hart-selection.rhm) |
| Core-neutral Mini and Single SoC shapes | [`mini-soc/main.rhdl`](mini-soc/main.rhdl), [`single-core-soc/main.rhdl`](single-core-soc/main.rhdl) |
| Shared host endpoint descriptions | [`endpoint-params.rhdl`](platform/endpoint-params.rhdl) |
| Shared boot-address register, BootROM, ACLINT, PLIC, and UART windows, PMA, Home map, and UART boundary | [`peripherals.rhdl`](platform/peripherals.rhdl) |
| RV5Stage binding for the shared single-core platform | [`single-core-rv5stage-soc.rhdl`](configs/single-core-rv5stage-soc.rhdl) |
| Spike binding for the shared single-core platform | [`single-core-spike-soc.rhdl`](configs/single-core-spike-soc.rhdl) |
| Named compact RV5Stage config | [`mini-rv5stage-soc.rhdl`](configs/mini-rv5stage-soc.rhdl) |
| Tiled public entrypoint | [`tiled-soc/main.rhdl`](tiled-soc/main.rhdl) |
| Tiled layout and authoring form | [`tiled-soc/layout.rhm`](tiled-soc/layout.rhm) |
| Private tiled placement model and configuration compiler | [`tiled-soc/compiled.rhdl`](tiled-soc/compiled.rhdl), [`tiled-soc/compile.rhdl`](tiled-soc/compile.rhdl) |
| Tiled time and interrupt distribution plan and RTL | [`tiled-soc/distribution-plan.rhdl`](tiled-soc/distribution-plan.rhdl), [`tiled-soc/distribution.rhdl`](tiled-soc/distribution.rhdl) |
| Concrete tile implementations | [`tiled-soc/tiles/`](tiled-soc/tiles/) |
| Single external memory-channel router attachment | [`tiled-soc/tiles/memory.rhdl`](tiled-soc/tiles/memory.rhdl) |
| Focused tests | [`tests/`](tests/) and `soc-config-test` in [Moon native checks](../.moon/tasks/native.yml) |

The public `Tiled4Core` and `Tiled8Core` selections resolve through the same
generic `TiledSoC` entrypoint. `tiled4core_soc_layout` supplies one row of four
harts; `default_tiled_soc_layout` supplies two. Keep the four LLC slices,
memory map, cache policy, and device allocation identical when changing these
presets. Tests must check both compiled layouts and all core implementations;
the shared device-tree checks cover all sixteen shape/core combinations.

## Change a composition

1. Identify whether the change is reusable component behavior or concrete
   system policy. Move reusable behavior down to its owning core, protocol,
   NoC, or device package before composing it here.
2. Derive PMA and CHI Home routing from one physical-region description so an
   address cannot enter the fabric with contradictory policy.
3. Keep host RAM access coherent and route device access through the device
   Home using the shared `SoCHostInterface`. Derive host access services from
   the same memory and subordinate descriptions, with per-Home capability
   projections for the shared RN-F. Do not add a simulator mailbox or binary
   loader to synthesizable hardware.
4. For tiled changes, extend the author configuration and private compiler,
   then derive occurrence IDs, routes, family plans, and link assignments once.
   Do not expose a second author-managed compiled plan.
5. Keep routers owned by tiles or subsystems and physical-link connections
   owned by their parent. The generic NoC package does not instantiate a whole
   system wrapper.
6. Test pure configuration and topology compilation at the host level. Test
   connected hierarchy and device/core behavior through the executable
   simulator; do not duplicate it with exact module-name or instance-count
   assertions. Update [README.md](README.md) when observable ports, defaults,
   maps, topology, or supported systems change.

## Focused validation

`tests/udb-test.rhm` owns the independent ratified RVA23 mandatory-declaration
oracle. Keep it independent of config construction and core projection lists:
it must detect a consistently omitted requirement, not only differences between
two generated views. It checks every RVA23 shape/core config, required versions
and parameters, and mutation cases that remove each mandatory declaration.
Opcode-free supervisor guarantees belong in hart/device-tree and UDB capabilities,
not assembler flags; the pinned Spike parser must accept their published names.
Behavioral evidence remains with each core and the SoC memory-map validation.

Tiled LLC subordinate ports share the existing CHI fabric with requester and
device traffic. Compile one `CHISNConnection` from each Home to the single
memory site, preserving global addresses and Home source IDs. The generic
`StripedAddressLayout` supplies LLC indexing and ownership without a CHI address
projector dependency or downstream RTL adapter. The external service owns transfer support; the simulator derives
its DPI memory configuration from that service and the architectural capacity.

Run SoC configuration and topology-compilation tests from the repository root:

```sh
moon run rhodium:soc-test
```

This target also generates native DTBs for the Mini, Single, and Tiled shapes
with RV5Stage, RV2Wide, RV3Wide, and Spike harts,
round-trips their inspection DTS through `dtc`, and checks architectural
properties with `fdtdump` and `fdtget`. It also checks that the same native DTB
bytes are finalized into each SoC's BootROM image. Generated artifacts remain
temporary.

The device-tree checks resolve UART interrupt-parent phandles and verify every
PLIC context against its hart's interrupt controller. Preserve context list
order: it identifies the PLIC's MMIO context indices, not a sortable CPU list.
The executable simulator smoke exercises UART TX-empty assertion, both hart-zero
external interrupt inputs, M/S claim arbitration, completion, and rearming.

The DTB subprocess uses `tools/run-racket.sh`: local runs rebuild changed
dependencies, while CI reuses its verified exact-commit bytecode artifact.
Keep this entrypoint in Moon's `compile-fixtures` file group.

`tests/main-memory-test.rhm` checks Ziccif/Ziccamoa/Ziccrse memory-map preconditions in
MiniRV5StageSoC, SingleCoreRV5StageSoC, and TiledSoC. Cacheable regions must be coherent HN-F RAM
with execute, read, write, and atomic permissions and idempotent reads. The
disjoint sparse bank sets must cover all described RAM without gaps; do not
infer coverage from only the first and last address. BootROM and device HN-I
regions are outside these cacheable/coherent main-memory requirements.
MiniRV5StageSoC, SingleCoreRV5StageSoC, and TiledSoC enable Ziccrse. The core profile and UDB tests
check this selection, and `run-device-tree.sh` checks every hart's advertised
extension list. Static PMA checks do not prove eventuality; retain the
[complete-system validation](../cores/rv5stage/DEVELOPING.md#ziccrse-progress-gate)
when changing a validated system's memory hierarchy or scheduling.
The [RV5Stage validation guide](../cores/rv5stage/DEVELOPING.md#focused-validation)
owns the fetch, AMO, and coherence datapath checks and their coverage limits.

Use the package-local target while iterating:

```sh
moon run rhodium:soc-config-test
```

For tiled streaming adapters, run the focused behavioral fixtures:

```sh
FIXTURES='tiled-time tiled-distribution' python3 tools/testing/rsim/run.py
```

These cover stalled time packets, latest-snapshot coalescing, complete timestamp
reconstruction, and independently backpressured time/interrupt routes. Preserve
the one-VC router's explicit availability signals when changing payload adapters.

The host target covers address maps, node policy, layouts, and compiled routing
plans. Connected hierarchy, time distribution, devices, and processor behavior
belong to the executable smoke tests in
[`../sims/DEVELOPING.md`](../sims/DEVELOPING.md).

For execution of the generated host-release ROM, run:

```sh
FIXTURES='rv5stage-io-boot' python3 tools/testing/rsim/run.py
```

This cores-group CI fixture checks entry publication followed by explicit MSIP
release, per-hart MSIP clearing, uncached fetch and data contention, an
unselected secondary hart remaining asleep, and reset using the generated ROM.
