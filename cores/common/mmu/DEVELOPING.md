<!-- Defines shared TLB/PTW implementation ownership, migration invariants, and focused regressions. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing shared translation

Read [README.md](README.md) for the public timing, permissions, cancellation,
and memory-response contract. Follow the [core ownership rules](../DEVELOPING.md)
and [package dependency graph](../../../rhodium/DEVELOPING.md).

## Architecture and ownership

This package may depend on public RISC-V architectural helpers and Rhodium/Flow,
never named-core configuration, payloads, vector state, or cache arbitration.
RV5Stage owns its integrating MMU; another core must supply its own miss and
retirement policy rather than import that integration.

Keep one TLB implementation for host and composed guest entries and one walker
with a saved VS continuation. The host adapters are projections, not alternate
hardware. Pure PTE geometry, permissions, and PBMT helpers stay in `riscv/rtl`;
entry storage, replacement, walk frames, and response ownership stay here.

## Implementation map

| File | Responsibility |
|---|---|
| `protocol.rhdl` | Host-only request, leaf result, and PTE-memory contracts |
| `translation.rhdl` | Host/guest lookup, mapping, fill, typed faults, PBMT-aware memory, host projections |
| `context.rhdl` | Guest intent wrapper for native requests, live architectural translation state, and stateless host/guest lookup construction |
| `udb.rhm` | Bare/Sv39 and guest translation modes and identifier capacities, excluding pipeline fault-precision claims |
| `vector.rhdl` | Core-neutral range certificates, context identity, and page-probe interfaces |
| `vector-certificate.rhdl` | Fast-proof PMA/translation checks, certificate construction, and context/epoch validation |
| `vector-window.rhdl` | Two-page certification and pinned mappings; failed proof selects precise fallback |
| `tlb.rhdl` | Associative bank, current permission checks, probes, refill, and host-port adapter |
| `walker.rhdl` | Host/nested traversal, PTE validation, saved VS frame, cancel/drain, host-port adapter |
| `tests/translation-service.rhdl` | Test-only serialized driver joining lookup and walking |

## Change workflow

Preserve these invariants when extending the components:

- `RiscvTranslationState` carries live CSR controls without defining capture or
  cancellation. Superscalar keeps its whole-state prefetch comparison; RV5Stage
  retains effective privilege, SATP, SUM, and MXR comparisons plus its existing
  explicit flushes. Its unused pointer-mask fields do not create a new MMU mask
  stage: RV5Stage still captures them in Decode and applies them in EX.
- Permission results are not cached: demand hits recheck current controls.
  Probes ignore A/D, but must find the same allowed access class at both stages.
- Mapping page size is separate from traversal level. On a successful host
  Sv39 leaf, replace the current table PPN with the raw leaf PPN. Build the
  held physical address from that PPN, the captured page size, and the accepted
  VA's offset. A host fault returns zero, not a stale table address. Composed
  guest results use a 4 KiB mapping size: on the final G leaf, store the
  resolved PPN (including superpage offset bits from the GPA) in the active
  frame. On final Bare success, store the page of the full-width checked
  address there instead. Both append the accepted VA's byte offset.
- Capture all context at walk admission. Later live requests cannot change a
  pending PTE's permission checks, PBMT, or completion provenance. The walker
  uses its accepted lookup for host and VS traversal, G-only walks, and the
  original VA and access kind on completion. Prewrite the candidate root
  frame and default host page fault on every Idle edge. Only a request
  transfer admits the walk; a canceled or invalid offer cannot launch a PTE
  read. Once admitted, no live root may overwrite the frame. A noncanonical
  host request goes directly to Complete. CheckAddress and PTE phases may
  prepare an outcome before it is valid. Only entry into Complete publishes
  it, and its payload must then hold under backpressure. During an implicit
  G walk, form the VS PTE address from the saved table PPN, saved level, and
  accepted VA. Once the VS leaf succeeds, that continuation is dead: overwrite
  its PPN with the resolved VS address bits 55:12 (including superpage offset
  bits). The final G walk appends the accepted VA's low 12 bits. A G-only walk
  uses the full accepted address directly. Reconstruct completion provenance
  from this held state: a VS fault has zero trap GPA, while a G-stage fault
  preserves the full walk address even when the completion PA is zero. The
  active frame holds the final PPN through completion; do not duplicate it
  in the result record or use the live PTE bus to reconstruct it.
   After completion, `held_fault_details` remains valid for that owner until
   the next request transfers: it uses the accepted lookup, phase, and saved
   VS continuation, not the active root or result class prewritten in Idle.
  Use the walker's lookup for fill and fault correlation rather than recapturing
  its request on the same edge. Use
  `RiscvTlbLookup.same_request` to identify a retained failure or an active
  walk. TLB entries use page-size matching and recheck current permissions.
- The active frame drives each physical PTE offer. For an implicit G leaf,
  restore the saved VS level and global bit with the translated table PPN;
  its PTE slot is unchanged and its PBMT comes from that G leaf. With G-Bare,
  restore the frame unchanged and use PMA. Only a Sv39x4 root uses an 11-bit
  slot in a 16 KiB table; all other PTE reads index a single 4 KiB page.
- An accepted PTE owns its reply across cancellation and invalidation. Keep
  Drain separate from Idle; zero-latency responses are valid on acceptance.
- Invalidation wins over refill at the edge. Core-owned flush/retirement
  controls must not feed back through combinational demand-hit qualification.
- Select an epoch policy only when root writes invalidate both banks and cancel
  outstanding walks. Keep the generic bank root-tagged for independent callers.
  Test each architectural root write with an old PTE response in flight;
  a new demand or probe must not see the old mapping. GuestEpoch omits only
  the roots from the match: host/guest identity, modes, PBMTE and HS MXR remain.
- The guest-capable banks store input address bits 40:12. Qualify each port
  using its full address: signed-canonical Sv39 for host/VS paging, unsigned
  41-bit GPA for G-only Sv39x4. Host superpages mask VPN bits by page size;
  composed guest entries match individual 4 KiB pages. A malformed address
  must miss even if all retained bits match. Keep the full request for the walker.
- Bound the final physical PPN using all mapped regions, not just cacheable
  RAM. Before packing a successful guest fill, check the full GPA (41 bits
  for Sv39x4, 56 for G-Bare). GuestEpoch stores an independent 29-bit guest
  PPN for Sv39x4. For G-Bare, the walker's final mapping is identity: share
  its low PPN bits with the final PPN and save the high bits even for a PA
  outside the map. Demand and probe each unpack with their own matched mode.
  The standalone root-tagged bank accepts independent guest and final PPNs.
  Failed walks retain their original full-width GPA and do not allocate.
  Record overflow from the normalized page base at fill; the initiating
  access's superpage offset must not poison other offsets. Recheck the actual
  offset on demand and probe; preserve permission-fault priority. Exercise
  these paths with `riscv-host-tlb`, `riscv-root-tagged-tlb`, and `riscv-guest-epoch-tlb`; use
  `rv2wide-mmu` for translated device accesses, root-write invalidation with an
  outstanding PTE, and host/guest hits within one epoch. Use `rv2wide-mmu-host-fault`
  for the host-only integration.
- Vector fallback probes use only the window's registered state and captured
  range. Do not restore admission-to-probe bypass: a live descriptor offer may
  itself depend on scalar WB/MMU acceptance. Preserve the independent MEM
  certificate path and allow an immediate response to a registered probe. Keep
  the last byte offset and page-crossing bit with the full first VA; validate
  adjacency before discarding the offered end VPN. Lookup must check the
  complete VPN and both inclusive byte bounds, not just page parity.
- Exact element checks select a transport, not just cacheable RAM. Check
  the full translated byte interval before narrowing its PPN to the width of
  all mapped regions, including devices. Only successful mappings consume
  the page; fault and guest provenance do not come from this compact PPN.
- `VectorCertificate` owns only the epoch register and combinational proof.
  The integrated MMUs pass a root-free replay key as `current`: every committed
  SATP, VSATP or HGATP write advances the epoch and squashes younger work.
  Standalone callers retain the roots for contexts that can change independently.
  Never use the compact key to launch a guest walk.
  Bound its PPN payloads by the cacheable map only after checking the full
  addresses. A translated crossing keeps the full last VA until WB supplies
  the independently checked second PPN; never treat its VPN as a physical page.
  Its Bare specialization uses the full 64-bit identity address for PMA checks
  before extracting PPN, emits zero/nonvirtual context, and compares only
  candidate epochs. Do not strengthen Bare validation with unused context bits.
  Preserve demand-accurate A/D permission results, not relaxed prefetch permission.
  All three cores use the independent data probe. The certificate selects a
  surviving WB continuation ahead of MEM; the MMU gives that request priority
  over optional data hints, without stealing the scalar demand port. Keep
  normal-versus-explicit-guest context selection in the callers. Use pre-edge TLB state at WB:
  integrated retirement excludes a simultaneous invalidation, while an
  external WB continuation must also pass the live invalidation veto.
- Keep the `mmu/walk` trace label and retained ownership contract stable.
  Residency excludes Idle and Drain; cancellation ends the architectural walk
  occurrence but does not erase physical response ownership.

Migrate callers and direct fixtures with public API changes. Update the package
dependency inventory when imports change. Keep generated RTL and trace headers
untracked; do not add compatibility wrappers under a named core.

## Validation

The shared fixtures live in `cores/common/mmu/tests/` and belong to `cores-components`:

```sh
tools/run-racket-tests.sh cores/common/mmu/tests/mmu-test.rhm cores/rv5stage/tests/mmu-test.rhm
FIXTURES='riscv-guest-translation riscv-nested-walker riscv-svnapot riscv-svpbmt' python3 tools/testing/rsim/run.py
FIXTURES='rv5stage-mmu-replay' python3 tools/testing/rsim/run.py
FIXTURES='riscv-walk-trace' python3 tools/testing/rsim/run.py
moon run rhodium:check-boundaries
```

Use the smallest affected subset. `riscv-guest-translation` covers cold/warm
translation, context identity, replacement, current permissions, fault
provenance, held results, cancellation, and invalidation. `riscv-nested-walker`
covers Bare/paged combinations, nested PTE sequences, captured controls, and
response draining. Svnapot/Svpbmt fixtures cover mapping geometry and page
attributes. `riscv-walk-trace` checks residency and PTE/completion ancestry using
public transfers, including faults, cancellation, and pending reset.

`rv5stage-mmu-replay` stays with RV5Stage: it checks production miss arbitration,
core/PTE response routing, useful work across fetch recovery, prefetch, and
vector certificates. Use RV5Stage's [MMU guide](../../rv5stage/mmu/DEVELOPING.md)
for broader pipeline/guest-fault changes. Test migration does not expand CI's
software matrix or publish another core's ISA profile.

For window changes, run `riscv-vector-window` for exact lookup bounds, rejected
ranges, and stalled probes across VPN carries. Also run `rv2wide-mmu`. Its real-MMU fixture qualifies
page-check admission with older scalar request readiness, preserving the feedback
topology used by ordered WB admission. It checks rejection before capture,
registered warm-hit probing, demand contention, immutable ranges, and held
responses. Independent mock-memory responders cannot detect that feedback loop.
Fast-certificate changes use `rv5stage-mmu-replay` and `rv2wide-mmu` for
permission/PMA rejection, context and epoch changes, and lookup contention.
Also run `rv2wide-bare-memory` for identity proofs, high-address rejection,
unused candidate context, and pre-edge versus post-edge invalidation semantics.
