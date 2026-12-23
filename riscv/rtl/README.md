<!-- Defines the dependency boundary and public API of the RISC-V-to-Rhodium adapter. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# RISC-V/Rhodium adapter

`riscv/rtl` is the only bridge from the [pure RISC-V model and ISA catalogs](../README.md)
to hardware. It turns architectural descriptors into public Rhodium values and
reusable circuits without acquiring concrete-core, pipeline, fetch, retirement,
interconnect-topology, CIRCT, or test policy.

Contributors changing this adapter should read
[`DEVELOPING.md`](DEVELOPING.md).

## Find what you need

| Task | Start here |
|---|---|
| Build decode patterns from architectural encodings | [`instruction-pattern.rhdl`](instruction-pattern.rhdl) |
| Extract fields or immediates from a 32-bit instruction | [`instruction-fields.rhdl`](instruction-fields.rhdl) |
| Expand a 16-bit C instruction | [Compressed-instruction expansion](#compressed-instruction-expansion) |
| Define CSR recognition, reads, and writes | [CSR values and state](#csr-values-and-state) |
| Add cycle and retired-instruction counters | [CSR values and state](#csr-values-and-state) |
| Materialize trap, interrupt, PMA, or Sv39 policy inputs | [Privilege, memory, and translation values](#privilege-memory-and-translation-values) |
| Apply RISC-V floating-point representation rules | [Floating-point policy](#floating-point-policy) |
| See runnable decode examples | [Examples and validation](#examples-and-validation) |

## Dependency contract

Adapter modules may import `riscv/model`, `riscv/isa`, public `#lang rhodium`
libraries, and the public HardFloat package. They must not import Rhodium
implementation modules, concrete processors, CIRCT, examples, or tests. The
dependency direction is shown in the [package overview](../README.md#dependency-boundary).

The adapter owns representation conversion and reusable architectural hardware.
Concrete cores own instruction selection, decode outputs, register files,
pipeline and fetch behavior, privilege transitions, CSR policy, scheduling,
execution, and retirement. See [`../../cores/`](../../cores/README.md) for those
integration boundaries.

Dependency enforcement and extension workflow are documented in
[`DEVELOPING.md`](DEVELOPING.md#architecture-and-dependency-boundary).

## Component map

| Module | Public surface | Contract |
|---|---|---|
| [`instruction-pattern.rhdl`](instruction-pattern.rhdl) | `encoding_pattern`, `instruction_pattern` | Convert pure value/care images to typed Rhodium `Pattern`s |
| [`instruction-fields.rhdl`](instruction-fields.rhdl) | `instruction_field`, `immediate_bits`, `instruction_immediate` | Materialize descriptor-owned slices and extended immediates |
| [`compressed.rhdl`](compressed.rhdl) | `CompressedProfile`, `RiscvCompressedExpansion`, `RiscvCompressedExpander`, `compressed_selector_cases` | Recognize legal C encodings and emit canonical 32-bit instructions |
| [`decode.rhdl`](decode.rhdl) | `instruction_cases`, `component_output`, and relation helpers | Build catalog-independent RISC-V decode relations over typed patterns |
| [`csr.rhdl`](csr.rhdl) | `RiscvCsrOperation`, `CsrBank`, `csr_bits`, `csr_bank` | Define CSR operation intent and exact-key CSR recognition, reads, and writes |
| [`vector.rhdl`](vector.rhdl) | `RiscvVectorState`, `vector_type`, `vector_configure` | Define the architectural vector-state value and profile-selected vtype legality; no state storage |
| [`atomic.rhdl`](atomic.rhdl) | `RiscvAtomicOperation`, `RiscvAtomicALU` | Implement reusable RV32/RV64 AMO update semantics |
| [`zihintntl.rhdl`](zihintntl.rhdl) | `RiscvMemoryLocality` | Carry the architectural NTL selector independently of cache policy |
| [`cmo.rhdl`](cmo.rhdl) | `CboManagementOperation`, `CboInvalidateMode`, `CboAccess`, `CboManagementPermission`, and `cbo_*`/`cmo_*` helpers | Host/guest CMO permission, trap classification, invalidate-to-flush conversion, xenvcfg WARL fields, and physical permission |
| [`privilege.rhdl`](privilege.rhdl) | `PrivilegeMode`, `effective_data_privilege` | Shared M/S/U values and MPRV/MPP selection for explicit accesses |
| [`pointer-masking.rhdl`](pointer-masking.rhdl) | `PointerMaskMode`, `PointerMaskControl`, and pointer-mask helpers | RV64 Ssnpm WARL controls and explicit-address normalization |
| [`counters.rhdl`](counters.rhdl) | `RiscvCounterWrite`, `RiscvBaseCounters` | Reusable 64-bit `mcycle` and `minstret` state for RV32/RV64; `retire_count: Bits(2)` counts zero through three instructions, with CSR writes taking priority |
| [`hpm-counter.rhdl`](hpm-counter.rhdl) | `RiscvHpmWrite`, `RiscvHpmCounter` | One RV32/RV64 64-bit event counter with Sscofpmf privilege filtering and sticky overflow; valid events supply `event_count: Bits(2)` (zero through three) |
| [`timer.rhdl`](timer.rhdl) | `RiscvTimerAccess`, `sstc_access`, `sstc_pending` | Stateless Sstc machine/guest denial priority and unsigned wrapping-time comparison; callers own CSR selection, storage, and pending-bit composition |
| [`state-enable.rhdl`](state-enable.rhdl) | `RiscvStateEnableAccess`, `state_enable_access` | Stateless M/H SE and ENVCFG access hierarchy with machine-denial priority; callers own implemented CSR selection, state, WARL masks, and base privilege checks |
| [`trap.rhdl`](trap.rhdl) | `ExceptionCause`, `RiscvExceptionDecision`, `RiscvTrapDecision`, `resolve_riscv_trap`, `exception_cause`, `data_fault_cause` | Type, select, and delegate synchronous exceptions without owning state |
| [`interrupt.rhdl`](interrupt.rhdl) | `RiscvInterrupts`, `resolve_riscv_interrupt`, `interrupt_cause_bits` | Materialize pending bits and standard M/S priority and delegation without owning state |
| [`pma.rhdl`](pma.rhdl) | `RiscvPhysicalMemoryAttributes`, `RiscvPhysicalMemoryRegion`, `RiscvPhysicalMemoryMap`, `RiscvPhysicalMemoryLookup` | Validate host-authored regions and perform hardware access lookup |
| [`sv39.rhdl`](sv39.rhdl) | `Sv39Access`, `Sv39Pte`, `Sv39Translation`, and `sv39_*` helpers | Materialize Sv39 geometry, demand permission, and A/D-independent prefetch permission as typed hardware |
| [`svpbmt.rhdl`](svpbmt.rhdl) | `PageMemoryType`, `RiscvMemoryAccessAttributes`, and `resolve_memory_attributes` | Resolve per-access memory attributes independently of physical permissions and coherence routing |
| [`floating-point.rhdl`](floating-point.rhdl) | `FloatSignOperation`, `RiscvRoundingMode`, Zfa immediate constants, and `riscv_*` helpers | Apply RISC-V policy around HardFloat values |

## Decode descriptors

### Guest execution and fault context

[`privilege.rhdl`](privilege.rhdl) separates nominal U/S/M privilege from
virtualization in `RiscvExecutionContext`; `RiscvTrapTarget` names M, HS,
and VS trap destinations. Trap and interrupt decisions carry that typed
`target`, rather than a supervisor Boolean. [`hypervisor.rhdl`](hypervisor.rhdl) provides
S-to-VS CSR substitution and two-level synchronous delegation.
`effective_data_context` applies MPRV/MPP to ordinary data accesses and, on RV64 H,
selects the effective virtualization state using MPV. `guest_data_context` applies
the SPVP override for an explicit guest load or store.
`RiscvGuestMemoryAccess` distinguishes ordinary execution-context accesses,
explicit guest accesses, and HLVX execute-permission reads. This intent is not
a physical cache operation: HLVX remains a load for fault classification.
`interrupt.rhdl` provides `resolve_riscv_hypervisor_interrupt` for the RV64,
GEILEN=0 baseline: physical M/HS and injected VS sources, destination-first
priority, global enables, and VS cause renumbering. It allocates no CSR state
and includes no AIA or timer-comparator mechanism.
`RiscvGuestFault` carries captured GVA provenance, the original GPA, and
explicit-access versus implicit VS page-table-read provenance. The CSR consumer
gates it with the trapping instruction, shifts GPA by two for xTVAL2/HTVAL,
and uses the RV64 page-table-read pseudo-instruction for xTINST.
It does not perform translation or allocate architectural state.

`RiscvGuestTranslationContext` captures effective U/S guest privilege, typed
VS Bare/Sv39 and G Bare/Sv39x4 modes, roots, and per-stage permission controls.
`sv39x4_address_valid` and `sv39x4_vpn` provide unsigned 41-bit GPA validation
and the widened root index. The enums describe supported translation modes,
not the raw SATP/HGATP CSR encoding. Saved walker continuations and completion
ownership belong to the consuming core, not this adapter.

### Patterns

[`instruction-pattern.rhdl`](instruction-pattern.rhdl) converts either an
`InstructionEncoding` or an `InstructionSpec` to a Rhodium `Pattern` with the
descriptor's exact width, value, and care mask. The conversion is catalog
independent, so 16-bit compressed encodings and 32-bit RV32/RV64 encodings use
the same boundary.

Generic case grouping, output patterns, valid-tagged partial mappings, and
hardware decode generation remain owned by
[`rhodium/std/decode`](../../rhodium/std/README.md#typed-decode). The RISC-V
adapter supplies architectural input patterns; it does not define generated
control signals.

### Fields and immediates

[`instruction-fields.rhdl`](instruction-fields.rhdl) turns pure `BitField` and
`ImmediateLayout` descriptors into hardware slices and concatenations.
`instruction_field` requires the described field to fit a 32-bit input word.
`immediate_bits` reconstructs the descriptor's exact immediate width, including
implicit zeros, while `instruction_immediate` sign- or zero-extends it to a
caller-selected width that is at least the layout width.

Architectural placement therefore remains defined once in `riscv/model`;
consumers select a descriptor instead of copying slice maps.

## Compressed-instruction expansion

[`compressed.rhdl`](compressed.rhdl) defines the combinational
`RiscvCompressedExpander(profile)` circuit. Construct the profile with
`CompressedProfile(xlen, floating_point, compressed_extensions, names)`,
where `names` lists supported canonical instructions. The same immutable
profile selects the catalog for the [cycle spec](compressed.rspl).
The input is `Bits(16)` and
its `RiscvCompressedExpansion` output contains `valid: Bool` plus the canonical
`instruction: Bits(32)` for the existing 32-bit decoder.

`ZcaCompressedExtensions` always selects only the XLEN-appropriate Zca
catalog. `CCompressedExtensions` selects this exact architectural composition:

| `XLen` | Floating-point profile | Included compressed catalogs |
|---|---|---|
| `XLen.X32` | `None` | RV32Zca |
| `XLen.X32` | `F` | RV32Zca + RV32Zcf |
| `XLen.X32` | `D` | RV32Zca + RV32Zcf + RV32Zcd |
| `XLen.X64` | `None` or `F` | RV64Zca |
| `XLen.X64` | `D` | RV64Zca + RV64Zcd |

The circuit derives its selector relation from the pure descriptors and lowers
their nonzero-field and nonzero-immediate legality constraints into disjoint
accepted input patterns before hardware decode,
validates their required targets against the supplied canonical 32-bit
instruction names, and materializes their target operand and immediate
bindings. Optional Zcb descriptors are selected from the same target catalog,
implementing Zbb, Zba, and M/Zmmul prerequisites without duplicating feature
flags. Optional Zcmop descriptors then occupy the C.LUI zero-immediate holes
without a priority decoder. An unmatched, reserved, or unsupported
encoding deasserts `valid`. Its selector is a
synthesis don't-care, so consumers must ignore the instruction bits.
The [cycle spec](compressed.rspl) checks `valid` on every encoding and the
instruction on valid encodings. For simulation, it reproduces rsim's
zero selector and therefore the first descriptor's expansion on a miss.
Architectural hints that the pure catalog accepts remain valid and expand
to their canonical no-effect base
instruction. There is no parallel operation enum or handwritten opcode table.

The standard decode library's `overlay_decode_cases` helper supports extensions
that redefine only part of a broader fallback encoding. It subtracts explicit
override input sets from fallback rows, returning one disjoint relation. Core
decode therefore need not depend on row priority when an extension assigns
architectural behavior to an existing hint or fallback region. Import the
standard helper directly for MOP and other decode overlays.

The [pure-model guide](../README.md#compressed-instruction-expansion) explains
the shared host and hardware expansion path.

## CSR values and state

[`csr.rhdl`](csr.rhdl) converts a pure `CsrId` to its typed `Bits(12)` address.
The `csr_bank` form defines each implemented identifier once and derives:

- `recognized`, true only for a listed exact key;
- `read_value`, selected from a required nonempty entry list with a caller-owned
  default;
- `write(value)`, which dispatches only to entries that accept writes.

`storage` entries read and directly replace state, `read` entries are constants
or write-ignored views, and `csr` entries provide custom read/write behavior
for aliases and WARL masking. `read_all IDs: value` assigns one read value to
each identifier in a host list of `CsrId` values, with writes ignored. For
example, `read_all MachineHpmCounterIds: Bits(width)(0)` describes the permitted
zero-valued HPM counter bank without allocating registers. Grouped entries
participate in the same duplicate-identifier checks as individual entries;
the caller still owns architectural read-only and privilege checks. The pure ISA
package continues to own identifier names and numeric addresses.

[`counters.rhdl`](counters.rhdl) implements 64-bit `mcycle` and `minstret` state.
RV32 writes preserve the untouched half; an explicit machine-counter write has
priority over the same instruction's implicit increment. The integrating core
supplies the precise `retire_count: Bits(2)` (zero through three) and owns CSR recognition, privilege and
`counteren` gating, and the platform `time` source.

[`hpm-counter.rhdl`](hpm-counter.rhdl) implements one 64-bit counter and
selector with [Sscofpmf](https://docs.riscv.org/reference/isa/v20260120/priv/sscofpmf.html)
filtering. Its `event` is a `Valid(RiscvExecutionContext())`: the caller selects
the event, its `event_count: Bits(2)` (zero through three), and its actual execution context, not an effective memory
privilege. `inhibit` suppresses counting independently of the mode filters.
The `hypervisor` specialization enables separate VS/VU filters; otherwise
those selector bits read zero and virtualization is ignored.

`counter_write` takes `Valid(RiscvHpmWrite(xlen))`: RV32 adds a `high`
field and preserves the untouched half; RV64 writes the whole register.
`selector_write` takes `Valid(Bits(64))`, so the caller can merge RV32 half-writes
and legalize the complete event encoding atomically. Either write suppresses the same-cycle event, and simultaneous
writes update both registers. Selector bits 57:56 are zero; bits 55:0 retain
the caller's implementation-defined event encoding. The caller legalizes
unsupported encodings and supplies no events when counting is disabled.

Hardware wrap sets sticky `OF` and produces a same-cycle `overflow` pulse
only if `OF` was clear. Counting continues with `OF` set. Counter writes
neither set nor clear `OF`; selector writes can rearm it without producing
overflow. Reset clears both registers. As with other synchronous event ports,
consumers ignore events during reset.

The integrating core owns counter numbering, event selection, CSR permissions,
`scountovf` projection, and interrupt-pending storage. This standalone block
does not itself advertise Sscofpmf. The optional
[RV5Stage integration](../../cores/rv5stage/README.md) owns that claim.

## Privilege, memory, and translation values

[`pointer-masking.rhdl`](pointer-masking.rhdl) implements the
[ratified pointer-masking transformation](https://docs.riscv.org/reference/isa/v20260120/priv/zpm.html).
`user_pointer_mask_control` selects `senvcfg.PMM` for effective U-mode accesses
(including MPRV), with MXR suppressing masking even in Bare mode.
`hypervisor_pointer_mask_control` extends this policy to effective VS/VU and
explicit HLV/HSV accesses, using `henvcfg.PMM`, shared `senvcfg.PMM`, and the
U-mode explicit-access override `hstatus.HUPMM`. HLVX and either effective
HS/VS MXR disable guest masking. The active SATP/VSATP mode determines the
address transformation; HGATP does not turn a guest-physical address into a
virtual one. CSR owners combine `pointer_mask_hstatus_fields` with other
HSTATUS fields and capture the selected control with each operation.
`apply_pointer_mask` replaces the upper 7 or 16 bits with zeros for physical
addresses or the next bit's sign for virtual addresses; disabled mode and
RV32 preserve the address. Remaining canonicality and permission checks belong
to the downstream translation and memory system.

`pointer_mask_envcfg_fields` returns only PMM bits, allowing CSR owners to
combine it with other `senvcfg` fields. Reserved PMM=01 normalizes to disabled;
PMM=00/10/11 select PMLEN=0/7/16. `PointerMaskMode` owns these encodings;
the pure `EnvcfgPMM` field descriptor lives in [`../isa/csr.rhm`](../isa/csr.rhm).
Apply masking once to explicit memory effective addresses, including prefetches,
atomics, FP memory operations, and CMOs. Do not apply it to instruction fetch,
implicit PTE accesses, branch targets, or software CSR values. Hardware address
faults must retain the transformed address for `xtval`.

[`../isa/trap.rhm`](../isa/trap.rhm) declares `ExceptionCause` once using the
host-safe `hardware_enum` API. [`trap.rhdl`](trap.rhdl) reexports that same type;
host configuration and RTL use identical member constants without conversion.
Synchronous fault paths and `RiscvExceptionDecision` carry this enum independently
of XLEN. Validity is separate: cause zero means instruction-address misalignment,
not absence of a fault. Only architectural CSR or observation boundaries pack
causes into bits. `RiscvTrapDecision` carries an XLEN-wide cause image after
exception/interrupt arbitration, including the interrupt bit when applicable.
[`interrupt.rhdl`](interrupt.rhdl) keeps interrupt selection separate from the
exception enum. These adapters own no registers or retirement boundary; concrete
cores own CSR storage, privilege transitions, sampling, and the precise commit point.

`data_fault_cause(store, ~page_fault: ..., ~guest_page_fault: ...)`
selects a `ExceptionCause`, prioritizing guest-page, then page,
then access faults. It does not determine whether a fault occurred. Callers
qualify the flags, retain the faulting address, and order retirement themselves.

[`pma.rhdl`](pma.rhdl) defines stable host parameters for nonoverlapping
physical-memory regions and their read, write, execute, cacheable, atomic,
device, and read-idempotent attributes. Cacheable regions cannot also request
device-memory transaction semantics. `RiscvPhysicalMemoryMap.lookup(first,
last)` accepts arbitrary-width hardware addresses, rejects high bits outside
the configured physical width, and reports attributes only when both endpoints
lie in the same region. A transfer therefore cannot straddle PMA regions.
The host property `executable_address_width` bounds the highest possible byte
address in any executable region, irrespective of cacheability. It returns
zero when no executable address needs a set bit; it is not a permission check.
`cacheable_address_width` gives the analogous bound over the union of data-
and instruction-cacheable regions, regardless of execute permission.
The optional `~instruction_cacheable` attribute defaults to `cacheable` and
independently permits instruction-cache allocation. Opting in while data
caching is disabled requires readable, executable, read-idempotent, read-only,
non-atomic, non-device memory. The integration must guarantee that this ROM
remains immutable; read-only CPU permissions alone do not prevent external
mutation. This attribute does not change data-access or coherence policy.
The optional `~cache_block_zero` attribute defaults to false and explicitly
permits cache-block zero accesses independently of cacheability. Callers must
also check write permission and pass the complete aligned block range to
`lookup`. Interconnect routing and Home ownership remain outside this adapter.

[`sv39.rhdl`](sv39.rhdl) materializes the pure Sv39 constants as typed PTE,
access, translation, canonical-address, VPN, leaf, structural-validity,
superpage-alignment, permission, prefetch-permission, and physical-address
helpers. `sv39_prefetch_permission_valid` accepts the union of fetch, load, and
store permission under current privilege, `SUM`, and `MXR` while deliberately
ignoring `A` and `D`. Page-table walk
state, TLB organization, replacement, faults, and processor integration are
not part of this reusable combinational layer.

`Sv39Pte()` separates the N bit, PBMT field, and remaining reserved bits.
`sv39_pte_structurally_valid(pte, ~pbmte: enabled)` accepts NC and IO only on
leaf PTEs with PBMTE enabled; reserved PBMT, non-leaf overrides, and other
reserved bits remain faults. The default PBMTE is false. Svnapot is separately
opted into with `~svnapot: #true` and the current `~level`: N=1 is legal only
on a level-zero leaf with PPN[3:0]=8, encoding a 64 KiB mapping. It faults by
default. See the [Svnapot 1.0 rules](https://docs.riscv.org/reference/isa/v20240411/priv/svnapot.html).

`Sv39PageSize` distinguishes 4 KiB, 64 KiB, 2 MiB, and 1 GiB mappings from
walker levels. `sv39_page_size` and `sv39_base_ppn` normalize a validated leaf;
`sv39_same_page` compares mapping coverage, and `sv39_physical_address` combines
its base PPN with the virtual offset. Validation must precede these helpers.

[`svpbmt.rhdl`](svpbmt.rhdl) implements the
[Svpbmt 1.0 attribute rules](https://docs.riscv.org/reference/isa/v20240411/priv/svpbmt.html).
`resolve_memory_attributes(physical, pbmt)` takes a validated page type and
returns data/instruction cacheability, read idempotency, strong ordering, and
memory/IO fence classification. NC and IO disable both forms of caching;
changing between physical IO and main memory selects both fence domains.
Unmapped physical accesses return inactive attributes. The original physical
lookup remains authoritative for mapping, permissions, atomic capabilities,
and Home selection: this helper neither grants access nor implements a cache
or transport policy. `svpbmt_envcfg_fields` preserves only PBMTE for enabled
RV64 implementations; disabled and RV32 specializations return zero.
`compose_page_memory_type(stage_one, stage_two)` applies the non-default
stage-one override after the stage-two override; callers supply PMA for Bare
stages. It does not combine permissions or change either stage's fault class.

`Sv39Pte()` uses the 64-bit PTE encoding as its packed representation. Convert
raw `Bits(64)` with `raw.into(Sv39Pte())`; use `pte.as_bits()` to recover the
encoded bits. These conversions preserve the bit pattern and do not validate
the PTE; structural and permission checks remain separate.

### Cache-block permissions

[`cmo.rhdl`](cmo.rhdl) separates CSR permission from translation and physical
permission. Its `cbo_management_permission` helper takes **current** M/S/U
execution privilege as `user_mode` and `supervisor_mode` (both false means M),
not MPRV's effective data privilege. M bypasses xenvcfg restrictions; S obeys
menvcfg; U obeys both menvcfg and senvcfg. CBIE enables invalidate or converts
it into a flush, with either applicable flush setting taking precedence.
CBCFE gates clean/flush independently of CBIE. A false `~zicbom` denies all
three instructions even in M-mode. Optional `~virtualized` and `~henvcfg`
arguments add VS/VU policy. The result's `access: CboAccess` distinguishes
Allowed, IllegalInstruction and VirtualInstruction. M denial wins; HS denial
or VU's senvcfg denial is virtual. All applicable CBIE Flush settings participate
in conversion. Shared senvcfg is software-switched, not banked by this helper.

`cmo_envcfg_fields` returns only the implemented CBIE/CBCFE/CBZE fields for
RV32 or RV64. It maps reserved CBIE=10 writes to 00 and zeros fields for
disabled extensions. It does not gate writes to one xenvcfg based on another;
the hierarchy applies at instruction execution. Callers merge any other
implemented xenvcfg fields separately. `cbo_zero_permission` returns `CboAccess`
for the corresponding hierarchical CBZE rule, with the same guest arguments.

`Sv39Access.CacheManagement` uses the **effective data-access privilege**,
SUM, and MXR. It permits load or store access, requires A, and ignores D.
As with the other access classes, PTE validity and leaf structure are checked
separately. `cbo_management_physical_permission` accepts a mapped block with
read or write permission regardless of cacheability, device classification,
atomic support, or CBO.ZERO capability. Supply the complete aligned block to
the physical-map lookup; PMP permission remains a separate caller check.

The integrating core must retain the typed instruction-denial classification.
Translation and physical denials use the store page/access fault classes
(including guest-page faults when appropriate). Keep the original rs1 value for tval, align only the maintenance
address, and do not generate an alignment exception. These helpers neither
issue a transaction nor enable Zicbom in a processor profile. RV5Stage's
[opt-in integration](../../cores/rv5stage/README.md#cache-block-management)
owns decode, precise retirement, and CHI execution. See the
[CMO specification](https://docs.riscv.org/reference/isa/unpriv/cmo.html).

## Floating-point policy

[`floating-point.rhdl`](floating-point.rhdl) translates between HardFloat types
and RISC-V architectural conventions. It owns canonical NaNs, NaN-box creation
and validation, invalid-box substitution, static and dynamic rounding-mode
selection, exception-flag mapping, raw moves, classification, sign injection,
and the specified min/max NaN and signed-zero behavior.

HardFloat owns arithmetic implementation. A concrete processor owns its FP
register file, `fcsr` state, decode, scheduling, execution-unit composition,
writeback, and retirement.

## Examples and validation

The executable adapter examples are
[`../../examples/riscv/instruction-pattern.rhdl`](../../examples/riscv/instruction-pattern.rhdl)
and
[`../../examples/riscv/instruction-fields.rhdl`](../../examples/riscv/instruction-fields.rhdl).

From the repository root, run the focused pure-model, catalog, adapter,
compressed-expansion, and boundary checks with:

```sh
moon run rhodium:riscv-test
```

The focused test inventory and adapter-change workflow are in
[`DEVELOPING.md`](DEVELOPING.md#focused-validation).
