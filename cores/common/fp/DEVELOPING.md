<!-- Routes shared FP source changes, dependency boundaries, and focused verification. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing shared floating point

Read [README.md](README.md) for public controls, service timing, and register
semantics. This guide owns component placement and standalone validation.
The repository [package graph](../../../rhodium/DEVELOPING.md) is authoritative.

## Architecture and ownership

This package may import architectural RISC-V descriptors/helpers, HardFloat,
public Rhodium libraries, and Flow. It must not import any named core,
simulator, backend, example, or test. Decode consumes canonical instruction
catalogs; numeric datapaths consume types and operand transactions, never
instruction tables. Keep accepted tags opaque through arithmetic and retagging.

Named cores own authorization, physical write-cycle reservations, destination
scoreboards, LSU ordering, architectural flags, and trap/retirement policy.
The shared register file owns storage/forwarding only. Keep those policies in
the caller rather than adding a dependency back toward a core.

## Implementation map

| File | Responsibility |
|---|---|
| [`types.rhdl`](types.rhdl) | Precision, register-use, and execution controls |
| [`profile.rhm`](profile.rhm) | Native XLEN-dependent transport shapes and implemented XLEN/FP/half/Zfa capability combinations |
| [`decode.rhdl`](decode.rhdl) | Metadata-derived register use, partial execution relations, and standalone decoder |
| [`scalar-decode.rhdl`](scalar-decode.rhdl) | Canonical FP memory classification, scalar source/destination metadata, and partial operand/LSU patterns |
| [`bundles.rhdl`](bundles.rhdl) | Opaque-tag operand request/result and retagging |
| [`register-file.rhdl`](register-file.rhdl) | Three-read, two-write FPR storage and forwarding |
| [`load-store.rhdl`](load-store.rhdl) | FP load boxing and raw low-precision store shaping without LSU policy |
| [`datapath.rhdl`](datapath.rhdl) | Fixed F/D/half/Zfa execution and exact per-operand promotion |
| [`div-sqrt.rhdl`](div-sqrt.rhdl) | One variable owner/tag across formats; HardFloat retains each numerical result |
| [`timing.rhdl`](timing.rhdl) | Shared fixed-operation return-delay descriptor |
| [`authorization.rhdl`](authorization.rhdl) | Opaque Valid-owner alignment to fixed returns, without admission or retirement policy |
| [`launch-calendar.rhdl`](launch-calendar.rhdl) | Next-cycle launch bookings, fixed-return reservations, and vector booking fairness |
| [`execute.rhdl`](execute.rhdl) | Lane routing and fixed-return timing, with separate scheduled and buffered return adapters |
| [`tests/`](tests/) | Shared decode contracts and standalone behavioral fixtures |

## Change workflow

Named pipeline bundles/adapters and the shared vector backend use
`fp_transport_profile` directly for native request/result widths, including
disabled paths. Keep this transport selection independent of ISA capability
checks and decode enablement; changing it changes payloads at all consumers.

Both named decoders use `fp_scalar_metadata` for FP address-generation and LSU
patterns. Preserve free arithmetic routing and store-extension fields. The
callers still select ALU activation, inactive rows, and architectural writeback:
RV2Wide enables its scalar destination column, while RV5Stage delegates FP
integer results to its FP completion path. Run both composed decode tests when
changing this adapter, in addition to the shared decode test.

1. Change physical types and canonical mappings together, preserving partial
   care masks. Do not introduce a duplicate instruction-kind enum.
2. Keep boxing, canonical NaNs, rounding, and exception contributions aligned
   with the architectural helpers. Preserve individual operand precisions
   through retagging and promotion.
3. Preserve fixed return timing and variable-result retention. Scheduled mode
   may not buffer a promised fixed write; elastic mode must reserve capacity
   before launching nonstallable work. Both paths must drain fairly.
4. Update public behavior in README, capability checks, and caller integration
   when changing a supported specialization or timing contract.
5. Run `moon run rhodium:check-boundaries` after moves or import changes and inspect CI
   path selection after moving executable tests or fixture inventory.
   Generated HDL/MLIR and simulator output are not checked in.

`timing.rhdl` owns fixed return delays and initiation interval one. Keep service
return collision checks, scalar authorization alignment, and vector reservations
on this shared descriptor; do not repeat a literal latency in callers.
Both cores use `align_fp_authorization` for the delay mechanism, retaining their
own authorization, cancellation, and owner/result checks. Cover latency diversity
with `rv2wide-core-fp-late` and `rv5stage-core-rv64d` when changing this helper.

Both cores also use `FpLaunchCalendar`. Its book event reserves the next scalar
launch and matching return; vector return bookings are atomic with launch.
Its scalar return query uses `prior_claims_available`, so an earlier vector
claim on the same edge blocks scalar booking without depending on its own claim.
Callers supply their readiness/fairness observations and retain client arbitration
and result buffering. Do not collapse RV2Wide's separate fixed/variable scalar
paths into RV5Stage's combined scalar port merely to share wiring.

`FpExecutionService` selects `FpScheduledReturns` or `FpBufferedReturns` while
sharing the numeric lanes and timing pipeline. The scheduled adapter owns
variable-result aging; the buffered adapter owns completion credits and held
arbitration. Neither mode duplicates the arithmetic datapath or adds latency
to the other mode. When all fixed latencies are at least two, capture the
accepted operands, controls, rounding mode, and tag once at `returns.issue`.
Select the remaining result delay from that captured request. Keep calendar
updates on the original launch edge. If any class needs a one-cycle return,
use the live request for the entire specialization: mixing live and delayed
requests would allow two operations to need the same arithmetic unit at once.

The divide/sqrt bank admits one request across all enabled precisions. Capture
its opaque tag and format on the request transfer and select terminal data and
flags with that saved format until completion transfers. A stalled offer for a
different format must not replace either field. The bank overlays each format's
HardFloat divisor, remainder, and significand in one register. The issue format
owns the launch edge; the saved format owns every subsequent update. Do not copy HardFloat's held
result or add a cycle to its first completion pulse.

`FpExecutionRequest.left` shares integer-source and first-FP-source storage.
Scalar/vector adapters select it using `registers.uses_frs1` before their
request registers or queues. Integer conversion and moves consume its raw XLEN
bits; FP operations use its FLEN view with the existing boxing rules. Keep
mixed-precision promotion restricted to FP arithmetic, not integer inputs, and
preserve independent second/third operands for fused operations. Request
retagging must copy the selected word without reconstructing a second bank.

`FpExecutionResult.value` is selected by the decoded destination at the numeric
boundary, before the result registers and buffered-return queue. Keep integer
normalization, FP boxing, cross-precision selection, and flags there; retagging
and caller adapters forward the one value without duplicating result banks.
The opaque tag remains unchanged, with destination interpretation owned by the
caller. Preserve fixed latency, initiation interval, queue credits, and held
variable-result behavior when changing the representation.

## Validation

From the repository root:

```sh
tools/run-racket-tests.sh cores/common/fp/tests/decode-test.rhm
FIXTURES='fp-register-file fp-service fp-scheduled' python3 tools/testing/rsim/run.py
```

The host test checks canonical domains, operand metadata, partial execution
controls, and profile capability selection. The register-file bench checks
read/write forwarding and write priority. The two-client service benches
check fixed throughput, mixed fixed/divide/sqrt reordering, opaque/reused tags,
rounding/flags, held results, scheduled returns, bounded drain, and reset.
These fixtures belong to the `cores-components` CI group.

For migrations or public payload changes, also run the existing RV5Stage
`fp-pipeline-test.rhm`, composed decode tests, and the `rv5stage-fp-pipeline`,
`rv5stage-core-rv32f`, `rv5stage-core-rv64d`, and `rv5stage-vector-fp` behavioral
fixtures. The [RV5Stage owner](../../rv5stage/fp/DEVELOPING.md) documents its
scalar architecture; the [CIRCT guide](../../../tools/testing/circt/DEVELOPING.md)
owns runner modes and artifacts.
