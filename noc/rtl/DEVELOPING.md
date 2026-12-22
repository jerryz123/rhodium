<!-- Guides contributors through implementing and validating NoC hardware from certified plans. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing NoC RTL

Read the [NoC RTL guide](README.md) for public component and integration
contracts, and the parent [`DEVELOPING.md`](../DEVELOPING.md) for pure-model,
proof, and planning ownership.

## Architecture and ownership

This directory is the only NoC layer that may construct hardware. It consumes
`RouterPlan` or `RouterFamilyPlan` values produced by the pure stack and may
use public `#lang rhodium` and standard-library APIs. It
must not import Rhodium core, frontend, backend, or CIRCT implementation
modules, construct proof certificates, or accept unchecked routing relations.

The system or tile that instantiates a router owns hierarchy and physical-link
wiring. NoC RTL owns only reusable realization of the supplied plan.
[`../check-boundaries.sh`](../check-boundaries.sh) enforces the package split.

## Implementation map

| Concern | Owner |
|---|---|
| Public facade | [`main.rhdl`](main.rhdl) |
| Validated route decoding | [`route-computer.rhdl`](route-computer.rhdl) |
| Protocol-neutral metadata boundaries | [`route-adapter.rhdl`](route-adapter.rhdl) |
| Fallback-aware allocation and cycle contract | [`allocator.rhdl`](allocator.rhdl) and [`allocator.rspl`](allocator.rspl) |
| Single-beat and uniform-family routers, physical-slot binding, and unused-local closure | [`router.rhdl`](router.rhdl) |
| Wormhole reservation and switching | [`wormhole-router.rhdl`](wormhole-router.rhdl) |
| Behavioral fixture designs | [`tests/`](tests/) |
| Rsim fixture exports and C++ drivers | [`tests/rsim/`](tests/rsim/) |
| Native runner | [`../../tools/testing/rsim/`](../../tools/testing/rsim/README.md) |

## Change a hardware realization

1. Start from the narrowest opaque plan that contains the required certified
   facts. Do not repeat topology or proof analysis in hardware code.
2. Keep route, origin, target, and site encodings derived from the plan; do not
   infer stable meaning from local array positions outside the owning plan.
3. Preserve the proof regime's runtime obligation. Escape-certified routers
   must continuously offer fallback choices when adaptive resources are not
   immediately available.
4. Keep protocol payloads behind the route-adapter boundary and reuse public
   ready-valid, VC, queue, matcher, and crossbar components.
5. Test route, arbitration, reservation, backpressure, and packet behavior in a
   compiled backend fixture. Do not add host snapshots of internal router
   operations or instances.
6. Update [README.md](README.md) when observable ports, timing, buffering,
   arbitration, packet retention, or hierarchy contracts change.

## Focused validation

When changing allocation, prove an instance with non-power-of-two input
count and check the stall rule. A grant reserves an input on the current
edge. Only acceptance advances that target's cursor. The allocator monitor
must prove the [crossbar's matching condition](../../flow/crossbar.rspl)
on the full offered matrix, including stalled targets. The Simple SoCs use
1×2, 5×7, 11×7 and 12×12 input-by-target matrices.

```bash
tools/rspecl-prove prove --design noc/rtl/allocator.rhdl --entry RouterAllocator 5 7
```

Keep [the router proof](router.rspl) independent of the compiled decoder:
expose the validated plan rows through `SimpleRouterConfig`. Relate each
pending sequence to its Queue contract. Check the complete request and
fallback masks against the oldest packet, including the zero masks for
empty inputs. Check cursor advance inputs against crossbar handshakes,
not merely offers. The allocator must discharge the
crossbar's matching premise on the wired pins; the only external premise
permitted by the [SimpleSoC inventory](../../socs/configs/formal.json) is
`requirement:valid-route`. Run all three SimpleSoC configurations after
changing the route relation, child contracts or wiring.

Run the pure-model, proof, and hardware-plan NoC suite from the repository root:

```sh
moon run rhodium:noc-test
```

The backend protocol group owns route-computer, router, assembled-network,
wormhole, escape-router, and router-family rsim fixtures:

```sh
python3 tools/testing/rsim/run.py --group protocols
```

That group also includes CHI and device fixtures and is broader than this
directory. Use the [rsim test guide](../../tools/testing/rsim/README.md)
to select individual fixtures. The [HDL test guide](../../tools/testing/circt/DEVELOPING.md)
owns lowering and HDL simulation. Repository test wrappers provide
the persistent worktree-specific compiled root.

For family-slot binding changes, select `noc-router-family` for generic routing
and backpressure behavior, plus `chi-family-noc` and `chi-router-composition`
for protocol integration. The composition fixture is emission/verification-only;
the other two have behavioral benches.
