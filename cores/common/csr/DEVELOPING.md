<!-- Routes shared CSR implementation, architectural helpers, and core-integration validation. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing shared CSR/trap machinery

Read [README.md](README.md) for timing and caller obligations. This package
owns reusable state implementation, not a core's pipeline policy.

## Ownership and implementation

- `config.rhm` selects bank specialization using existing architectural types.
  It also owns the bank's delegation masks and exports static WARL choices;
  RTL and resolved configuration metadata consume the same values.
- `decode.rhdl` owns CSR operation/source rows and architectural system-action
  mappings. Named decoders retain fence/wait controls and serialization policy.
- `udb.rhm` projects bank-owned storage, interrupt sources, endian/XLEN choices,
  and WARL facts from `RiscvCsrConfig`, including guest-state and counter enables.
  Both cores' host profiles expose that same configuration used to instantiate RTL.
  Pipeline precision and trap-value provenance remain explicit caller claims.
  UDB's 64-entry `MEDELEG_DELEGATABLE` and `MIDELEG_DELEGATABLE` arrays
  publish the selected exception mask and implemented supervisor, forced VS,
  and overflow interrupt delegation. Virtual interrupt sources are mandatory
  with H, not separate optional UDB switches.
- `protocol.rhdl` defines the neutral command, architectural action enum, and
  shared pure-read intent/implicit-writer dependency policy.
- `file.rhdl` owns state, CSR dispatch, trap/return transitions, interrupt
  selection, FP state, counters, and passive cosim observations.
- `vector.rhdl` owns retained vector configuration, sticky saturation, and VS.
  Keep pending `vset*` operands distinct from committed `vtype`: pending
  operands summarize every reserved upper bit, while committed state stores
  `vill` and the normalized low byte. CSR readback and forwarded snapshots
  reconstruct the XLEN word with constant reserved bits. A rejected keep-VL
  transition updates neither `vl` nor `vtype`.
  The bank selects `RiscvVectorCsrs` or `DisabledRiscvVectorCsrs` at instantiation;
  disabled profiles use stateless outputs rather than a conditional bank body.

Use descriptors in `riscv/isa/` and helpers in `riscv/rtl/`; do not duplicate
CSR addresses or field encodings. Shared implementation must not import a
named core. See the [package graph](../../../rhodium/DEVELOPING.md).
Named decoders emit `RiscvCsrAction` directly. The bank must
not learn about WB bundles, stalls, replay, or deferred completion.

Preserve CSR write priority over counting and synchronous-trap priority over
interrupts. Keep passive observation names/timing stable; RV5Stage exposes the
bank directly as its CSR observation component without a hierarchy wrapper.
Retirement counts come from the caller's successful prefix, not command success.
Evaluate candidate faults independently of command authorization, using the
same legality path as committed commands. Never gate candidate evaluation with
`commit.valid` or feed its result into its own candidate payload selection.
Callers retain generated read faults until older authorized work drains. Read
dependency summaries belong at issue because neither scalar pipeline adds WB
backpressure for CSR reads; include older pre-admission FP/vector producers.
Both base and retirement-event HPM counters consume the full count; detect HPM
overflow with an addition carry, including an increment of two from -2.
The legacy passive `retired` observation remains a Boolean nonzero-count event.
The passive HPM taps expose implemented counter 3's pre-edge raw count and
overflow pulse to simulation. They are external-input evidence, not snapshots
of deterministic selector or pending state; no observer feeds back into the bank.

## Change workflow and validation

Update the public contract when ports or timing change, migrate callers, and
run the affected shared fixtures in `tests/`. Generated RTL stays untracked.

```sh
tools/run-racket-tests.sh cores/common/csr/tests/csr-test.rhm
FIXTURES='riscv-csr riscv-hypervisor-csr riscv-sstc-rv32' python3 tools/testing/rsim/run.py
```

Use `riscv-zihpm-rv32`/`riscv-zihpm-rv64` for zero-counter aliases and
`riscv-sscofpmf-rv32`/`riscv-sscofpmf-rv64`/`riscv-sscofpmf-rv64h` for counting,
filters, and overflow. `rv5stage-vector-control`, `rv5stage-core`,
`rv5stage-interrupt`, and `rv5stage-wfi` cover adapter/precise-WB integration.
Run cosim pass tests if observation metadata changes, and
`moon run rhodium:check-boundaries` after moving modules or changing imports.
`rv2wide-core` covers dual-retire accounting and the precise shared-bank WB cut;
`rv2wide-fetch` executes a trap handler through the production fetching top.
The two `rv5stage-core-rv32f`/`rv5stage-core-rv64d` fixtures check pure reads
and their consumers during a delayed load, implicit FP flag ordering, and
side-effect-free denied reads followed by retained precise trap entry.
