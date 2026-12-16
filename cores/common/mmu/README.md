<!-- Documents reusable RISC-V translation banks, page-table walking, and cancellation ownership. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Shared RISC-V translation

This package supplies the TLB and page-table walker shared by RV5Stage and
RV2Wide. It implements host Sv39 and nested VS Sv39 / G
Sv39x4 translation, optional Svnapot, and Svpbmt attributes. It is not a
complete core MMU: callers own miss arbitration, replay, architectural
invalidation, final physical permissions, and cache routing.
See [DEVELOPING.md](DEVELOPING.md) for implementation ownership and validation.

## Entry points

```rhdl
import:
  lib("cores/common/mmu/translation.rhdl") open
  lib("cores/common/mmu/tlb.rhdl") open
  lib("cores/common/mmu/walker.rhdl") open

inst itlb(RiscvTranslationTlb(8))
inst dtlb(RiscvTranslationTlb(8))
inst walker(RiscvTranslationWalker(~svnapot: #true))
```

`context.rhdl` exports `RiscvTranslationState(xlen)` for live committed CSR
controls: privilege, MSTATUS, SATP, PBMTE, guest translation, and normal/guest
pointer-mask controls. Both cores publish `translation_state`; their memory
adapters consume `state`. The layout is fixed; core producers supply zero guest
state when H is disabled. The bundle also carries `prefetch_kill`, registered by the CSR owner on a
context-changing commit and asserted with the new controls. It discards staged
hints only; it is neither a handshake nor an architectural TLB invalidation.

Both cores use `RiscvTlbLookupBuilder` to decode their live state once.
`data_lookup(address, access, mode)` defaults to the ordinary MPRV/MPV data
context. An explicit guest mode selects privilege from SPVP, and
`GuestExecuteRead` sets the HLVX permission bit in the lookup key.
Fetch uses `lookup(address, access, privilege, guest)` with the instruction
owner's privilege. `riscv_translation_lookup` also accepts decoded controls
directly. Each caller controls port arbitration and timing.

The caller supplies `RiscvTlbLookup` values, selects misses for the walker's
Decoupled request, and routes its Irrevocable completion to the owning bank's
Valid `RiscvTlbFill`. Hits stay combinational; they never pass through the walker.
`protocol.rhdl` additionally provides host-only request/result and PTE-memory
types. `RiscvTlb` and `RiscvPageTableWalker` project host-only ports onto the
same implementations, without additional translation storage or sequencing.
The host-only TLB adapter uses a fixed zero root identity; its caller must
invalidate on address-space changes. Use the full lookup interface to tag roots.

## Translation contract

Illustration of the reusable components and caller-owned composition:

```text
lookup -> ITLB / DTLB -> hit or permission fault
              |
             miss -> caller arbitration -> shared walker -> owning TLB fill
                                              |
                                    one physical PTE read at a time
```

`RiscvTlbLookup` captures the virtual address, access class, virtualization,
execute-read intent, and `RiscvGuestTranslationContext`. Its `vs_*` fields
describe SATP/S-mode state for host accesses and VSATP/VS state for guest
accesses; host requests disable G translation. `RiscvTlbMapping` preserves the
original address/access, physical address, independent VS/G leaves, page size,
and exact guest-fault provenance. `riscv_translation_fault_cause` selects the
instruction/load/store exception from the original access, not an implicit PTE
read. Physical PMA/PMP checks and effective attribute routing remain outside.

Each `RiscvTranslationTlb` has a power-of-two entry count, default eight, with
one bank shared by host and guest mappings. Host mappings cover 4 KiB, 2 MiB,
1 GiB, and optionally 64 KiB NAPOT pages. Guest mappings retain composed 4 KiB
translations and the guest physical page. The default `TlbRootPolicy.Tagged`
distinguishes both roots as well as host/guest state, modes, PBMTE, and HS MXR.
Demand hits recheck current privilege,
SUM/MXR, access class, and A/D permissions; VS denial precedes G denial.
HS MXR changes miss because entries do not retain implicit-PTE permission proofs.
Bare translation bypasses the bank and reports address overflow separately.

RV5Stage and the superscalar harts own invalidation on every SATP, VSATP, or
HGATP write and prevent older walks from refilling either bank. They therefore
select `~root_policy: TlbRootPolicy.GuestEpoch` with H: all non-root tag checks
remain, including host/guest identity across privilege switches without a fence.
Without H they use `HostEpoch`, which accepts only host Sv39 fills and stores
27 VPN bits after full-address canonicality checks. Neither integrated policy
stores root PPNs in the entries. Walks still use the actual roots.

Both host-only and guest-capable banks accept `~physical_address_width`, the
width covering every mapped region, including MMIO. A translation beyond
that width still hits: VS and G permission faults take precedence, otherwise
the access faults and no prefetch is issued. Superpages are checked at the
requested offset. This bound applies only to the final physical address,
not the VA or the guest physical page used for fault reporting. Holes within
the bound still require PMA checks. Bare translation is unchanged. The default
width preserves all 56 physical address bits.

`walker.accepted_lookup` exposes the last request that transferred into the
walker. It holds through completion, cancellation, and drain until another
request transfers. It is not a validity signal: use it only with a known owner.
After a fault completes, `walker.held_fault_details` keeps the same full GPA
and explicit-access or page-table-read indication until another request
transfers. A caller that prevents new walks while replay is pending need only
capture the fault class. A failure cached across subsequent walks must keep
its own details.

`route_tlb_fill` pairs a qualified walker completion with that lookup
and sends it to the selected instruction or data bank in the same cycle.
The caller selects the owner, controls completion acceptance, and can use the
returned fill payload to retain a failed walk for replay. Both MMUs use
`RiscvTlbLookup.retained_key` to capture and match instruction failures;
the superscalar MMU also retains data failures. Integrated replay keys and
vector certificates rely on invalidation on every SATP, VSATP and HGATP write
instead of storing the roots. Standalone guest keys compare both root PPNs.
Queued guest walks still capture both roots. Only host-only queued walks
can take their root from SATP at launch.
The walker always accepts a full lookup. By default it checks the request VA
itself. With `~prechecked_va: #true`, the caller also supplies
`request_va_canonical`: on request transfer it must equal the Sv39 canonicality
of that lookup's VA. This lets an arbiter check candidates before selecting
one. It changes neither first-PTE timing nor nested address checks.

Successful fills update a matching entry or replace cyclically. A guest fill
must supply a GPA that fits the G-stage mode: 41 bits for Sv39x4, 56 for Bare.
An out-of-range fill cannot replace an existing mapping. Faults never allocate
and retain their original fault addresses. Whole-bank invalidation wins over a
simultaneous fill, removes global entries, and resets replacement state.
Demand lookup observes pre-edge state; callers order the invalidation against
their pipeline. The separate nonfaulting
probe ignores A/D but requires a common access class permitted by both stages.
When both stages are Bare, bits 63:56 of the input must be zero. A hint outside
the physical address range is dropped before it can reach the cache.
The `prefetch_probe` output groups the hit, fault, physical address, and PBMT
so a caller can select the instruction or data probe as one result. Probe
PBMT applies the G override followed by a non-PMA stage-one override.

## Vector page certification

`vector.rhdl` defines `VectorRange`, `VectorFastCertificate`, `VectorFastCheck`,
`VectorPrecheck`, and `RiscvPageProbe`. These contracts do not depend on a named
core. A complete proof carries both endpoint PPNs and their context/epoch.
A one-page access uses the same PPN twice. Adjacent virtual pages need not
map to adjacent physical pages.

[`VectorCertificate`](vector-certificate.rhdl) implements that fast proof check.
It selects the MEM or WB probe address and access kind. The caller supplies the
demand-permission-checked translation and normal data context. A MEM response
with `needs_last` is only a first-page proof: its `last_ppn` is not a
translation. The continuation uses the original `range.last` virtual address.
Its surviving owner presents it as `candidate` with `finish` in WB. Both
pages must pass the original access's permission, PBMT and full-page PMA
checks; a failed continuation grants no access and does not allocate a walk.
Invalidation suppresses new MEM proofs immediately and advances the epoch at
the edge. For an external WB continuation, consume `last_page` only when
`candidate_current` is also true: same-edge invalidation vetoes it.
The caller owns TLB arbitration, same-cycle WB/invalidation exclusion, and
certificate lifetime so a candidate cannot survive an epoch wrap.

With `~bare: #true`, the same component certifies identity mappings directly
from the request's full 64-bit address; `translation` and `current` are unused
and may be tied to zero. It emits a nonvirtual, zero-context certificate and
validates candidates by epoch alone. Page-PMA permissions and invalidation
timing are unchanged; no truncated physical address may alias mapped memory.

`VectorWindow` in `vector-window.rhdl` checks a caller-provided range spanning
at most two adjacent 4 KiB pages and retains its mappings until release. Its
first page probe is offered in the cycle after accepting the range, using only
captured state; service backpressure may delay transfer, and later changes to
the request cannot affect it. A reversed, wrapping, or more-than-two-page range
returns a false decision without issuing a probe. The page-probe service
may use TLB hits or walks, including a response on a probe's transfer cycle.
A Bare probe checks the original address before narrowing it to 56 bits. An
overflowing endpoint makes the precheck return false. This fallback runs
independently of the MEM fast check. Certification requires cacheable,
idempotent ordinary memory, the requested access permission, and the PMA memory
type. A covering superpage can satisfy both endpoints with one probe. A false
response selects precise per-access execution. The caller owns footprint
eligibility, probe arbitration, translation context stability, and retirement
ordering.

## Walker and memory ownership

One state machine handles ordinary Sv39 and nested translation. Guest walks
save the VS continuation while the same datapath translates each VS PTE address
through G-stage, then translate the final GPA. Both stages may be Bare.
Sv39x4 uses a 16 KiB root and 41-bit GPA. G permissions use U-mode semantics;
HS MXR applies at both stages, while VS MXR/SUM apply to stage one. Implicit
PTE reads retain ordinary read permissions. A/D handling is Svade: missing A,
or missing D for a write-like access, faults rather than updating the PTE.

`RiscvTranslationMemory` offers an address and PBMT for each physical PTE read.
Translated VS PTE reads carry G-stage PBMT; physical G PTE reads use PMA.
The service resolves rejection with `request_access_fault` **on acceptance**,
owing no response for that rejection. Otherwise it owes exactly one
`Valid(Bits(64))` response on that edge or later, with no response backpressure.
At most one read is outstanding. Page faults and physical access faults remain
distinct, including failures encountered while translating an implicit PTE.

`cancel` suppresses request admission and completion immediately. An already
accepted PTE read remains owned and must drain before another walk can begin,
even across repeated cancellation. A stalled completion retains its payload
until accepted or canceled. The caller must forward responses after invalidation;
reset must also reset the memory-service response epoch.
Ordinary speculative recovery may detach a consumer without canceling useful
translation work; that choice belongs to the integrating core.

## Limits and navigation

No Sv32/Sv48/Sv57, hardware A/D updates, ASID/VMID tagging, selective invalidation,
page-walk cache, or concurrent walks are implemented. The host TLB retains
global permissions but whole-bank invalidation removes them too. Svnapot is
opt-in and accepts only the supported level-zero 64 KiB encoding, using one
PTE's permissions without scanning aliases.

Architectural helpers remain in [`riscv/rtl`](../../../riscv/rtl/README.md).
RV5Stage's [`mmu/`](../../rv5stage/mmu/README.md) owns ITLB/DTLB arbitration,
fetch recovery, physical dispatch, split accesses, and vector certificates.
The superscalar [`Sv39 specialization`](../../superscalar/memory/translation-sv39.rhdl)
composes the same shared banks and walker; its
[`memory adapter`](../../superscalar/memory/adapter.rhdl) supplies pipeline timing,
split execution, and physical-response ownership.
