<!-- Documents CIRCT lowering fixtures and Verilator simulations. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# CIRCT tests

Backend validation is split by the failure boundary it exercises. Host-side
Rhombus tests check backend emission, diagnostics, and policies without
invoking external tools. The fixture runner lowers selected designs with CIRCT
and uses Verilator to check observable behavior where a bench is available.
Portable component behavior lives in the [rsim runner](../rsim/README.md).

The [backend guide](../../../rhodium/backend/README.md) owns lowering architecture
and operation contracts. The [example guide](../../../examples/README.md) owns the
canonical example catalog. This guide owns the cross-package CIRCT workflow;
each package owns its fixtures and benches, while the fixture manifest in
[`fixtures.txt`](fixtures.txt) remains authoritative for
fixture names, groups, exports, and available simulations.

Contributors changing the manifest, fixtures, or benches
should read [`DEVELOPING.md`](DEVELOPING.md).

```mermaid
flowchart LR
    Example["Example program export"] --> Materialize["Compile selected fixtures<br/>in one Rhombus process"]
    Direct["Package-local fixture<br/>program export or custom emitter"] --> Materialize
    Materialize --> MLIR["Rhodium CIRCT MLIR"]
    MLIR --> CIRCT["CIRCT verification<br/>and lowering"]
    CIRCT --> SV["ExportVerilog<br/>SystemVerilog"]
    SV --> Bench{"Behavioral<br/>testbench?"}
    Bench -->|yes| Verilator["Verilator build and run"]
    DPI["Optional DPI companion"] -.-> Verilator
```

## Choose the smallest useful run

For a backend lowering change, start with the host test file that owns the
behavior:

```sh
tools/run-racket-tests.sh rhodium/backend/tests/circt-test.rhm
```

Replace `circt-test.rhm` with the relevant `*-test.rhm`. `moon run rhodium:backend-test`
runs every backend host test after package-boundary checks; it does not run
CIRCT or Verilator.

For an external-tool check, select one declared fixture explicitly:

```sh
FIXTURE=bundle bash tools/testing/circt/run.sh
```

Use `FIXTURES` for a focused batch. The runner materializes the selected
examples and package-local fixtures together, avoiding a separate Rhombus startup for each
fixture:

```sh
FIXTURES='bundle interface-array' bash tools/testing/circt/run.sh
```

Use a group when a change crosses one ownership area:

```sh
bash tools/testing/circt/run.sh --group std
```

The accepted groups are `language`, `std`, `protocols`, `cores`,
`cores-components`, `cores-execution`, `cores-execution-datapath`, and
`rfpl`. `cores` combines component emission/ABI checks and execution co-sim;
`cores-execution` selects the datapath group. Core, cache, and vector behavior
runs in the independent rsim lanes.
The `std` group includes both `rhodium/std` foundations and the root-level
[`flow/` library](../../../flow/README.md).
A group selects every declared fixture in that group, not just the curated
spine. `FIXTURE`, `FIXTURES`, and `--group` are mutually exclusive selectors;
an unknown name fails before materialization.

Use `--list-fixtures` with a group or explicit fixture selection to inspect
the manifest without CIRCT, Racket elaboration, or Verilator. For example,
`bash tools/testing/circt/run.sh --group cores-execution-datapath --list-fixtures`
prints the retained core HDL integrations.

`bash tools/testing/circt/run.sh --list-example-sources` lists the unique source
paths for every example-backed fixture, also without external tools. CI uses
this inventory to avoid executing the same examples in a separate host lane.

The main targets differ in scope and stage:

| Command | Selection and work performed |
|---|---|
| `moon run rhodium:circt-test` | Curated semantic spine; lower with CIRCT and run available simulations |
| `moon run rhodium:circt-verify-test` | Curated spine; materialize and lower without simulation |
| `moon run rhodium:verilator-test` | Curated fixtures that have simulations; lower, build, and run them |
| `moon run rhodium:circt-full-test` | Every declared example and package-local fixture; lower and run every available simulation |

The default curated spine covers representative external behavior across the
lowering families while avoiding every frontend and parameter variation.
`--full`, a group, or explicit fixture selection is comprehensive only within
the manifest scope it selects. Combine a selector with a runner mode when the
focused question is narrower, for example:

```sh
FIXTURE=sync-memory-masked bash tools/testing/circt/run.sh --verify-only
bash tools/testing/circt/run.sh --group protocols --simulate-only
```

## Toolchain

Use the repository's [pinned Verilator setup](../../../README.md#requirements)
for simulations. Verilator 5.020 miscompiles stimulus propagation in several
event fixtures. CI and the local installer use stock 5.054, which fixes the
constant oversized shift bug in 5.050 and 5.052. The installer
verifies the source checksum and installed version, and CI caches the
installation by OS, architecture, and installer contents.

Install the repository's pinned CIRCT release with:

```sh
moon run rhodium:setup-circt
```

The runner prefers `.tools/firtool-1.155.0/bin/circt-opt`, then a `circt-opt`
on `PATH`; `CIRCT_OPT` overrides both. The lowering and simulation pipeline
disables register and memory randomization.

## Interpret failures by stage

- A host `*-test.rhm` failure points to backend emission, naming, diagnostics,
  or a backend policy assertion before external lowering.
- A materialization failure points to example exports, elaboration, public-IR
  verification, or a direct emitter. The runner invokes
  [`../../tools/run-racket.sh`](../../../tools/run-racket.sh), which supplies the
  persistent worktree-specific compiled root unless the caller deliberately
  provides one or verified CI bytecode.
- A `circt-opt` failure means the emitted MLIR did not parse, verify, or survive
  the selected lowering passes. Confirm the reported CIRCT version before
  attributing a pass-pipeline difference to Rhodium.
- A Verilator build failure usually isolates generated SystemVerilog,
  testbench, top-module, or DPI linkage. The runner prints the build log before
  removing its temporary directory.
- A simulation failure means the bench observed the wrong behavior, unless
  the runner expected that specific assertion label.

## Fixture and artifact ownership

Fixture, bench, temporary-artifact, and generated-output ownership is now in
[`DEVELOPING.md`](DEVELOPING.md#fixture-and-artifact-ownership). This heading is
retained for existing links.

## Contributing backend tests

See [`DEVELOPING.md`](DEVELOPING.md) to add or rename fixtures, maintain
Verilator benches and DPI companions, or change the runner.
