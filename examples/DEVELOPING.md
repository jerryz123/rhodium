<!-- Explains how to add, catalog, validate, and maintain Rhodium and RFPL examples. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing Rhodium examples

Read the [example guide](README.md) for the executable learning paths and
authoritative example catalog. This guide is for contributors adding examples,
changing their ownership, or maintaining generated references.

## Choose an owner

An example should demonstrate one public contract through the narrowest
realistic program:

- Put language and RTL examples in `rtl/`, clock-analysis examples in
  `clocking/`, and standard-library and flow examples in `std/`.
- Keep pure-model and domain-library examples in their existing `noc/`,
  `riscv/`, `chi/`, `cores/`, and `rv5stage/` groups.
- Use `lop/` only when comparing authoring surfaces that construct equivalent
  public IR.
- Keep RFPL annotations beside their logical design in `rfpl/`; keep optional
  solver-backed examples in `formal/`. Keep example-owned RTL alongside its spec.
  A production contract belongs beside the RTL it specifies, not beside its
  example client. Import that contract into the example; shared monitors and
  refinement helpers needed by production contracts must not depend on examples.
  Put deliberately faulty variants in the formal tests.

Do not use an example as the only specification of a feature. The owning
package README defines the public contract; the example demonstrates it.

## Add or change an example

1. Add the smallest valid program that demonstrates the intended composition.
2. Give every modified documentation or source file its required purpose
   comment and keep the example import path public.
3. Add the example to the matching catalog section in [README.md](README.md)
   and to the owning example group in [Moon tests](../.moon/tasks/tests.yml).
4. If the example exports an elaborated program, add or update its manifest entry
   in [`../tools/testing/circt/run.sh`](../tools/testing/circt/run.sh). Generic
   circuit generators need an explicit elaboration before they can own one exact
   reference.
5. Run the owning example group before the complete non-formal catalog.

Keep valid authoring programs here. Intentional frontend failures belong under
[`../rhodium/frontend/tests/invalid/`](../rhodium/frontend/tests/invalid/), and
backend-only integration shapes belong under the owning package's `tests/circt/`
directory as described in the [CIRCT guide](../tools/testing/circt/DEVELOPING.md).

Export `program = elaborate(...)` for compilation. The backend runner selects
the target; graph-inspection tests compile with `rtl_target`. Keep concrete
graphs in examples only when concrete IR inspection, transformation, or physical
annotation is what the example demonstrates.

## Formal coverage

Use [formal.json](formal/formal.json) for positive specialization sweeps.
The runner checks the RTL, its contract, and any named observer. Do not
maintain a parallel Racket proof or another representation of child evidence.
The [regression suite](formal/tests/examples-suite.rkt) checks failures and
concrete behavior that a successful induction alone cannot exercise.
Keep mutant RTL and deliberately wrong contracts together by family. When a
test needs the same child definition in several variants, use the
[fixture helpers](../rspecl/tests/fixtures.rhm) to elaborate just those variants
together. Obtain children from their actual occurrences.

| Family | Required contract or theorem | Additional regression obligations |
|---|---|---|
| ShiftQueue, QueuePair, QueuePairSeries | Capacity and ordered retirement via `fifo_order` | Bad payload, handoff, history, mask and seal; fill/drain and ready timing |
| Arbiter and queues | Priority and grant rules; accepted winners ordered under all three policies, buffering and gating | Wrong winner, crossed or duplicate lanes, undersized FIFO, miswired ready, leaky gate |
| Fork, broadcast and receipt | Per-recipient delivery and one ordered receipt on last delivery | Split stalls, replacement, dropped or corrupt copy, weak seal and simultaneous-only recorder |
| TwoTagROB and logger | Oldest tag, first matching-generation data and committed readback | Younger-only completion, stale and duplicate completions, swapped banks, stalled recorder and no retirement deadline |
| Granted, routed and registered selectors | Exclusive grants and routes, selected word, reset, capture and hold | Raw requests, duplicate routes, impossible domains and circular premises |
| Capture, offers and stalls | Conditional exclusivity, derived views, stable supplier and replacement handoff | Raw/eager or duplicated enables, false relations, stronger reverse claims, changing offers and reset cancellation |

Run `moon run rhodium:check--formal-examples` for the proof matrix and
`moon run rhodium:check--formal-regressions` for the regressions. Run
`moon run rhodium:formal-spec-test` for concrete language and sampler tests.

## Maintain generated Verilog

Elaborated example programs colocate their exact generated-Verilog reference with
the authoring source so a reviewer can see both sides of an intentional output
change. The backend manifest owns export names, CIRCT grouping, optional
Verilator tops, and reference eligibility.

Do not hand-edit a reference to hide an unexplained diff. Follow the
[backend reference workflow](../tools/testing/circt/DEVELOPING.md#verilog-references),
use the pinned CIRCT version, update only the affected fixture, and review the
example-source diff. Generated MLIR, temporary SystemVerilog, Verilator build
trees, and logs remain untracked.

## Validate a change

Run the narrow group named in the [example guide](README.md#run-the-examples).
Useful maintenance checks are:

```sh
moon run rhodium:check-example-verilog
moon run rhodium:examples
```

`moon run rhodium:check-example-verilog` checks reference exports and backend-manifest
coverage without invoking CIRCT. It excludes `tests/` subtrees, whose fixtures
are owned by their test runners. `moon run rhodium:examples` runs every non-formal example;
the Rosette-backed group remains separate as `moon run rhodium:examples-formal`.

When author-visible compiler behavior changes, run its owning frontend or core
test. When emitted hardware behavior changes, run the smallest applicable
backend simulation; an example does not need a separate host test merely to
prove that it elaborates. The [test guide](../tools/testing/README.md) explains how to
select that depth.
