<!-- Describes the shared CSR/trap service and its caller-owned authorization boundary. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Shared RISC-V CSR and trap state

`RiscvCsrFile` supplies M/S/U CSR state, privilege transitions, traps,
interrupts, counters, and optional FP, vector, and guest banks. It has no
named-core configuration or pipeline payload dependency. See
[DEVELOPING.md](DEVELOPING.md) for implementation and test ownership.

Import `cores/common/csr/config.rhm`, `cores/common/csr/protocol.rhdl`, and
`cores/common/csr/file.rhdl`. Construct
`RiscvCsrConfig(isa_profile, ...)` from architectural feature choices, then
instantiate `RiscvCsrFile(config)` in the caller's clock/reset domain.
The supplied `RiscvIsaProfile` determines XLEN and MISA; optional bank choices
are explicit. The caller must keep those choices consistent with its ISA.
In a Bare-only configuration, `SUM`, `MXR`, and `TVM` are read-only zero.
Privileged software may access `satp`, but it reads zero and writes do not
install a translation root. Paging-capable harts retain writable controls
even when their current translation mode is Bare.

For guest translation, pass `~physical_address_width` (default: XLEN) to
bound the PPN in `hgatp`. The G-stage root must be 16 KiB aligned. Unsupported
MODE writes retain the mode but still legalize the written PPN.

## Authorization contract

```text
core's precise boundary -> Valid(RiscvCsrCommand) -> CSR/trap bank
core's retirement count (0 through 3) ----------> counters
core's interrupt boundary + next PC ------------> interrupt entry
                         <- result, redirect, live architectural state
```

- `commit` is a one-cycle, irrevocably authorized command, not a speculative
  stage or a ready/valid request. It carries CSR intent, an architectural
  action, resolved operands, raw instruction, destination, and precise fault
  context. Raw instruction bits preserve write intent and trap values.
- `command_success` reports a valid command without a synchronous exception.
  `writeback: Valid(Bits(XLEN))` reports legal CSR/configuration results for nonzero
  `rd`. `wfi` reports an authorized, legal WFI; sleeping remains caller policy.
  `wfi_wake` exposes locally enabled pending interrupts.
- `command_fault` evaluates `commit.bits` combinationally, independently of
  `commit.valid`. It reports a candidate synchronous fault without changing
  state. A caller may inspect it, retain a denied read while older work drains,
  and authorize trap entry later using the retained exception context.
  Both `commit.bits.exception_cause` and `command_fault.cause` use the shared
  `ExceptionCause` hardware enum from `riscv/rtl/trap.rhdl`.
- `retire_count: Bits(2)` independently counts zero through three architectural
  retirements in `minstret` and the optional retirement HPM event. Ordinary instructions need not send
  commands. Command success does not itself increment counters. Counter CSR
  writes retain priority over increments.
- The caller offers the precise interrupt PC on `interrupt_boundary: Valid(Bits(XLEN))` only
  when entry is safe. Synchronous exceptions outrank interrupts. Do not
  authorize a successful state-changing command on an interrupt-taking
  boundary: the core must order completion and boundary interrupt entry.
  By default the bank selects the live interrupt on that edge. With
  `~sampled_interrupts: #true`, the caller samples `interrupt_candidate`
  at recognition and returns that decision on `accepted_interrupt` at
  delivery. It must discard the decision on older recovery. Pending CSR
  reads, `interrupt_request`, and local WFI wake remain live in either mode.
- Redirects, translation-flush notifications, pointer-mask changes, permissions,
  and live translation context are outputs. Draining older work, squashing
  younger work, cache/TLB invalidation, and resumption remain core policy.
- `prefetch_kill` is a registered pulse alongside updated translation state.
  Trap entry, privilege return, committed root/status writes, and relevant PBMT
  or pointer-mask changes discard best-effort hints. This pulse does not
  invalidate TLB entries or cancel demand traffic.
  `trap_event: RiscvTrapDecision` exposes the selected synchronous or interrupt
  cause, value, and destination privilege on the trap-entry edge. Its cause is
  the architectural XLEN-wide image, including the high interrupt bit; it is
  not a synchronous exception enum.
- FP/vector completion inputs update flags/status and vector progress. Drain
  outstanding updates before changing the host/guest context owning them.

## Pure reads and ordering

`protocol.rhdl` supplies `csr_pure_read(operation, source_specifier)` and
`csr_read_wait(address, fp_pending, vector_pending)`. The former recognizes
CSRRS/CSRRC and immediate variants with an encoded zero source. A nonzero
register containing zero still requests a write; CSRRW always requests one.
The latter identifies observers of older implicit FP/vector updates, including
FS/VS status aliases. Pending summaries must include pre-admission producers.

Both cores sample pure reads and permissions at WB, use normal late GPR
writeback, and do not drain unrelated memory work or restart after a successful
read. `vlenb` needs no execution-unit drain. Status observers wait for relevant
older updates; counters observe the pre-retirement value, excluding the read
itself. Explicit writes and privileged transitions retain serialization.

## Decode and configuration projection

`decode.rhdl` supplies `csr_access_cases(Control, inactive)` for the six Zicsr
operation/source mappings. `Control` has `csr` and `immediate` fields;
`inactive` supplies caller-owned inactive action fields. The resulting partial
relations compose into the caller\'s decoder, without a second hardware decoder.

`udb.rhm` supplies `riscv_csr_udb_parameters(config)` for the shared bank\'s
storage, counter enables, and WARL choices. Memory and precise-fault guarantees
remain claims of the integrating core, not this state bank.

## Scope and navigation

The bank supports RV32 Bare and RV64 Bare/Sv39, including optional RV64
hypervisor state. Trap vectors are direct. Retirement
accounting accepts at most two instructions per cycle from one execution context.
The integrating core must serialize privilege transitions. There is no complete instruction decoder,
page walker, cache engine, or issue/retirement queue here.

CSR IDs, masks, WARL helpers, and architectural semantics remain in
[`riscv/`](../../../riscv/README.md). The RV5Stage
[profile](../../rv5stage/profile.rhm) supplies `csr_config`, as does RV2Wide.
Both decoders use [shared system mappings](decode.rhdl) to emit
`RiscvCsrAction` directly; no runtime enum-conversion adapter is required.
Both cores retain WB authorization and retirement policy.
