<!-- Documents executable SoC harnesses, host models, and simulator bindings. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Simulation harnesses

This directory turns [`socs/` compositions](../socs/README.md)
into executable simulations. It owns the parameterless generated top, FESVR
transport, Verilator binding, simulation-only memory model, clock/reset driver,
and executable workflows. [Target software](../sw/README.md) owns pinned
sources, ports, patches, and ELF builders. The SoCs continue to own processor, device, CHI,
NoC, and synthesizable-memory structure.

Contributors changing a harness, binding, or build rule should read
[`DEVELOPING.md`](DEVELOPING.md) and the
[source documentation requirements](../AGENTS.md#source-documentation),
including the `tests/` exemption.

Named setup, software builds, and execution use Moon; prepare its catalog as described in the
[repository workflow](../DEVELOPING.md#validate-at-the-owning-boundary). For example:

```sh
moon run rhodium:setup-fesvr rhodium:coremark-setup
SOC=simple-rv2wide-rva23 moon run rhodium:coremark-elf
SOC=simple-rv2wide-rva23 COSIM=1 moon run rhodium:sim-smoke
SOC=simple-rv2wide-rva23 COSIM=1 BINARY=/path/to/program.elf moon run rhodium:sim-run
```

Run all commands from the repository root, with options in the environment.
Moon owns simulator/native compilation stages, descriptor generation, the ACT
artifact pipeline, and OpenSBI layout/firmware/payload builds. Configured
`program--<soc>--<suite>` tasks use the standard CI instrumentation and shared
ELF graph; `sim-<suite>-test` accepts local `SOC`, instrumentation, and build
options. Use `sim-<suite>-run` to consume previously built ELFs. With staged,
attested prerequisites, `moon run ... --upstream none` executes without building
the simulator or suite.

## Choose a harness

`SOC=mini|simple|tiled4core|tiled8core` chooses the topology; `CORE=rv5stage|rv2wide|rv3wide|spike` chooses
the hart implementation; `ISA=rv32int|rv32max|rv64imacb|rv64imafdcb|rv64max|rva23` is required. There is no implicit
ISA. Alternatively pass a complete key such as `SOC=mini-rv5stage-rva23`.
Both forms produce the same canonical artifact identity. Shape and core default to `simple` and
`rv5stage` only when not supplied; ISA must always be explicit. The [canonical selector table](../socs/configs/selections.tsv)
serves both Moon entry points and typed host selection; the [CI inventory](test-configs.txt)
is an explicit subset, not a Cartesian-product test matrix.

Each simulator includes a resolved configuration fingerprint covering its hart,
platform, device-tree and UDB projections. Attestation checks the emitted RTL,
software target, and ordinary/trace variant before reuse. Prebuilt runs consume
these exported descriptors without invoking Racket. ACT payloads carry the same
configuration and are rejected before execution if it differs from the simulator.

| `SOC` | Memory supplied by harness | Topology |
| --- | --- | --- |
| `mini` | None; internal 64 KiB `CHIRam` | One hart and a forwarding Home |
| `simple` | One `CHIDPIMemory` | One hart and one inclusive LLC |
| `tiled4core` | One `CHIDPIMemory` | Four harts and four LLC slices in a 5×3 mesh |
| `tiled8core` | One `CHIDPIMemory` | Eight harts and four LLC slices in a 5×4 mesh |

RV5Stage uses the shape-specific profiles described in the [SoC comparison](../socs/README.md#choose-a-system).
RV64 configs select lean scalar `rv64imacb`/`rv64imafdcb`, maximal non-hypervisor
`rv64max`, or `rva23`. Spike remains
simulation-only and executes the exact selected architecture. Its broad
ACT/UDB projection preserves the requested ISA; simulator execution and successful
configuration generation do not imply full ACT validation. See the
[Spike reference-model limits](../cores/spike/README.md). No narrower fallback is selected.
Core selection does not add a runtime mux to the RTL.

RV2Wide is available on Mini and Simple with `rva23`, `rv32int`, `rv32max`,
`rv64max`, and the lean `rv64imacb`/`rv64imafdcb` presets. Both tiled sizes
support the same four RV64 presets as the other cores:

```sh
SOC=mini-rv2wide-rv64imacb moon run rhodium:local-simulator
SOC=simple-rv2wide-rv64imacb moon run rhodium:sim-boot-test rhodium:sim-isa-smoke-test
SOC=tiled8core-rv2wide-rva23 moon run rhodium:sim-smoke rhodium:sim-tiled-mt-benchmark-test
```

RV3Wide supports the same selections: replace `rv2wide` with `rv3wide` in
these commands. Its separate config and hart binding currently select the same
two-wide implementation. CI mirrors RV2Wide's ISA profiles and software suites,
including both tiled sizes.

These use the same TestDriver, coherent FESVR, BootROM, and HTIF flow. CI enrolls
the scalar RV64 presets and Simple RV64Max with only ISA smoke; RVA23 and both RV32 presets follow the normal
shape/ISA software policy. Mini/Simple RTL CI builds have Sail cosimulation enabled; tiled builds do not. Set `COSIM=1` for local
checked builds; see [cosim setup](cosim/README.md). Both also support optional
[flow event tracing](#export-soc-events-to-perfetto), independently or alongside cosim.

`rv64max` retains RVA23's scalar FP, V with VLEN=128/ELEN=64, and supervisor
capabilities including Sv39, but omits H and Sha/Sh* guarantees. It is not an RVA23 profile.
For its minimal capability-filtered ISA smoke suite:

```sh
SOC=simple-rv5stage-rv64max moon run rhodium:sim-isa-smoke-test
SOC=simple-spike-rv64max moon run rhodium:sim-isa-smoke-test
```

The CI enrollment and workload policy are documented in
[`DEVELOPING.md`](DEVELOPING.md#software-suite-and-artifact-maintenance).

For lean scalar RV64 with Sv39 and no V/H, choose `rv64imacb` (no FP) or
`rv64imafdcb` (F/D). The [SoC preset contract](../socs/README.md#typed-config-selection)
lists their fixed system capabilities and deliberately disabled optional features.
Both use the same minimal ISA-smoke command on either implementation:

```sh
SOC=simple-rv5stage-rv64imacb moon run rhodium:sim-isa-smoke-test
SOC=simple-spike-rv64imafdcb moon run rhodium:sim-isa-smoke-test
```

Mini supports `rv32int` and `rv32max` on both Spike and RV5Stage.
Mini and Simple also support both RV32 presets on RV2Wide and RV3Wide.
The `smoke`, `boot-test`, `host-mmio-test`, and `uart-pty-test` payloads select
ELF32/ILP32 for both ISAs. Both smoke variants exercise integer vectors and
Zvbb with the selected core's vector geometry (VLEN128 on RV3Wide, VLEN64 on
the other RV32 implementations). The smoke checks the exact `vlenb` value
projected by the target descriptor and uses a bounded AVL for arithmetic.
RV32Max additionally exercises scalar F and Zve32f;
RV32Int has no floating point. For example:

```sh
SOC=mini-spike-rv32max moon run rhodium:sim-smoke
SOC=mini-rv5stage-rv32max moon run rhodium:sim-smoke
SOC=mini-spike-rv32max HTIF_ARGS=+load-through-chi moon run rhodium:sim-smoke
SOC=mini-spike-rv32max moon run rhodium:sim-boot-test rhodium:sim-host-mmio-test rhodium:sim-uart-pty-test
```

Substitute `rv32int` to run the integer-only preset. This is bounded platform
and vector bring-up, not ACT validation. All Mini RV32 bindings run
smoke, boot, host MMIO, UART PTY, and capability-filtered ISA smoke in CI.

Simple also accepts all four RV32 bindings with its inclusive LLC and 1-GiB
external memory. Validate the platform and complete applicable upstream ISA
inventory through the same FESVR path:

```sh
SOC=simple CORE=rv5stage ISA=rv32max moon run rhodium:sim-smoke rhodium:sim-boot-test rhodium:sim-host-mmio-test rhodium:sim-uart-pty-test
SOC=simple CORE=spike ISA=rv32max moon run rhodium:sim-smoke rhodium:sim-boot-test rhodium:sim-host-mmio-test rhodium:sim-uart-pty-test
SOC=simple CORE=rv5stage ISA=rv32max moon run rhodium:sim-isa-test
SOC=simple CORE=spike ISA=rv32max moon run rhodium:sim-isa-test
```

Both cores and both RV32 presets are selected in CI with platform tests, the full
applicable native ISA inventory, and ACT. They use Bare translation and
VLEN64/ELEN32. Native FP tests are selected for RV32Max only. The existing
RV64-only benchmark ports are not selected for RV32.

### Select RTL emission

All simulator backends default to native C++ `-O2`, locally and in CI.
`OPT_FAST` selects optimization for model and adapter code; `OPT_SLOW` and
`OPT_GLOBAL` inherit it for initialization and Verilator runtime code. Override
`OPT_FAST=-O0` for a faster debug build, or set those categories independently.
Use a fresh build root or object directory when changing flags, because object
timestamps do not encode them.

`RTL_BACKEND=rsim` is the default. It emits a C++ model under the existing
SV/DPI wrapper and `TestDriver.v`; Verilator still hosts clock/reset, FESVR,
UART, and lifecycle callbacks. Builds live under `$(BUILD_ROOT)/<config>/`.
`COSIM=1` enables the same Sail checking used by the HDL backends and adds
`-cosim` to the build directory.

```sh
SOC=simple-rv5stage-rva23 COSIM=1 moon run rhodium:sim-smoke
SOC=simple-rv5stage-rva23 RTL_BACKEND=circt COSIM=1 moon run rhodium:sim-smoke
SOC=simple-rv5stage-rva23 RTL_BACKEND=verilog moon run rhodium:sim-smoke
```

Explicit CIRCT and direct SystemVerilog builds use `<config>-circt/` and
`<config>-verilog/`. Every artifact records its backend, target, and
instrumentation variant; prebuilt reuse rejects mismatches before execution.
Backend selection does not change the architectural config or its software
workloads. rsim uses bounded evaluation helpers within one C++ translation unit.
See the [rsim contract](../rhodium/backend/README.md#systemverilog-hosted-rsim)
for supported semantics and binding limits.

CI runs the enrolled architectural configurations through rsim, preserving
shape/ISA workload selection and Sail checking for supported Mini/Simple RTL
cores. One additional `simple-rv5stage-rva23-circt` variant covers smoke, boot,
host MMIO, UART, and bounded ISA execution with Sail checking. The existing
`simple-rv5stage-rva23-verilog` variant covers smoke, host MMIO, and UART.
These suffixed names are build identities; use the base `SOC` plus
`RTL_BACKEND` in local commands.

Event tracing still requires explicit `RTL_BACKEND=circt TRACE=1`; `trace-smoke`
selects that backend itself. Mapped SRAM and VLSI simulation retain their CIRCT
pipeline independently of the functional simulator default.

The host emitters require an explicit third architectural selector:

```sh
tools/run-racket.sh -S "$PWD" sims/program-test/write-target.rhm simple rv5stage rva23 /tmp/simple-target.json
```

Run this command from the repository root. The same three selectors are
accepted by `emit-soc-harness.rhm`. Its default rsim route also requires
`--output-directory <dir>` for C++ companions and emits the SV wrapper to stdout;
`--backend circt` explicitly selects MLIR output. A custom
fixture path instead exports `program`, a `DesignElaboration` whose explicit
top is `SoCHarness`. It is passed directly to the selected compilation target.
Both use the [shared config resolver](../socs/README.md#typed-config-selection).
The [paired-config inventory](test-configs.rhm) describes the enrolled test
configs. Workload selection depends on shape and ISA, not core implementation.
Moon tasks, software targets, simulator
attestations, and ACT configurations include ISA in their config keys.
Setup and config-independent adapter tests do not require an ISA.

For an opt-in mixed simulation, repeat `--rspec` for each
[RSPECL contract](../rspecl/README.md#execute-a-certified-cycle-model-inside-rsim)
at emission time. This example requires Rosette and leaves the standard
Moon model directories untouched.

```sh
out=$(mktemp -d)
tools/run-racket.sh -S "$PWD" sims/emit-soc-harness.rhm --backend rsim \
  --output-directory "$out" --rspec noc/rtl/allocator.rspl RouterAllocator \
  --rspec flow/crossbar.rspl GrantCrossbar \
  simple rv2wide rva23 > "$out/SoCHarness.sv"
```

The emitter reports selected instances on stderr and requires at least
one certified specialization of each requested contract. The normal TestDriver bridge and C++
file set are unchanged. This option applies to direct emission only.

## Ownership and execution boundary

The stack follows a Chipyard-like boundary:

```mermaid
flowchart LR
  Driver["TestDriver.v<br/>clock, reset, and exit"]

  subgraph Harness["Generated SoCHarness top - sims ownership"]
    FESVR["FesvrRequester<br/>RAM + MMIO host RN-F"]
    SoC["Selected SoC instance<br/>BootROM + hardware owned by socs/"]
    DPIMemory["CHIDPIMemory<br/>external-memory SoCs"]
    UART["UartDPI<br/>serial pins ↔ PTY"]

    FESVR <--> SoC
    FESVR -.->|"publish entry after load"| SoC
    SoC <--> DPIMemory
    SoC <--> UART
  end

  Driver -->|"clock, reset"| Harness
  Harness -->|"exit"| Driver
```

`TestDriver.v` generates clock and reset and observes the harness exit status.
Its generic native lifecycle interface initializes selected instrumentation,
brackets settled cycles, and finalizes before exit or timeout. Cosimulation and
tracing are compile-target/runtime choices, not feature-specific driver logic.
The emitter specializes one shared single-core harness for RV5Stage or Spike.
It instantiates the FESVR requester and connects it to the selected SoC's
common `SoCHostInterface`. Mini and Tiled retain shape-specific harness circuits.
Each harness connects its SoC's UART TX and RX pins to
the device-owned `UartDPI` PTY model. The UART interrupt remains connected to
the SoC's PLIC. The Single and Tiled harnesses each instantiate one
`CHIDPIMemory` on their external normal-memory boundary. The
SoC composition layer adds no DPI calls or simulator harness policy; the
simulation-only Spike core itself owns its typed DPI execution boundary.

The directory owns:

- [`fesvr/`](fesvr/): the simulator-independent direct-memory FESVR transport
  and its Rhodium CHI requester.
- [`verilator/`](verilator/): the Verilator VPI/DPI binding.
- [`tests/`](tests/): independent structural checks for FESVR and each system
  harness, plus the executable smoke payload.

## Build a simulator

For a named configuration, use the repository's Moon catalog after installing
the simulator toolchain. For example, the Simple RV2Wide RVA23 product uses
Rsim with statistics and [Sail cosimulation](cosim/README.md):

```sh
python3 -m tools.ci.catalog
moon run rhodium:setup-fesvr rhodium:build-sail
moon run rhodium:simulator--simple-rv2wide-rva23--rsim
```

To build software and run it on the same simulator, see the
[local CoreMark example](../DEVELOPING.md#validate-at-the-owning-boundary).
For custom configurations or low-level flags, use the parameterized local task:

```sh
moon run rhodium:setup-fesvr
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:local-simulator
SOC=simple CORE=spike ISA=rva23 moon run rhodium:local-simulator
SOC=mini CORE=spike ISA=rva23 moon run rhodium:local-simulator
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:local-simulator
```

The [test inventory](test-configs.txt) lists the canonical CI configs;
each SoC has one target descriptor, shared across simulator variants.
Each variant has its own build directory and attestation, and carries a copy
of the descriptor beside its binary. The `SOC`/`CORE` selectors above remain available locally;
all artifact identities include the explicit ISA for software and ACT consumers.

Setup requires Python 3.9+, initializes the shared
[`riscv-isa-sim`](../riscv/riscv-isa-sim/) submodule, applies Rhodium's
adjacent ordered patch series to a temporary source tree, and installs FESVR
and the Spike libraries under `.tools/`. RHEG uses the same gitlink and patch series for
instruction disassembly; neither consumer modifies the submodule checkout.

The Single and Tiled harnesses attach `CHIDPIMemory` to their external SN-F
channels. Mini instead contains synthesizable `CHIRam`. Each config has an
independent artifact at `/tmp/rhodium-sims/<config>/obj/VTestDriver`, so
switching configurations cannot reuse generated RTL for the other SoC. The
shared Verilator `TestDriver` exposes only clock, reset, and exit; UART traffic
crosses the PTY inside the harness. Set
`BUILD_ROOT` when a different artifact root is required. Building a simulator
does not require or embed a target program.

The Moon task passes `SOC` and `CORE` to the host-side emitter. The emitter
selects one hart binding and elaborates it inside the chosen shape's harness.
Test specializations may still provide a harness module path. Every selection emits the
same parameterless `SoCHarness` Verilog top contract, allowing `TestDriver.v`
to remain shared. There is no runtime variant enum or hardware selector.

## Run OpenSBI

Initialize the pinned OpenSBI source and build generic `FW_JUMP` firmware for
either single-core SoC:

```sh
moon run rhodium:opensbi-setup
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:opensbi-elfs--firmware
SOC=simple CORE=spike ISA=rva23 moon run rhodium:opensbi-elfs--firmware
```

The build derives the firmware, next-stage, and writable FDT addresses from the
same target description as the simulator. BootROM passes the SoC's hardware
DTB in `a1`; FW_JUMP copies it to RAM using `FW_JUMP_FDT_ADDR`, applies normal
OpenSBI fixups, and passes that address to S-mode. A build-local OpenSBI patch
initializes firmware-owned HTIF reset directly; the console uses the DT-discovered
UART at its advertised speed. No transport node or separate embedded DTB is
required. Generated firmware and layout metadata are under
`/tmp/rhodium-software/<soc>/opensbi/`.
OpenSBI requires a linker capable of producing RISC-V PIEs. When the selected
GNU cross-linker lacks that support, select a complete LLVM installation with
`OPENSBI_LLVM=/path/to/llvm/bin`.

Run a caller-provided S-mode ELF linked at the `next_stage_address` recorded in
`layout.json` after building `opensbi-elfs--firmware`:

```sh
SOC=simple-rv5stage-rva23 NEXT_STAGE=/absolute/path/to/next-stage.elf moon run rhodium:sim-opensbi-run
```

FESVR loads the next-stage ELF with its existing auxiliary-payload facility
and boots from `fw_jump.elf`. OpenSBI owns the firmware's `tohost` and
`fromhost`; an S-mode next stage terminates through SBI system reset rather
than defining a second HTIF mailbox. OpenSBI itself contains no embedded
application. Run the repository's tiny S-mode SBI test image with:

```sh
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-opensbi-test
SOC=simple CORE=spike ISA=rva23 moon run rhodium:sim-opensbi-test
```

The initial test requires one bootable RV64 hart, IMA,
Zicsr/Zifencei/Zicntr, and enough writable RAM for the firmware, a 2 MiB-aligned
next stage, and a 64 KiB FDT reservation. Other cores and SoCs are selected by
those capabilities rather than by core name.

The generic workload runner selects UART logging to stdout, so OpenSBI and
Linux console messages appear in the ordinary test log and output checks.
Caller-selected `opensbi-run` uses the [UART output selection](#use-the-uart-terminal)
below.

## Run the Linux boot smoke

The [Buildroot port](../sw/buildroot-riscv/README.md) supplies a static `/init`
that reports userspace boot and powers off through Linux/OpenSBI. No BusyBox or
shell is included. Build the image on Linux:

```sh
moon run rhodium:linux-setup
SOC=simple-spike-rva23 moon run rhodium:sim-linux-test
```

Use `linux-elfs` for build-only and `sim-linux-run` for run-only. The latter
also runs a Linux-built bundle on macOS through the normal simulator and
`PROGRAM_MANIFEST` flow. See the port guide for descriptor/DTB transfer and
binding commands. Firmware owns HTIF; the kernel is an auxiliary ELF, and its
initramfs is embedded. The profile uses one hart and 128 MiB of Linux-visible RAM.
`LINUX_TIMEOUT=1800` and `LINUX_MAX_CYCLES=500000000` bound runs.

CI publishes build-only Linux image bundles for compatible Simple RVA23 targets;
see the [artifact contract](../sw/buildroot-riscv/README.md#qualification-limits).
It does not boot these images. Boot qualification remains deferred, with the
intended sequence Simple Spike, RV5Stage, then RV2Wide, each with RVA23.

## Use the UART terminal

By default, every harness creates UART DPI model 0 and prints `UART DPI model 0 PTY: <path>`
to stderr on startup. Open that slave path in a terminal client while the
simulator is running. The PTY is raw and byte-transparent, independent of the
FESVR console; firmware accesses the actual UART MMIO registers and serial pins.
The path is process-local and goes away when the simulator exits.

Select output-only logging at runtime with `+uart-log=/absolute/path/uart.log`,
or `+uart-log=-` for stdout. This creates no PTY and leaves UART RX idle.
The log preserves decoded UART bytes exactly and is created or truncated for
each run. Open/write failures fail the simulation. Serial timing, FIFOs, and
framing checks still run normally; logging does not bypass the UART hardware.
The selection applies to model 0 and requires no simulator rebuild.

The `sim-run` and `sim-opensbi-run` Moon tasks expose this as `UART_LOG`:

```sh
SOC=simple-rv5stage-rva23 BINARY=/absolute/path/program.elf \
  UART_LOG=/tmp/uart.log moon run rhodium:sim-run
SOC=simple-rv5stage-rva23 NEXT_STAGE=/absolute/path/next-stage.elf \
  UART_LOG=- moon run rhodium:sim-opensbi-run
```

Omit `UART_LOG` for an interactive PTY. Automated workload runs use
`+uart-log=-` and capture UART output in each test's existing `.log` file,
including it in required/forbidden output checks and cached execution evidence.

Each `SoCHarness` accepts an elaboration parameter `uart_oversample_divisor`
(1–65535, default 1). Program the same divisor into the target UART; reset
divisor zero also behaves as one. At the configured SoC clock frequency,
the serial bit rate is `clock_frequency_hz / (16 * divisor)`. Terminal-client
baud settings do not change this simulated timing. A different divisor requires
specializing the harness's exported design and rebuilding; there is no runtime
baud autodetection. Framing is 8-N-1. PTY input is queued across reset.

This does not add a BootROM console or select `/chosen/stdout-path`. A target
must configure and use its UART. The driver's cycle limit still applies, so
set `HTIF_ARGS=+max-cycles=...` appropriately for interactive programs.

Test all byte values through a real external PTY client with:

```sh
SOC=mini CORE=rv5stage ISA=rva23 moon run rhodium:sim-uart-pty-test
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-uart-pty-test
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:sim-uart-pty-test
```

<a id="export-rv5stage-soc-events-to-perfetto"></a>

## Export SoC events to Perfetto

Expanded end-to-end ancestry is still under integration. See the current
[SingleCoreRV5StageSoC tracing limit](../chi/home/README.md#inclusive-home-event-tracing)
before attempting a new traced build.

The harness uses [partial tracing](../rhodium/event/README.md): supported Flow
paths retain their edges while opaque boundaries are reported as ancestry gaps.
Affected occurrences carry `ancestry_unknown` in Perfetto; they are not silently
treated as independent roots. Invalid contracts and unsafe lineage structures
still reject the build.

Tracing is opt-in on the normal simulator and run targets. It supports RV5Stage
and RV2Wide on Mini, Simple, and Tiled, with an explicit supported ISA selection:

```sh
SOC=simple CORE=rv5stage ISA=rva23 RTL_BACKEND=circt TRACE=1 TRACE_FILE=/tmp/single-core-rv5stage-soc.pftrace moon run rhodium:sim-smoke
SOC=simple CORE=rv5stage ISA=rva23 RTL_BACKEND=circt TRACE=1 TRACE_FILE=/tmp/program.pftrace BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
SOC=simple CORE=rv5stage ISA=rva23 RTL_BACKEND=circt TRACE=1 TRACE_FILE=/tmp/program.pftrace.gz BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
SOC=tiled8core CORE=rv5stage ISA=rva23 RTL_BACKEND=circt TRACE=1 TRACE_FILE=/tmp/tiled.pftrace.gz BINARY=/absolute/path/to/multihart.elf HTIF_ARGS='+boot-harts=0,1 +permissive +max-cycles=2000000 +permissive-off' moon run rhodium:sim-run
SOC=mini-rv2wide-rv64imacb RTL_BACKEND=circt TRACE=1 TRACE_FILE=/tmp/rv2wide.pftrace BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
SOC=simple-rv2wide-rv64imacb TRACE_FILE=/tmp/rv2wide-smoke.pftrace TRACE_PROCESSOR=/path/to/trace_processor_shell moon run rhodium:sim-trace-smoke
```

Choose a fresh trace path: the exporter overwrites the selected output file.
Open the resulting `.pftrace` in Perfetto. Traced builds live in
`/tmp/rhodium-sims/<soc>-<core>-<isa>-trace/`, separate from ordinary builds. Add
`COSIM=1` to compose both passes; the directory then ends in `-trace-cosim`. The
trace flag selects an event compilation pass on the same SoC elaboration used by `TRACE=0`;
it does not select a different hardware configuration. `TRACE=0`
(the default) neither instruments RTL nor links the optional exporter.

RV2Wide's [pipeline tracing contract](../cores/superscalar/README.md#pipeline-event-tracing)
includes separate age-slot tracks and delayed load/multiply/divide completion.
Its trace smoke uses the existing scalar cosim ELF even when `COSIM=0`; no Sail
installation is required for tracing alone. It checks both lane identities,
packet ancestry, stage timing, and service-to-register-write ancestry.

### Branch prediction accuracy

Use the shared report on a completed RV5Stage or RV2Wide trace:

```sh
python3 sims/branch-prediction.py /tmp/program.pftrace.gz \
  --trace-processor /path/to/native/trace_processor_shell
python3 sims/branch-prediction.py /tmp/program.pftrace.gz \
  --trace-processor /path/to/native/trace_processor_shell \
  --start-cycle 10000 --end-cycle 20000 --format json > /tmp/branch-prediction.json
```

The command imports once with the native Perfetto executable; no Python Perfetto
package or download wrapper is required. `TRACE_PROCESSOR` may supply its path.
It detects the core automatically; `--core rv5stage` or `--core rv2wide` selects
a core type when a trace contains both. Matching instances are aggregated.
Cycle windows use inclusive start and exclusive end retirement cycles; the
default is the whole trace, including boot and printing. `--top N` limits the
PC/instruction entries ranked by absolute next-PC misses (default 20).

Accuracy is correct predictions divided by retired control transfers
(conditional branches, JAL, and JALR, including compressed forms). MPKI is
next-PC misses per thousand total retired instructions. Both RV2Wide age slots
count; speculative attempts, stalls, replays, traps, and deferred RF writes do
not. The results measure the effective frontend prediction after local repairs,
not raw BTB hit rate. RAS-action mismatches are reported independently across
all retirements, including nonbranches. No control transfers means undefined
accuracy, not 100%. Old RV2Wide traces without the captures must be regenerated;
missing/invalid captures, ambiguous shared tracks, and import errors fail instead
of producing a partial accuracy report. JSON output includes the selected cycle
window, totals, and ranked PCs.

### Trace emission and display

For host emission, `emit-soc-harness.rhm --backend circt --trace OUTPUT_DIRECTORY shape core ISA`
prints MLIR and writes `soc_events.json` and `soc_events.h` into an existing
output directory. RTL and descriptors come from one compilation result; the
header additionally includes the selected SoC clock frequency.

Direct invocation of a traced binary requires `+rheg-trace=/absolute/path`.
The same binary can run different target programs and trace destinations.
Optionally set `RHEG_PERFETTO_TRACKS=/absolute/path/to/vector-tracks.json`
when running the traced binary or `TRACE=1 moon run rhodium:sim-run`. The binding passes the
[shared-track configuration](../rheg/README.md#shared-tracks)
to the common exporter; it never infers grouping from labels. Use exact site IDs
from that build's descriptor. This combines mutually exclusive mode sites without
changing RTL or lineage; changes to the configuration need no simulator rebuild.
Existing simulator binaries must first be rebuilt with this binding version.
Choose a filename ending in `.gz` to enable streaming gzip compression in the
C++ exporter; other names retain raw protobuf output. Open the completed gzip
file directly in Perfetto. Compression preserves all events, fields, and edges.
Unlike raw traces, gzip files require finalization before native import; normal
exit and timeout both finalize them, but abrupt termination can leave a truncated file.

External-memory checkpoints observe each accepted CHI transfer once, grouped
under `memory`: `memory/chi.req` for requests into memory, `memory/chi.rsp`
for control responses, `memory/chi.rxdat` for write data into memory, and
`memory/chi.txdat` for read data returned by memory. RX/TX directions are relative
to memory, not the core. Slice names are decoded CHI opcodes; named captures
retain transaction/routing metadata without dumping complete data payloads.
These are transfer observations, not additional pipeline stages or transaction
residencies. Requests and incoming write data inherit the Home transaction that
caused them, including buffered victim writebacks. Each DBID response inherits
its write request. Each write DAT also inherits its slot's DBID response, and
the final Comp inherits every accepted DAT beat of that write. Each returned
read DAT inherits its read request. Home requester responses inherit the
retained Home transaction.

The host access engine retains each accepted FESVR command as the owner of all
generated CHI request fragments and write-data transfers until the final host
response is accepted, including errors. It emits no host checkpoints. Without
a caller-supplied checkpoint at the opaque DPI boundary, host-originated ancestry is
unknown in partial tracing; instruction-originated ancestry remains independent.

The trace also includes the frontend's S0 → S1 → S2 and core's Decode → Execute → Memory
→ WB stage events. See the [core tracing contract](../cores/rv5stage/README.md#pipeline-event-tracing)
for transfer predicates, squash behavior, payloads, and the distinction between
WB arrival and retirement. These pipeline events inherit accepted S0 occurrences through
the buffered packet/parcel assembly path. Scalar and vector lookups converge on
the cache-owned `dcache/s1.access` track; caller capture is separately visible as
`dcache/s2.resp` or `vector/memory.result`. Dependencies follow modeled
arbitration, translation, and storage; unsupported paths retain explicit ancestry gaps.
The `dcache/arrays.tags` and `dcache/arrays.data` tracks show actual tag/data
SRAM port requests one cycle before their synchronous responses, including the
winning snoop, refill, or store-service owner when a core lookup replays.

It also includes the [private-cache outer CHI channels](../cores/rv5stage/README.md#private-cache-outer-traffic)
as `icache/chi.*` and `dcache/chi.*` labels, including request, response, refill-data,
writeback-data, and snoop transfers. These use compact named control fields,
not full cache-line payloads. Transaction ancestry follows declared Flow/storage
contracts, never matching transaction IDs or addresses.

Slash-separated annotations form collapsible groups: `core/s2.decode` appears as
`s2.decode` under `core`, and `dcache/chi.txreq` as `chi.txreq` under `dcache`.
Dots preserve ordering within a group rather than creating additional nesting.
The complete label is retained in each event track's static description for queries.

The trace uses the SoC's configured frequency (currently 100 MHz for SingleCoreRV5StageSoC),
not the testbench delay or timer timebase. Tracks identify stages; instruction
slices show mnemonics, with full assembly in their arguments. See the
[RHEG display contract](../rheg/README.md#perfetto-display-and-queries) for timing,
metadata, and SQL queries. Only the initial reset epoch is supported by this
driver. Exit and timeout flush the final settled cycle. A timeout returns failure
but leaves an importable prefix; output after an export/I/O failure is incomplete.

The optional build uses Moon and the [RHEG exporter dependencies](../rheg/README.md#streaming-to-perfetto).
That guide also lists the offline source-tree variables for JSON and the Spike
disassembler. Set `BUILD_JOBS` to bound native compilation (default 4).

## Run a target

Run any FESVR-compatible target binary through an already-built simulator:

```sh
SOC=simple CORE=rv5stage ISA=rva23 BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
SOC=mini CORE=rv5stage ISA=rva23 BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
SOC=tiled8core CORE=rv5stage ISA=rva23 BINARY=/absolute/path/to/program.elf moon run rhodium:sim-run
```

`HTIF_ARGS` places optional FESVR host arguments before the target binary, and
`TARGET_ARGS` places arguments after it. The simulator passes this process
argument vector through VPI to `DirectMemoryHtif`. FESVR owns ELF parsing,
segment loading, entry-point discovery, `tohost`/`fromhost` polling, and exit
status; the Moon task and RTL do not implement a separate binary loader.
The Verilator binding removes the simulator-owned `+rheg-trace=`,
`+cosim-corrupt-order=`, `+max-cycles=`, and `+load-through-chi` options before
passing arguments to FESVR. The native runtime validates instrumentation options;
requesting tracing or corruption testing in a build without that feature fails.

SingleCoreRV5StageSoC and TiledSoC DPI RAMs register their native backing stores during
clocked reset, before FESVR starts. Each instance's existing hardware identity
and configuration supply its physical window; no separate memory-map declaration
is needed. FESVR reads,
writes, and clears in that physical window access the same native byte store
as CHI, in chunks up to 64 KiB. Other ranges, including MMIO, retain normal
target transactions; accesses crossing a registration boundary are split.
Use `HTIF_ARGS=+load-through-chi` to load entirely through the target transport.
MiniRV5StageSoC has no registered native RAM and uses target transactions.

This is a cold-boot optimization, not a coherent runtime debug interface.
The cores must remain in the boot ROM without accessing registered RAM until
the entry is published. Fast access closes before publication; runtime HTIF,
including signatures and mailboxes in dirty cache lines, always uses CHI.
Warm reloads and concurrent native memory access are not supported by this path.

After ELF loading completes, the C++ transport writes `1` to the ACLINT MSIP
register of each selected hart at the fixed `0x02000000` ACLINT base, waking
nonzero harts before hart zero while the shared entry remains zero. It then
writes the reported entry point to the SoC's configured 64-bit boot-address
register through the ordinary memory request path. The harness supplies that
address through DPI from its SoC configuration. Normal HTIF polling starts only
after every blocking write completes; hardware contains no host-only boot
sequencer or entry handshake. Every hart starts at the ROM reset address and
waits in `WFI`; a selected hart wakes, polls the shared entry until publication,
clears its own MSIP, and jumps with `a0 = mhartid` and `a1 = embedded DTB address`. Changing
binaries or the selected hart set does not require rebuilding RTL. Zero entries
and ELF loading writes overlapping the boot register are
rejected. Publishing the entry last provides one release point after all selected
harts have received their wakeup. Startup errors report a nonzero exit.

The simulator option `+boot-harts=` selects explicit decimal hart IDs. It
accepts comma-separated IDs and inclusive ascending ranges, for example
`+boot-harts=0`, `+boot-harts=0-7`, or `+boot-harts=0,2,4-7`. Omission selects
hart zero. Empty items, descending ranges, duplicates, multiple options, and
IDs outside the ACLINT MSWI architectural limit are rejected. There is no
`all` spelling: explicit IDs keep topology out of the DPI ABI. Program-target
descriptors publish their implemented `harts` list so suite runners can choose
a valid selection.

Outside registered initial-image ranges, `DirectMemoryHtif` presents FESVR's abstract memory chunks as one-outstanding,
one-to-eight-byte transactions with 64-bit addresses and data. It never widens
device reads or synthesizes read-modify-write for narrow writes. Target XLEN
may be 32 or 64. `FesvrRequester` uses the SoC's physical map and Home service
descriptions to select coherent `ReadClean`/`WriteUniquePtl` for cacheable RAM
or `ReadNoSnp`/`WriteNoSnpPtl` for non-cacheable regions. RAM chunks may be
fragmented into aligned transfers; MMIO must be an exact, aligned, supported
1/2/4/8-byte access. Unmapped, forbidden, or unsupported accesses fail before
device traffic is issued. Target and protocol errors stop FESVR with failure.

The requester retains no cache lines and reports Invalid for every snoop.
Runtime `tohost`/`fromhost` polling and signature reads observe dirty RV5Stage cache
lines without reserving a special mailbox address range. The same endpoint
can access platform devices, including the boot-address register and UART.

## SoC software suites

Run the complete profile-selected upstream ISA suite, benchmarks, both CoreMark
variants, Embench-IoT, SKL vector suites, the bounded Bringup-Bench suite,
configuration-exact ACT, and OpenSBI validation on selected Simple SoCs.
After installing the [Moon prerequisites](../DEVELOPING.md#validate-at-the-owning-boundary)
and the ACT dependencies below:

```sh
python3 -m tools.ci.catalog
moon run rhodium:program-test-setup rhodium:opensbi-setup
moon run rhodium:target--simple-rv5stage-rva23 rhodium:target--simple-spike-rva23
python3 -m tools.ci.catalog --soc simple-rv5stage-rva23 --soc simple-spike-rva23
moon exec rhodium:software--simple-rv5stage-rva23 rhodium:software--simple-spike-rva23 --upstream deep --on-failure continue --concurrency 1
```

Use one target to run one implementation, or substitute `software--simple-rv2wide-rva23`.
Every Simple configuration includes the six general native suites, ACT, and OpenSBI;
RVA23 also includes SKL and Highway. This local inventory is deliberately broader
than hosted enrollment: for example, the CoreMark port and OpenSBI still reject
RV32 targets. An unsupported suite does not
prevent catalog preparation or running other suites. Serial execution bounds simulator and compiler load;
`--on-failure continue` still exercises independent suites after a failure. The individual
`sim-isa-test`, `sim-benchmark-test`, `sim-coremark-test`, `sim-coremark_scalar-test`,
`sim-embench-test`, `sim-bringup-test`, `sim-skl-test`, and `sim-highway-test` targets remain available for
focused execution. SKL and Highway require Simple RVA23. CI schedules these program suites and
ACT independently for Spike, RV5Stage, RV2Wide, and RV3Wide; Bringup-Bench runs the full
bounded inventory in four shards per config, with two workers per shard.
CI also validates OpenSBI on these configs. Each ACT lane uses its own UDB projection and
generated test inventory.

The full ISA adapter selects upstream physical-environment tests from the
concrete target profile. Both Simple RVA23 implementations select RV64
I/M/A/F/D/C, Zba/Zbb/Zbs/Zicond, and Zicboz groups.
For a target advertising Sv39 and M/S/U modes, it also selects each applicable
group's upstream `-v-` virtual-environment tests. Here `-v-` means virtual
memory, not the RISC-V vector extension. Targets advertising Zicclsm include
`ma_data` in the physical and applicable virtual inventories; ISA smoke also
checks its physical variant. Privileged-platform groups remain outside this ISA adapter; ACT keeps
its own independent selection and limitations. The adapter consumes upstream
Makefrag inventories, so additions to selected groups are included automatically.

Run the smaller, single-hart ISA selections on any core in Mini, Simple, or Tiled:

```sh
moon run rhodium:program-test-setup
SOC=mini CORE=rv5stage ISA=rv32max moon run rhodium:sim-isa-smoke-test
SOC=mini CORE=rv5stage ISA=rva23 moon run rhodium:sim-isa-smoke-test
SOC=mini CORE=spike ISA=rva23 moon run rhodium:sim-isa-smoke-test
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:sim-isa-smoke-test
SOC=tiled8core CORE=rv2wide ISA=rva23 moon run rhodium:sim-isa-smoke-test
SOC=tiled8core CORE=spike ISA=rva23 moon run rhodium:sim-isa-smoke-test
```

Run the target-capability-filtered upstream multihart benchmarks with eight
harts on `tiled8core`:

```sh
SOC=tiled8core-rv5stage-rva23 moon run rhodium:sim-tiled-mt-benchmark-test
SOC=tiled8core-rv2wide-rva23 moon run rhodium:sim-tiled-mt-benchmark-test
SOC=tiled8core-spike-rva23 moon run rhodium:sim-tiled-mt-benchmark-test
```

Each command is independently runnable. CI gives each config its own job, so
one slow or failing Tiled run cannot suppress another config's result.
All three Tiled cores run the same multihart manifests in CI. Slow runs remain
visible as timeouts, not as core-specific exclusions.

Selection follows each concrete SoC's core profile and covers representative
integer arithmetic, branches, loads/stores, multiply/divide, atomics, bit
operations, conditional zeroing, and cache zeroing where an upstream group exists.
Compressed profiles also run the compressed-instruction test. ISA groups and
word-sized smoke operations follow target XLEN. The pinned upstream has no RV32
CBO-zero group; manifests record this coverage gap. Every selected ELF must fit the
actual RAM window, including zero-filled BSS; oversized tests fail preparation
rather than being silently skipped. Physical assembly tests use no
runtime-allocated stack; virtual-environment tests bring their own upstream
page-table, stack, and trap runtime. The complete and smoke ISA selections both bind their
manifests to the generated target description and require a matching simulator
attestation. Smoke results and target descriptions live under
`$PROGRAM_BUILD_ROOT/<config>/isa-smoke/`, independently of the full single-core
suites. The existing runner executes every selected test even after failures.
ISA smoke still boots only hart 0. The separate tiled multihart selection builds
each workload for eight workers and boots harts 0–7 for the workloads selected
by the target's extensions. Eight workers divide the upstream matrix benchmark's
16 rows evenly while exercising shared barriers and data through the coherent mesh.
The private build overlay reports a successful HTIF exit only after every
selected hart reaches its exit; a nonzero exit from any hart fails the run.
ACT and the complete program suites remain restricted to Simple compositions.

Run the same model-checked litmus7 path on `tiled4core` with any core implementation.
All litmus entrypoints use this four-hart topology; eight-hart benchmarks use `tiled8core`.
Smoke selects a fixed 64-case subset for CI on RV5Stage, RV2Wide, RV3Wide, and Spike;
full selects every case supported
by the target's ISA and hart count (3,443 at the current upstream pin). Each
case boots only the one to four harts it needs:

```sh
moon run rhodium:litmus-setup
SOC=tiled4core CORE=rv5stage ISA=rva23 LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir moon run rhodium:sim-litmus-smoke-test
SOC=tiled4core CORE=rv2wide ISA=rva23 LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir moon run rhodium:sim-litmus-smoke-test
SOC=tiled4core CORE=spike ISA=rva23 LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir moon run rhodium:sim-litmus-smoke-test
SOC=tiled4core CORE=rv5stage ISA=rva23 LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir LITMUS_FULL_SHARD_INDEX=0 LITMUS_FULL_SHARD_COUNT=8 moon run rhodium:sim-litmus-full-test
SOC=tiled4core CORE=spike ISA=rva23 LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir LITMUS_FULL_SHARD_INDEX=0 LITMUS_FULL_SHARD_COUNT=8 moon run rhodium:sim-litmus-full-test
```

The builder consumes the generated target descriptor, emits separate ELFs and
a target-bound manifest under `$PROGRAM_BUILD_ROOT/tiled4core-<core>-<isa>/litmus-smoke/`
or `litmus-full/`, and checks reported histograms against the pinned upstream
Herd RVWMO model with `lrscdiffok`, which permits SC to another address within
the LR reservation set. The model abstracts physical reservation layout, without
checking granule bounds. `LITMUS_SMOKE_RUNS` and `LITMUS_FULL_RUNS` each default
to one sample per case; increase them when the extra simulated time is useful.
The explicit `LITMUS7` and `HERD7` executables are required. For source-tree tools,
also supply `LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir` and
`HERD7_LIBDIR=/path/to/herdtools7/herd/libdir`. CI builds herdtools7 from
commit `7a64d9d8480ae02d9065b2778b4f2d473c6595ae`; local runs should use
the same revision for comparable results. No tool is downloaded by the workload
tasks. The full profile is manual only; CI runs smoke for all three cores.

For parallel full execution, run `litmus-full-elfs` once, then invoke
`sim-litmus-full-run` for shard indexes `0` through `LITMUS_FULL_SHARD_COUNT-1`
with the same count and different indexes; `sim-litmus-full-test` combines the
build with one shard run. After all shards finish, run
`SOC=tiled4core CORE=<core> LITMUS_FULL_SHARD_COUNT=8 moon run rhodium:litmus-full-report`; it fails if any shard is missing, mismatched, or
contains a failure. Shards partition the entire supported inventory.
Each shard writes atomic `results.json` checkpoints under
`litmus-full/results/shard-<index>-of-<count>/`; rerunning an interrupted shard
resumes completed cases only when the manifest, simulator, and run limits are
identical. Use a new `PROGRAM_BUILD_ROOT` after changing any of those inputs.
The result distinguishes build failures, model-forbidden observations, cycle
limits, and wall-timeouts. A partial checkpoint has `complete: false` and a
nonempty `pending` list; only complete shards count toward full coverage.
No forbidden observation is a bounded test result, not a proof of memory-model
compliance or of observing every allowed outcome.

For explicit subsets, `sim-litmus-test` uses the same litmus7 builder and model
checker. `LITMUS_CASES` selects names and `LITMUS_RUNS` controls samples:

```sh
SOC=tiled4core CORE=spike ISA=rva23 LITMUS_CASES=MP,LB+ctrls LITMUS7=/path/to/litmus7 HERD7=/path/to/herd7 LITMUS7_LIBDIR=/path/to/herdtools7/litmus/libdir moon run rhodium:sim-litmus-test
```

Scalar benchmarks are `median`, `qsort`, `rsort`, `towers`, `vvadd`, `memcpy`,
`multiply`, `mm`, `dhrystone`, and `spmv`. Target-native builds also select the
upstream `vec-memcpy`, `vec-daxpy`, `vec-sgemm`, and `vec-strcmp` workloads when
the concrete SoC advertises V. Their GNU `-march` and `-mabi` options are derived
from the exact core profile. This mode lets the compiler use every extension
that the concrete system advertises; it does not imply that every benchmark
contains an instruction from every extension. Use `BENCHMARK_MODE=baseline` to
reproduce the former `rv64imafdc_zicsr_zifencei`/`lp64d` compiler target for
historical comparisons.
Baseline mode selects only scalar workloads. The upstream PMP benchmark
requires capabilities outside this platform.
These are compatibility selections, not a list of tests proven to pass. Any
selected workload failure fails its suite; there are no expected-failure masks.

`sim-coremark-test` builds the pristine pinned EEMBC sources for the concrete RV64
target and produces one `coremark.riscv` using the standard performance seeds.
It defaults to one iteration and requires the known list, matrix, and state
CRCs. CoreMark reports that this is shorter than its scoring duration; that is
expected because this is a functional simulation workload, not a performance
score. Override `COREMARK_ITERATIONS` to exercise a longer run. The port reads
`mcycle`; its ticks-per-second, ISA flags, ABI, and RAM linker window come from
the concrete SoC target descriptor. The upstream benchmark sources remain
unmodified in the submodule.

`sim-coremark_scalar-test` uses the same upstream sources, 32-bit types, seeds, and
CRC requirements, but compiles with GCC auto-vectorization disabled via
`-fno-tree-vectorize`. It produces a separate `coremark_scalar.riscv` and
manifest. Both variants run in CI and use separate build caches and results.
Use `coremark_scalar-elf` to build without running the simulator. Compare their
instruction reports to isolate the effect of auto-vectorization; neither
one-iteration functional run is a CoreMark score.

`sim-embench-test` builds all 19 workloads from the recorded upstream Embench-IoT
development-tree revision for the concrete RV64 target. Each executable uses
the upstream lifecycle and result-verification path, then returns that result
through HTIF without adding an output stream. The default `EMBENCH_SCALE=1`
and `EMBENCH_LOCAL_SCALE=1` run each kernel once, while
`EMBENCH_WARMUP_HEAT=0` disables performance warmup. The adapter materializes
build-only source copies with that local scale and records every upstream local
scale in the manifest; the submodule remains unmodified. The functional
`xgboost` profile evaluates ten deterministic samples, one with each expected
class. It includes one expected model miss and requires the pinned model's
exact 9-correct result. This replaces the upstream scale-one verifier's vacuous
zero threshold while keeping RTL simulation bounded. The manifest records the
sample indices and expected count. This is a functional simulation suite, not
a standards-conforming Embench performance score. Score publication
additionally requires the unmodified upstream sample set, scale, warmup,
timing, normalization, and reporting methodology.

`sim-bringup-test` builds the pinned Bringup-Bench inventory for the concrete RV64
target, one bounded ELF per workload. The pinned submodule remains pristine; the
ordered [Bringup-Bench patch series](../sw/bringup-bench-patches/) is
applied to a build-local copy and participates in the ELF cache key. Its
bare-metal port hashes all `libtarg_putc`
output and checks its expected hash before writing the ordinary
HTIF completion word; a normal return from `main` without `libmin_success`
fails. The default includes every benchmark in upstream `BMARKS`; a build or
runtime failure is not an exclusion. For a short local port check, set
`BRINGUP_BENCHMARKS=bubble-sort,blake2b,fft-int` with `sim-bringup-test`, or use
`bringup-elfs` to build without execution. The manifest records the full
upstream count, exact selection, expected hashes, target fingerprint, and ELF
metadata. CI and the local Simple software aggregate include all 108 workloads from this
same bounded suite and report any failures or timeouts. CI uses eight
deterministic shards and two workers per shard for each of
`simple-spike-rva23`, `simple-rv5stage-rva23`, `simple-rv2wide-rva23`, and
`simple-rv3wide-rva23`, with
one shared ELF build for compatible targets. `BRINGUP_TIMEOUT` defaults to
600 seconds per workload; `BRINGUP_MAX_CYCLES` remains 100 million cycles.
Local `sim-bringup-run` and `sim-bringup-test` accept `PROGRAM_SHARD_INDEX` (zero-based) and
`PROGRAM_SHARD_COUNT`; the default remains one unsharded run. Sharded results
are saved under `results/shard-INDEX-of-COUNT` without overwriting other shards.
The expensive workloads use patched, bounded input sizes and their own pinned
output hashes; unchanged workloads retain upstream references. For example,
checkers performs one depth-two search, bubble-sort sorts 128 values, LZ77
compresses and decompresses 256 bytes once, pi-calc generates 100 digits, and
rho-factor samples 4- through 8-bit inputs. These are functional integration tests, not equivalent benchmark
scores or substitutes for running the original upstream workloads.

`sim-skl-test` runs the [SiFive Kernel Library port](../sw/skl-riscv-baremetal/)
on Simple RV5Stage, RV2Wide, RV3Wide, and Spike with `ISA=rva23`. Upstream's CMake
catalog selects every target-supported suite except X390 variants and standalone
scalar-reference suites (28 at the pinned revision). All test-input and benchmark
cases run without numerical/reference or clobber checking. A suite-completion
marker with workload/benchmark counts is required in addition to HTIF pass.
Use `COSIM=1` on RTL to check architectural execution against Sail, as CI does;
this does not check SKL's mathematical accuracy. Spike and non-cosim runs are
execution smoke tests. Use `skl-elfs` for build-only execution or
`sim-skl-run` for an existing shared manifest; the normal cache, simulator,
cosim, JSON/JUnit, and CI artifact flows apply. CMake 3.23+ is required to build.
Pack/unpack/transpose use cheap deterministic source patterns and do not pre-fill
write-only destinations; other input generation is unchanged. Benchmark output
contains integer cycle/instruction counters without floating-point throughput
formatting. See the [port contract](../sw/skl-riscv-baremetal/README.md) for details.

```sh
moon run rhodium:skl-setup
SOC=simple-rv5stage-rva23 COSIM=1 moon run rhodium:sim-skl-test
```

`sim-highway-test` builds the [Highway vector workloads](../sw/highway-riscv-baremetal/)
from repository-owned benchmark drivers linked with the pristine Highway
submodule. It neither patches nor compiles upstream's hosted benchmark sources.
The single bounded profile covers algorithms, dot/delta, all 28 benchmark math
functions, VQSort, hashes, LeMac, hash tables, Iguana, and B-trees. The port owns
fixed repetitions, deterministic inputs, single-worker execution, and C++/TLS
startup. Numerical reference comparisons and hosted timing calibration are not
run. Each ELF requires a nonempty `HIGHWAY-RESULT: PASS` completion; integer
guest counters are diagnostic, not official performance scores. CI runs the
same profile on every Simple RVA23 core with Sail cosim on RTL.

```sh
moon run rhodium:highway-setup
SOC=simple-spike-rva23 moon run rhodium:sim-highway-test
SOC=simple-rv5stage-rva23 COSIM=1 moon run rhodium:sim-highway-test
SOC=simple-rv2wide-rva23 COSIM=1 moon run rhodium:sim-highway-test
```

Use a bare-metal compiler with C headers and `libm`, not only an assembler.
Highway additionally requires the matching GNU C++17 compiler and libstdc++.
CI installs a checksum-pinned GCC/Newlib release via
`bash tools/install-riscv-toolchain.sh` (x86-64 Linux); local builds accept
`RISCV_CC=/path/to/riscv64-unknown-elf-gcc`.

`PROGRAM_BUILD_ROOT` defaults to `/tmp/rhodium-program-tests`; each suite
writes beneath the complete config key, keeping execution results separate.
Each suite writes
a manifest, build log, per-test execution logs, `results.json`, and `junit.xml`.
Benchmark builds also write `instruction-report.json`, with executable
instruction counts, compressed counts, unknown-decoding counts, and canonical
mnemonic frequencies from no-alias disassembly. Their manifest records the
concrete target and its fingerprint, exact compiler options, normalized ELF ISA
attributes, source/compiler provenance, exclusions, and ELF checksums. The
runner rejects a target-bound manifest unless the simulator attests the same
profile fingerprint.
The runner requires confirmed HTIF success and executes the entire manifest,
including tests following a failure. Empty selections and missing/modified ELFs
are errors. Results include exact simulator commands for reruns.

CI builds program suites once per distinct ELF build specification and runs the
shared binaries on every selected compatible SoC. Execution sharding does not
duplicate the shared ELF builds. The shared build
artifacts contain `manifest.json`, an instruction report when available, and every selected ELF at the manifest's
relative path, including ISA binaries without a filename extension. Extract an
archive to an empty directory and bind it to the intended simulator target:

```sh
python3 sw/build/bind.py --manifest /absolute/path/to/suite/manifest.json \
  --target /absolute/path/to/simulator/program-target.json \
  --output /absolute/path/to/suite/run-manifest.json
SOC=simple-spike-rva23 PREBUILT_SIMULATOR=/absolute/path/to/simulator/VTestDriver PROGRAM_MANIFEST=/absolute/path/to/suite/run-manifest.json moon run rhodium:sim-bringup-run
```

Use the matching `sim-isa-run`, `sim-benchmark-run`, `sim-coremark-run`, `sim-coremark_scalar-run`,
or `sim-embench-run` target for other program suites. These targets execute existing
ELFs without compiling them; binding rejects incompatible build inputs or
modified ELFs, and execution still requires the exact simulator attestation.
The usual `*-test` commands continue to build and run. For compilation using
an existing descriptor, set `PREBUILT_PROGRAM_TARGET=/absolute/path/to/target.json`.
Platform tests use this same artifact flow. `sim-litmus-smoke-run` executes
a bound litmus archive without litmus7 or a compiler. `sim-opensbi-run-suite`
executes a bound firmware/payload archive. Compatible ISA and boot layouts can
share firmware; each execution supplies its own SoC DTB from BootROM.
Both commands accept `PROGRAM_MANIFEST`
and `PREBUILT_SIMULATOR` as above, retain their suite-specific checks, and do
not compile software. Their corresponding `*-test` commands build and run locally.
Mini/Tiled ISA-smoke archives remain attached to their per-config results. The
simulation job separately publishes its hand-written smoke ELFs, and ACT
publishes its generated ELF archive.

`PROGRAM_JOBS` defaults to one; `PROGRAM_TIMEOUT` defaults to 300 seconds per ELF.
SKL and Highway use `SKL_TIMEOUT=900` and `HIGHWAY_TIMEOUT=900` because each ELF contains an entire kernel family.
Tiled multihart benchmarks and tiled litmus smoke have separate 600-second
defaults (`TILED_MT_BENCHMARK_TIMEOUT` and `LITMUS_SMOKE_TIMEOUT`).
`PROGRAM_MAX_CYCLES` defaults to ten million; benchmarks, CoreMark, and
Embench-IoT, SKL, and Highway use 100 million. These are safety budgets, including loading,
not measured performance requirements. Override `BENCHMARK_MAX_CYCLES`,
`COREMARK_MAX_CYCLES`, `EMBENCH_MAX_CYCLES`, `SKL_MAX_CYCLES`, or `HIGHWAY_MAX_CYCLES` when diagnosing timeouts.
Benchmark CI uses the [whole-ELF regression contract](#whole-elf-cycle-regressions), not exact cycle equality.
SKL and Highway check architectural execution
through cosim on RTL rather than numerical output; other suites retain their
documented result checks.

CI selects ISA tests, benchmarks, both CoreMark variants, Embench-IoT, SKL, Highway, and ACT on pull requests and
pushes to `main`; manual dispatch selects the complete configured matrix. The program suites consume
each core's exact-commit executable, with the matching patched Spike runtime
where needed. ACT builds or reuses one verified, complete profile-specific ELF
inventory for each single-core SoC, then partitions it across independent
execution jobs consuming that SoC's exact-commit executable. The
[CI policy guide](../tools/testing/DEVELOPING.md#ci-ownership) documents shard allocation.
Spike shards restore the producer's pinned libraries.
ISA/benchmark/CoreMark/Embench-IoT binaries and complete ACT ELF bundles are cached
by their build inputs. Eligible executions can also reuse the evidence described
below. Full Linux suite validation remains
necessary before treating these new lanes as required branch-protection checks.
CI also runs the focused eight-hart benchmarks on all three Tiled cores.

### Execution evidence reuse

CI can reuse successful native software and ACT simulator output when the exact
executable, resolved shared libraries, selected ELFs and auxiliary files, run
options, runner contract, and host environment match. Current-commit simulator
attestation and input checks still run first. A hit rechecks the raw log against
the current functional checks, Sail-completion requirement, and performance
expectations; it does not restore a green job verdict. Results record whether
execution was reused and the originating commit and CI run.

Local reuse is opt-in:

```sh
RHODIUM_EXECUTION_CACHE=/tmp/rhodium-execution-evidence \
  SOC=simple-rv5stage-rva23 COSIM=1 STATS=1 moon run rhodium:sim-coremark-run
```

Use the same environment variable with `sim-arch-test-run` for ACT. Set
`RHODIUM_FORCE_FRESH_EXECUTION=1` to execute again, or select **force_fresh**
when manually dispatching CI. The Python runners also accept `--execution-cache`
and `--force-fresh`. Forced fresh execution cannot be combined with the native
runner's separate `--resume` option.

Missing, invalid, or unavailable evidence falls back to execution. Failed,
timed-out, and incomplete executions are not published for reuse. A functional
pass with a performance-only failure is reusable, because every replay applies
the current expectations again. CI restores exact keys only and publishes
complete successful functional evidence only from `main`. Litmus, multihart,
trace, platform, and harness jobs remain fresh.

### RTL statistics

Build with `STATS=1` to collect RTL `stat_count` declarations:

```sh
SOC=mini-rv5stage-rva23 STATS=1 BINARY=/path/to/program.elf moon run rhodium:sim-run
```

This is a compile-target option, independent of `TRACE` and `COSIM`, supported
by rsim, direct Verilog, and CIRCT. It changes neither the SoC selection nor the
hardware generator parameters. See the [declaration and pass API](../rhodium/statistics/README.md).
It enables authored sites. RV5Stage and the shared RV2Wide/RV3Wide implementation declare the following small catalog;
the shared L1I/L1D declare cache sites separately for each instance.

| Counter | Sampled event | Baseline tolerance |
|---|---|---|
| `retired_slotN` | Successful architectural retirement in slot N, not delayed register writeback | ±1% |
| `issue_N` | Cycles admitting exactly N instructions into execution | ±5% |
| `icache_miss` | Accepted demand refill, excluding prefetches and repeated stalled lookups | ±5%, floor 2 events |
| `dcache_miss` | Accepted demand refill/acquisition, including ownership upgrades, excluding prefetches and uncached accesses | ±5%, floor 2 events |
| `dcache_eager_clean` (RV3Wide) | Eager writeback accepted by a miss slot, not a dirty-victim hint or copyback completion | ±5%, floor 2 events |
| `mispredict_direction` | Conditional taken/fallthrough disagreement | ±5%, floor 2 events |
| `mispredict_direct_target` | Wrong direct/conditional target after direction agrees | ±5%, floor 2 events |
| `mispredict_indirect_target` | Wrong non-return indirect-jump target | ±5%, floor 2 events |
| `mispredict_return_target` | Wrong return/coroutine-pop target | ±5%, floor 2 events |
| `mispredict_nonbranch` | Stale target, direction, or stack-action prediction on a nonbranch | ±5%, floor 2 events |
| `mispredict_ras_action` | Stack-action mismatch with no earlier prediction error | ±5%, floor 2 events |

RV5Stage reports `retired_slot0` and `issue_1`. RV2Wide adds `retired_slot1`
and `issue_2`; RV3Wide additionally reports `retired_slot2` and `issue_3`.
All slots are required even when their measured count is zero.

Issue counters count speculative admissions, not just ultimately retired
instructions. Zero-issue cycles are derived by subtracting the nonzero issue
buckets from the non-reset cycle count.
Sum retirement slots for instruction count, and weight issue buckets by width for
issued instruction count. Neither requires a new RTL counting primitive.
Mispredict categories partition **winning MEM recoveries**, not retirement or
frontend-local repairs. Older faults, replays, or WB redirects suppress these
events. Priority is nonbranch, conditional direction, return/indirect/direct
target, then RAS-only. RV5Stage uses the effective predicted successor to infer
taken/fallthrough; RV2Wide additionally observes its retained direction prediction.
Thus an error corrected entirely inside Fetch is not a MEM misprediction.
Cache counts measure physical demand transactions (including vector/PTW traffic),
not an architectural load/store miss rate. Transaction-level CHI retries do not
increment them again.

The successful `RHODIUM-PERF:` record is a plain JSON map, such as
`{"cycles":2509,"rtl/soc/hart/core/issue_1":296}`. The harness always reports
`cycles`; `STATS=1` adds every RTL counter, including zero counts. RTL names use
`rtl/<instance path>/<counter>`, relative to the compiled top; a top-level
counter named `cycles` is `rtl/cycles`, distinct from the harness value.
Path components escape `~` as `~0` and `/` as `~1` to keep names unambiguous.
Counts exclude reset and stop on the
first HTIF exit edge, before drain. The native program runner retains them in
`results.json` and, for enrolled suites, `performance.json`. Enrolled RTL suites
compare them against per-instance expectations alongside cycles. Failed/incomplete runs do not publish
a successful execution record.

### Whole-ELF cycle regressions

Every successful native ELF run records simulated cycles from reset release to
the first observed HTIF exit. This includes loading, boot, benchmark work, and
reporting, but excludes subsequent cosimulation drain. It requires no guest
instrumentation and is not a benchmark-region score. Spike's count describes
the Spike-backed harness, not predicted hardware performance; compare each
configuration only to its own baseline.

CI collects `benchmark`, `coremark`, `coremark_scalar`, `embench`, `bringup`,
`skl`, and `highway` on Simple RVA23 with RV5Stage, RV2Wide, RV3Wide, and Spike,
plus the existing eight-hart benchmarks on the corresponding Tiled RVA23
configs. Existing jobs and shards publish compact `performance-…` artifacts containing
`performance.json` and display the per-ELF counts in the job summary. Functional
failures still fail CI and cannot become baselines.

The runner reports missing config/suite baselines and uploads measurements
without failing for missing numbers. Once a reviewed
baseline is checked in, canonical Linux/rsim runs fail on a change greater than
±5% for cycles, including unexpectedly large speedups. Baselines map workload
names directly to expected numbers:

```json
{
  "dhrystone.riscv": {
    "cycles": 411763,
    "rtl/soc/hart/core/issue_1": 185420,
    "rtl/soc/hart/l1i/icache_miss": 37
  }
}
```

This illustrates the format, not an authoritative set of expected values.
Tolerances come from the shared policy in `program-test/performance.py`, not
individual baseline files. The allowed delta is
`max(expected * percent / 100, absolute)`; zero baselines never require division.
An omitted expectation means collect and report without comparison. Required
counter kinds must still be present in simulator output, and every counter with
an expectation must be present at its exact instance path. The importer fills
in all measured values from a complete successful run.
Software, compiler, and RTL changes are compared against these expectations
without requiring matching hashes or fingerprints. Added or renamed tests require
a baseline inventory update. Simple RTL runs use
the CI `cosim-stats` variant. Tiled and Spike use `normal` and compare whole-ELF
cycles only. Other platforms/backends/variants
record measurements but do not compare them to canonical expectations.

Download one CI run's compact artifacts and import them explicitly:

```sh
gh run download RUN_ID --pattern 'performance-*' --dir /tmp/rhodium-performance-results
python3 sims/program-test/performance.py summary --results /tmp/rhodium-performance-results
python3 sims/program-test/performance.py import --results /tmp/rhodium-performance-results
```

Use a fresh download directory per run. Import requires every shard of each
included config/suite to have completed with functional success, identical inputs and
simulator provenance. It writes reviewable files under
`program-test/performance-baselines/`; review and commit those numbers separately.
CI never updates them. Every run uploads newly collected numbers, even when
the performance gate fails or an existing baseline has an invalid test inventory.
After an intentional change, review these measurements and explicitly import
the affected results. A performance-only failure does not prevent import;
a functional failure, timeout, or incomplete shard set does.
The [contributor guide](DEVELOPING.md#whole-elf-performance-baseline-maintenance)
describes qualification and update ownership.

## Architectural certification tests

The ACT4 integration selects suites from the configured core's UDB description.
It uses the [generated UDB catalog](../socs/README.md#risc-v-udb-configuration-catalog)
to select the DUT architecture and Sail to compute expected results. Install
Python 3.10+, Ruby 3.2+ with Bundler, GCC 15+ with Binutils 2.44+, CMake,
and GMP development headers first. On macOS, also install the
[Sail 0.20.3 compiler](https://github.com/rems-project/sail/blob/0.20.3/INSTALL.md)
and set `SAIL_COMPILER` to its executable path; Linux setup downloads
a checksum-pinned compiler automatically:

```sh
moon run rhodium:arch-test-setup
SOC=simple-rv5stage-rva23 moon run rhodium:sim-arch-test
SOC=simple-spike-rva23 moon run rhodium:sim-arch-test
SOC=simple-rv5stage-rv32max moon run rhodium:sim-arch-test
SOC=simple-spike-rv32max moon run rhodium:sim-arch-test
```

Spike ACT retains the full selected ISA and reports known Sail reference-model
differences without filtering affected tests; see the [Spike guide](../cores/spike/README.md).

Set `PYTHON=/path/to/python3` for setup if the default Python is too old. Setup
initializes the pinned `sw/riscv-arch-test` and `riscv/sail-riscv` submodules,
installs Python and Ruby dependencies under `.tools/`, and builds the Sail
0.16 model from the pristine submodule plus its ordered
[`patch series`](../riscv/sail-riscv-patches/series). The model lives in an
identity-keyed `.tools/` directory, not in the submodule checkout. Normal
simulator dependencies are still required; see [Build a simulator](#build-a-simulator).
On Apple Silicon it also installs native Z3 5.0.0 in the local UDB cache,
working around the pinned UDB installer's Linux-only library download.

`local-act-config` only prepares and validates the Sail/platform files.
The selected config supplies its core-specific UDB and a generated
`platform.json`; RAM bounds and the entry point come from the shared SoC
description, not per-core Make files. Both cores use the same platform policy
for a given shape and ISA, while reference expectations retain implementation
choices such as writable CSRs and ASID width. ACT currently supports the
Simple shape. Configuration and ELF outputs remain keyed by the full config.
`act-source` copies the clean pinned ACT checkout into the build root and
applies Rhodium's adjacent
[`riscv-arch-test-patches`](../sw/riscv-arch-test-patches/) series there.
`act-generate` stages the
handwritten tests from that materialized tree and runs ACT's canonical generator
into the same build-root tree, including vector suites whose generated assembly
is intentionally not tracked. The upstream submodule remains unmodified.
`local-act-elfs` does both before validating UDB through ACT and generating
self-checking ELFs for every test matching the generated UDB configuration. It
replaces the configuration's generated ELF files before building, so an older
core profile cannot leave stale tests in the suite; reference intermediates
remain cached.
`sim-arch-test` builds the selected simulator and executes those ELFs through ACT's
upstream runner. After a successful build, `sim-arch-test-run` reruns the existing
ELFs without regenerating the bundle. An empty ELF directory is an error.
Outputs and per-test logs live under
`/tmp/rhodium-arch-test`; set `ACT_BUILD_ROOT` to change that location.
`ACT_SAIL`, `ACT_VENV`, `ACT_TESTGEN`, `ACT_PATCH_SERIES`, and
`ACT_BUNDLE_PATH` select installed tool locations or inputs.
`SAIL_COMPILER` selects a locally installed Sail 0.20.3 compiler, and
`SAIL_BUILD_JOBS` controls model build parallelism. After setup,
`SOC=simple-rv5stage-rva23 moon run rhodium:sail-alias-check` checks the
GEILEN-dependent `mideleg`/`mie`/`hie` SGEIE alias in the configured model.
The adapter also writes `results.json` and `junit.xml` beside ACT's `summary.log`,
accounting for every generated ELF and rejecting missing results.
For distributed execution, `ACT_SHARDS=4 ACT_SHARD=0 moon run rhodium:sim-arch-test-run` runs the
first of four deterministic, disjoint partitions. Run indices 0 through 3 to
cover the full suite. Each shard writes its inventory and results under
`shards/<index>/`; the default `ACT_SHARDS=1` runs the complete inventory.
Partitioning never filters by extension or prior test results.
`RISCV_CC` and `ACT_OBJDUMP` select compiler tools.

Generation always considers all extensions. ACT selects applicable tests using
UDB's implemented (including implied) extensions and each test's parameter
constraints; Moon does not maintain a separate extension filter.
The reference configuration maps UDB's `ASID_WIDTH` to Sail's `memory.asidlen`,
so `satp.ASID` expectations match the configured core's implemented width.

Selection is not a claim that every candidate has passed. The reference adapter
projects RV32Int, RV32Max, and RVA23, including their exact vector geometry; it is not a
universal UDB-to-Sail projection. ACT's `include_priv_tests` is always true: privileged
tests are selected by the same UDB extension and parameter constraints as all
other tests, without a separate harness exclusion.
Generation attempts all selected tests even if some fail, and reports an overall
failure in that case. `sim-arch-test-run` can exercise the ELFs that did build.
The full DUT device and PMA map is not modeled for this stage. Sail retains its
reference interrupt devices, while the DUT macros use the shared Simple SoC's ACLINT and
direct UART/PLIC MMIO; the selected zero-PMP configurations permit those
physical accesses from every tested privilege. Build, reference-model, and DUT
failures in newly selected suites are surfaced normally, not silently excluded;
they need diagnosis before claiming coverage.

The runner translates confirmed HTIF completion into ACT's `RVCP-SUMMARY`
protocol. ACT sends diagnostic strings through FESVR's buffered HTIF `write`
syscall, using one mailbox command per string. On RV32, a single aligned pointer
store publishes the request atomically, unlike a split 64-bit console command.
The target waits for `fromhost` acknowledgment before reporting pass or fail;
the per-ELF log retains the first mismatch and trap context.
`ACT_MAX_CYCLES` defaults to ten million cycles; `ACT_TIMEOUT` defaults to 300
seconds per ELF. `ACT_JOBS` defaults to one simulator at a time;
`ACT_BUILD_JOBS` defaults to two compilation/reference tasks at a time. The shared
CI lane sets `ACT_FAST=1` to omit bulk disassembly; leave it at its default of
zero when generating local disassembly for debugging. The shared
driver also accepts `HTIF_ARGS='+permissive +max-cycles=N +permissive-off'`
for ordinary `run`; the permissive brackets keep FESVR from treating a
simulator option as the ELF name.

These tests complement the separate `sw/riscv-isa-tests` (`riscv-tests`)
source dependency. A passing integer run does not establish full architectural
certification. Upstream documents the framework in the
[ACT4 guide](https://github.com/riscv/riscv-arch-test/blob/act4/README.md).

## Focused validation

Run the genuine execution smoke for any system:

```sh
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-smoke
SOC=simple CORE=spike ISA=rva23 moon run rhodium:sim-smoke
SOC=mini CORE=rv5stage ISA=rva23 moon run rhodium:sim-smoke
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:sim-smoke
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-boot-test
SOC=mini CORE=rv5stage ISA=rva23 moon run rhodium:sim-boot-test
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:sim-boot-test
```

The ordinary smoke payload follows ISA selection, independent of core: RVA23
exercises integer, vector, Zvbb and vector FP; RV32Max exercises integer vectors
and FP32, while RV32Int uses integer-vector operations without FP. The FP32 smoke
checks shared scalar/vector arithmetic, conversions and flags, masked updates,
memory round-trips, and ordered reduction. The supported traced SingleCoreRV5StageSoC
build adds one compressed instruction for its disassembly check.

Run the LR/SC progress validation through normal FESVR loading and coherent
signature collection with:

```sh
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-lrsc-test
SOC=mini CORE=rv5stage ISA=rva23 moon run rhodium:sim-lrsc-test
SOC=tiled8core CORE=rv5stage ISA=rva23 moon run rhodium:sim-lrsc-test
```

All three targets exercise word/doubleword constrained loops in Bare and Sv39
modes, including cache-line and page crossings and halfword instruction starts.
MiniRV5StageSoC keeps page tables within its 64 KiB RAM. TiledRV5StageSoC uses its ordinary
harness and `+boot-harts=0-7` to release all eight harts onto shared counters.
Builds and six-value
signatures stay under `BUILD_ROOT/lrsc-test/<soc>/`. Each execution has a
20-million-cycle limit. See the [validation scope](DEVELOPING.md#lrsc-system-validation);
Ziccrse advertisement is owned by the validated SoC profiles, not this test target.

The smoke starts with `tohost` cleared, executes RV64I instructions on
RV5Stage, stores the passing value into a dirty L1D line, and succeeds only
after the coherent FESVR requester observes that write. It uses the same `run`
path as an external target binary.

`boot-test` runs the same handoff checks at ELF entries `0x80002000` and
`0x80003000` through one compiled simulator and ROM per SoC. It verifies the
runtime register value, primary hart ID, and embedded DTB pointer and magic.

The Simple RVA23 software lane checks Zihintntl across the core configurations
through the normal ELF loader and coherent HTIF path:

```sh
SOC=simple CORE=rv5stage ISA=rva23 moon run rhodium:sim-zihintntl-test
SOC=simple CORE=spike ISA=rva23 moon run rhodium:sim-zihintntl-test
```

The payload uses Sv39-translated data accesses, checks all four hints and
compressed aliases when C is available, and tests a hinted FP load when D is
available. It accepts architecturally valid no-op hints and verifies that dirty
data remains authoritative after coherent transactions. FESVR reads the final
signature coherently. The payload makes no timing or allocation assertions.

Contributor binding, structural, and lowering checks are documented in
[`DEVELOPING.md`](DEVELOPING.md#focused-validation).

The [embedded Sail reference](cosim/README.md) supports opt-in scalar co-simulation
for Mini/Simple RV5Stage `rv64imacb` builds through `COSIM=1`. It checks ordered RTL
observations against private reference memory and explicit device-read replay,
using the normal FESVR loader. Its bounded smoke is not full-profile validation;
see the component's supported-event limits before running other software.

These simulators always use CIRCT-inferred memories. To validate a
design-and-technology SRAM mapping while reusing this harness, driver, FESVR
transport, and smoke payload, run `moon run rhodium:mapped-smoke`; see the
[`vlsi/sim` guide](../vlsi/sim/README.md). Keeping mapped simulation there
prevents technology policy from entering this package or the SoCs.
