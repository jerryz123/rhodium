<!-- Explains how to implement, extend, and validate Rhodium frontend layers. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing Rhodium frontend layers

Read the [layer reference](README.md) for the author-visible contracts of every
bundled layer and the [frontend contributor guide](../DEVELOPING.md) for the
elaboration lifecycle. This document covers layer placement, shared expansion
machinery, and the process for changing the selectable language surface.

## Layer boundary

A layer adds notation, types, static information, or authoring policy over
existing hardware semantics. It may use the kernel, frontend support, approved
core APIs, and an analysis that is explicitly part of the feature contract. It
must not import:

- another layer;
- `foundation.rhm` or `standard.rhm`;
- a backend or formal engine;
- the optional standard library.

Move machinery used by more than one layer to [`../support/`](../support/)
instead of creating a layer dependency. Keep reusable circuits and protocols
that need no syntax or static-information extension in [`../../std/`](../../std/)
or the relevant domain library. The authoritative dependency inventory and its
enforcement live in the [Rhodium contributor guide](../../DEVELOPING.md).

```mermaid
flowchart LR
  Layer["one layers/*.rhm file"] --> Support["../support/*"]
  Layer --> Kernel["../kernel.rhm"]
  Layer --> Core["../../core/*"]
  Support --> Kernel
  Support --> Core
  Kernel --> Core
  Standard["../standard.rhm"] --> Layer
```

The arrow into a layer comes only from profile composition. No layer-to-layer
arrow is legal.

Boolean any/all reductions preserve each list element as a separately packed
operand of `rtl.any` or `rtl.all`. The frontend handles empty
identities and returns `Bool`; backends choose their reduction implementation.
Other utilities that require a packed word, such as popcount, retain packing.

`comb.rhm` validates defaultless `mux_lookup` through the shared
`FiniteEnumType` and `MuxLookupSelectorType` protocols. Normalize nominal keys,
require exact coverage of the declared encodings, and lower through ordinary
`rtl.mux_lookup` with a typed don't-care default. Do not add a new IR operation,
assert enum validity implicitly, or substitute a valid member for unused
encodings. Keep explicit-default lookup semantics unchanged. The enum-mux
frontend and rsim fixtures cover coverage diagnostics, result surfaces, sparse,
wide, singleton, and one-hot enums, plus explicit recovery behavior.

## Static information and hardware surfaces

Rhodium uses Rhombus static information to retain an authoring surface while
runtime construction continues to produce ordinary core values and places.
The shared machinery is intentionally centralized:

| Support module | Responsibility |
|---|---|
| [`../support/fields.rhm`](../support/fields.rhm) | Hardware value, port, field, method, variant, and producer-surface keys; common dot, index, append, cast, and width-method dispatch |
| [`../support/vector.rhm`](../support/vector.rhm) | Literal and live vector assembly, static lane projection, and adjacent-pair tree construction |
| [`../support/hardware-methods.rhm`](../support/hardware-methods.rhm) | Receiver-owned method metadata and exact dispatch precedence |
| [`../support/hardware-types.rhm`](../support/hardware-types.rhm) | `hardware_type` declarations and family annotations |
| [`../support/hardware-literal.rhm`](../support/hardware-literal.rhm) | Immutable deferred packed descriptions and materialization |
| [`../support/generator-parameters.rhm`](../support/generator-parameters.rhm) | Generator binding syntax and substitution into dependent result surfaces |
| [`../support/instance-members.rhm`](../support/instance-members.rhm) | Precise member resolution for child instances |
| [`../support/mux-lookup.rhm`](../support/mux-lookup.rhm) | Typed mux-key normalization and selector protocols |
| [`../../../support/variants.rhm`](../../../support/variants.rhm), [`../../../support/hardware-enum.rhm`](../../../support/hardware-enum.rhm) | Pure enum/tagged-union schemas, nominal descriptors, member literals, and shared enum declaration |
| [`../support/clocking.rhm`](../support/clocking.rhm) | Ambient sync context, reset scopes, sync-child instantiation, and crossing evidence |
| [`../../../support/hardware-data.rhm`](../../../support/hardware-data.rhm), [`../support/mask-type.rhm`](../support/mask-type.rhm), [`../support/one-hot-selection.rhm`](../support/one-hot-selection.rhm) | Pure type/literal/finite-enum protocols and frontend selector construction |

Receiver membership in [`../support/fields.rhm`](../support/fields.rhm) validates exact scalar types before
choosing a representation. Multiple alternatives backed by constants (including
representation casts) become deduplicated exact-key `rtl.decode` rows with a
fully cared Boolean result and false default. Dynamic lists keep equality/OR
semantics; empty lists and single alternatives retain their simple forms.
Backends choose implementations from that existing relation; frontend code
contains no target selection. `is-one-of-test.rhm` checks relation preservation,
and the backend's authored membership scoreboard checks native and SV behavior.

Fixed-vector callbacks elaborate in ascending order. Keep descriptor
construction in `vector.rhm` and `bool.rhm`, with the shared lane machinery
in [vector support](../support/vector.rhm). Preserve literal-only construction
and the hardware field fallback for inferred lanes, including reset values
whose literal constructor carries no element information. Predicate reductions
feed separate operands to the existing Boolean operations. Selection and
conditional replacement use the ordinary typed mux builders. Check these
contracts with `vector-test.rhm` and the `vector-collections` rsim fixture.

Mask indexing is owned by `bool.rhm`. Host indices use the existing checked
static extraction. Hardware indices must be `Bits`; lower them through a
packed logical right shift and bit-zero extraction, preserving the full index
width. Core overshift semantics provide the false result outside the mask.
`mask-test.rhm` checks types, diagnostics, and the scalar lowering; the backend's
`mask_index.py` compares native, direct SV, and optionally CIRCT behavior,
including wide masks/indices and the standard scoreboard helper.

Index-to-mask construction also belongs to `bool.rhm`.
`Mask(n).from_index(index, ~valid: enable)` selects a zero/one seed of
`Bits(n)`, shifts it by the entire unsigned index, and casts the result to the
receiver's mask type. Existing fixed-width overshift semantics provide the
empty result for indices outside the lane range; do not narrow the index or
build a `2 ** index_width` intermediate. `MaskTypeDescriptor` retains the
descriptor's class surface, and the method returns `MaskValue` so aliases and
chained Bool-valued indexing work. The mask oracle covers native and direct-SV
results, disabled construction, narrow/wide indices, and lane boundaries.

`Mask.prefix` and `Mask.range` share `mask_prefix_bits` in the same layer.
Hardware prefixes compare each lane against the entire unsigned bound;
lanes at or above a narrow bound's maximum value specialize to false.
Host bounds clip before constructing a literal. Intersect the upper prefix
with the complement of the lower prefix for ranges, retaining both bounds'
independent widths. This uses existing comparisons and bitwise IR without
introducing arithmetic or shift support on Mask. Keep `MaskValue` results for
descriptor aliases and chained indexing. The mask oracle also checks prefixes
and intervals across 1–129 lanes, mixed host/hardware and 2/64/128-bit bounds,
full masks, empty/reversed ranges, and wide out-of-range endpoints.

Dot providers must decline syntax they do not own so the shared resolution
chain can continue. Preserve the documented precedence: receiver-owned methods,
then universal built-ins, then a visible receiver-first function. Field
providers must likewise decline call syntax. Add a new static-information key
only when an existing composable surface cannot carry the needed fact.

Whenever a feature returns a value, decide deliberately which surface the
result retains. Exercise the feature through every applicable producer—literal,
port, wire, register, mux, aggregate projection, memory read, cast, and instance
port—rather than testing only the declaration site.

Both `circuit` and `sync_circuit` preserve member types determined by required positional
parameters even when trailing keyword parameters configure the generator.
Their shared [call macro](../support/circuit-expansion.rhm) forwards keywords unchanged to the implementation and substitutes
only statically available member types independent of those keywords. This
keeps optional controls from erasing a payload's bundle fields and methods;
it does not infer conditional ports or keyword-dependent types. Cover this
boundary with `std-flow-static-test.rhm` and `generator-parameters-test.rhm`.

## Adding or changing a layer

The enum layer reexports the pure `hardware_enum` binding and supplies its lexical
`hardware_enum_definition` and `HardwareEnumFields` adapters. They add hardware
methods and exact value surfaces without creating a second descriptor or member
family. Pure descriptors carry encoding-family static information so aliases,
bundle fields, and instance ports recover the same hardware surface. Keep these
hooks lexical and preserve ordinary host annotation behavior outside the profile.

1. Confirm the feature belongs in a selectable layer using the frontend
   [extension-routing guide](../README.md#extension-routing).
2. Choose one owning file under this directory. A layer may expose several
   closely related forms when they share one semantic contract, but unrelated
   behavior should not be hidden behind the same import.
3. Express hardware construction through existing kernel operations and public
   core types. If the semantics require a new core operation, complete the core
   verifier and consumer work before exposing frontend syntax.
4. Reuse support protocols without importing another layer. If shared machinery
   is missing, add the smallest layer-neutral protocol under `../support/` and
   test both clients independently.
5. Export the public bindings from the layer file. Add the import to
   [`../standard.rhm`](../standard.rhm) only when the feature belongs in the
   curated `#lang rhodium` profile; `standard.rhm` must remain aggregation-only.
6. Add positive coverage for supported behavior and invalid fixtures for invalid
   uses of supported features. Do not add tests whose purpose is to prove an
   absent feature remains absent.
7. Update the public contract and layer map in [`README.md`](README.md), plus the
   authoritative dependency row in [`../../DEVELOPING.md`](../../DEVELOPING.md).

### Unsigned remainder

`comb.rhm` owns unsigned `%` and the `hw_urem` construction function. It handles
positive host divisors before calling the kernel: divisors too large to fit the
dividend width are identity operations, not truncated literals. Hardware operands
lower to core `rtl.urem`; do not infer a circular-index range from an addition.
The remainder host tests cover types, constant boundaries, and result surfaces;
the backend remainder oracle covers actual arithmetic and guarded zero divisors.

### Adding a hardware type

Use `hardware_type` for an extension-defined scalar family and implement only
the core type capabilities the representation actually supports. Nominal type
equality, packed width, literals, annotations, and result surfaces must agree.
For a structural aggregate or finite variant, follow the bundle, vector, enum,
or tagged-union machinery rather than adding a frontend-only core type.

Test at least declaration identity, specialization, ports, state, literals or
construction, equality where supported, packing and explicit casts, and misuse
through an incompatible type. A custom packed description should implement the
public `HardwareLiteral` protocol and remain immutable.

### Adding a hardware method

Prefer an ordinary receiver-first function when lexical extension is enough.
Use receiver-owned method metadata only when the method is part of a nominal
type declaration. Universal built-ins belong in the common field machinery
only when every matching hardware surface must provide the operation.

For dependent return types, attach the exact result annotation so chained field
and method access survives expansion. Test dispatch precedence, invalid
receivers, method/field collisions, and propagation through all producers that
claim to preserve the nominal surface.
Receiver-owned dispatch must decline unclaimed names, allowing declared fields
to resolve before the common method provider. Do not turn a field such as
`lookup` into a generic operation merely by attaching unrelated owned methods.

Enum and bundle methods share the same call-signature and result-metadata
builder. Both bind the receiver and return the function with its authored
parameter list intact. Do not rebuild a positional wrapper from binding names:
that drops keywords and defaults. The parameterized bundle binder additionally checks
the receiver's `BundleFamily`, obtains its normalized specialization arguments,
and closes over them before defining the method function. Dependent
argument/result checks and host conditionals therefore use the same concrete
parameters as the receiver, including absent conditional fields. The method
metadata carries a specialization-substituted result annotation. A dependent
result resolver supplies the eventual call's argument surfaces, including type
arguments that select a new specialization, without evaluating those arguments
again. This works for direct calls and extracted methods; the binder's function
still checks the actual result. Keep both halves: a permissive static surface is
not a runtime type check. Inferred registers transfer the initial/next value's
member surface without evaluating it again. Bundle fields and annotated vector elements use
the shared annotation-safe surface resolver: host generator arguments must not
be parsed as expressions before entering scope. These mechanisms must not add
hardware state or change the bundle's packed representation.

Immutable `.updated` dispatch lives in `support/fields.rhm`: vectors retain
selected-element replacement, while records take named replacements and reuse
the receiver's concrete descriptor with kernel record creation/projection.
Preserve the receiver's result static information so nested fields and owned
methods remain available. Do not implement replacement with overlapping drives
or introduce a separate record-update IR operation.

### Adding a clocked or conditional effect

Use [`../support/clocking.rhm`](../support/clocking.rhm) for ambient clock/reset
resolution and explicit-control rejection. A new effect used inside `when` or
`switch` needs an explicit collection and lowering protocol in the kernel. If
that protocol does not exist, reject the effect with
`kernel.reject_unsupported_conditional_effect` and provide author guidance;
never let it execute unguarded.

## Implementation map

`InterfaceDeclaration` implements the kernel's `CircuitDeclaration` protocol.
Its immutable name, nominal type, role, and optional array count describe a
boundary without active construction context. Share `direction_port_name` with
ordinary interface declarations, and bind endpoints to actual instance ports.
Check implementation metadata against real module boundary entities as well as
nominal identity and array membership. Do not reconstruct a declaration by
executing a recipe, or use a protocol display name as nominal identity.
The kernel owns attachment and validation timing; see its
[declaration lifecycle](../DEVELOPING.md#deferred-values-and-static-information).

Interface metadata and nested endpoint/trace views implement the core
`IRRemappable` protocol. Each owner reconstructs its own fields, using the shared
resolver for IR references, instance bindings, endpoints, arrays, storage
payloads, and event captures. Keep nominal interface descriptors shared and
immutable. Preserve cached nested endpoints through the resolver; do not rerun
frontend projection or construction callbacks during copying. Materialization
owns graph ordering and identity, following the [lowering guide](../../lowering/DEVELOPING.md).

`InterfaceEventGroup.parents` is set once during circuit construction, either by
the checkpoint's `~parents` option or `describe_interface_event_parents`. Share
local-endpoint normalization and preserve the annotation's identity and site
index when late binding. Reject repeated binding, finished modules, and hardware
conditionals. Consumers read the finalized selection after elaboration; parent
binding does not create operations, connections, or storage.

`InterfaceEventGroup.residency` optionally names local retained storage. Resolve
it only after circuit construction through `residency_storage`, allowing the
input checkpoint to precede the storage declaration. The event compiler owns
duration instrumentation; frontend metadata neither drives state nor emits DPI.

Interface trace contracts use one `InterfaceTransformGroup` representation for
inline adapters and named local endpoint relations. Declarations normalize
endpoint polarity with metadata-only connections; never emit functional
drives as part of certification. Stateful control sets are named within their
declaring module, and models retain local or immediate-child ownership.
`validate_interface_contracts` checks whole-instance adapter ownership. Diagram
extraction checks named relations against completed endpoint frontiers, catching
competing producers/consumers through wiring and hierarchy without banning
unrelated internal Flow. These are inspection invariants, not new core hardware
semantics. Diagram extraction and event occurrence expansion own hierarchy resolution;
the interface layer must not import either consumer.
Retained models may connect one input to multiple outputs sharing the same
named lifetime. Validate complete ordered output coverage in the model, keeping
endpoint-ownership overlap checks unchanged. Occurrence expansion reuses the
same retained controls for each route; instrumentation shares their shadow owner.
Retained banks keep entry control triples and a per-output grant matrix in
module-owned metadata. `interface_trace_retained_bank` binds that declaration
locally or through one immediate child, using the same endpoint ownership
validation as scalar retained contracts. Bank residency resolves after
elaboration; event analysis expands entries into ordinary retained/selection
plans and distinct sites. Do not create functional routing or storage while
declaring these contracts.

| Public area | Owning layer | Shared machinery | Representative tests |
|---|---|---|---|
| Packed expressions and selection | [`comb.rhm`](comb.rhm), [`bool.rhm`](bool.rhm), [`signed.rhm`](signed.rhm), [`expanding-arithmetic.rhm`](expanding-arithmetic.rhm) | fields, literals, exact and priority mux lookup, masks, one-hot selection | [`../../../rhodium/frontend/tests/comparison-test.rhm`](../../../rhodium/frontend/tests/comparison-test.rhm), [`../../../rhodium/frontend/tests/priority-mux-test.rhm`](../../../rhodium/frontend/tests/priority-mux-test.rhm), [`../../../rhodium/frontend/tests/concat-test.rhm`](../../../rhodium/frontend/tests/concat-test.rhm), [`../../../rhodium/frontend/tests/signed-test.rhm`](../../../rhodium/frontend/tests/signed-test.rhm), [`../../../rhodium/frontend/tests/expanding-arithmetic-test.rhm`](../../../rhodium/frontend/tests/expanding-arithmetic-test.rhm) |
| Nominal and structural data | [`enum.rhm`](enum.rhm), [`tagged-union.rhm`](tagged-union.rhm), [`one-hot.rhm`](one-hot.rhm), [`bundle.rhm`](bundle.rhm), [`vector.rhm`](vector.rhm) | fields, hardware methods, literals, variants, generator parameters | [`../../../rhodium/frontend/tests/enum-test.rhm`](../../../rhodium/frontend/tests/enum-test.rhm), [`../../../rhodium/frontend/tests/tagged-union-test.rhm`](../../../rhodium/frontend/tests/tagged-union-test.rhm), [`../../../rhodium/frontend/tests/bundle-test.rhm`](../../../rhodium/frontend/tests/bundle-test.rhm), [`../../../rhodium/frontend/tests/vector-test.rhm`](../../../rhodium/frontend/tests/vector-test.rhm) |
| State and effects | [`wire.rhm`](wire.rhm), [`sequential.rhm`](sequential.rhm), [`memory.rhm`](memory.rhm), [`sync-memory.rhm`](sync-memory.rhm), [`assertion.rhm`](assertion.rhm), [`dpi.rhm`](dpi.rhm) | clocking, fields, kernel effect lowering | [`../../../rhodium/frontend/tests/register-shorthand-test.rhm`](../../../rhodium/frontend/tests/register-shorthand-test.rhm), [`../../../rhodium/frontend/tests/memory-test.rhm`](../../../rhodium/frontend/tests/memory-test.rhm), [`../../../rhodium/frontend/tests/sync-memory-test.rhm`](../../../rhodium/frontend/tests/sync-memory-test.rhm), [`../../../rhodium/frontend/tests/assertion-test.rhm`](../../../rhodium/frontend/tests/assertion-test.rhm), [`../../../rhodium/frontend/tests/clocked-dpi-test.rhm`](../../../rhodium/frontend/tests/clocked-dpi-test.rhm) |
| Control, hierarchy, and domains | [`conditional.rhm`](conditional.rhm), [`hierarchy.rhm`](hierarchy.rhm), [`sync.rhm`](sync.rhm), [`clocking.rhm`](clocking.rhm) | clocking, instance members, mux lookup, kernel conditional lowering | [`../../../rhodium/frontend/tests/conditional-test.rhm`](../../../rhodium/frontend/tests/conditional-test.rhm), [`../../../rhodium/frontend/tests/nested-circuit-test.rhm`](../../../rhodium/frontend/tests/nested-circuit-test.rhm), [`../../../rhodium/frontend/tests/sync-test.rhm`](../../../rhodium/frontend/tests/sync-test.rhm), [`../../../rhodium/frontend/tests/clocking-test.rhm`](../../../rhodium/frontend/tests/clocking-test.rhm) |
| Interfaces and topology | [`interface.rhm`](interface.rhm) | fields, generator parameters, instance members | [`../../../rhodium/frontend/tests/interface-test.rhm`](../../../rhodium/frontend/tests/interface-test.rhm), [`../../../rhodium/frontend/tests/interface-array-test.rhm`](../../../rhodium/frontend/tests/interface-array-test.rhm), [`../../../rhodium/frontend/tests/interface-monitor-test.rhm`](../../../rhodium/frontend/tests/interface-monitor-test.rhm) |

Interface transform metadata remaps concrete implementation views and their
storage controls with the enclosing design. `InterfaceTransformGroup` implements
`MaterializationCheck` to revalidate interface contracts after materialization,
preserving storage controls in their owning module and eager checks for children.

Clocking declarations attach analysis-owned remappable metadata during normal
elaboration. The layer does not collect a dynamic environment or execute analysis.
The clock compile target enforces top ownership and environment consistency after
materialization. Keep conditional-effect rejection in the authoring layer.

## Validation

Run the smallest directly affected test set from the repository root. The test
wrapper supplies the persistent worktree-specific root unless one is supplied:

```sh
tools/run-racket-tests.sh \
  rhodium/frontend/tests/enum-test.rhm \
  rhodium/frontend/tests/enum-method-test.rhm
```

Then select the checks required by the change:

- Run `bash rhodium/frontend/tests/run-negative.sh` after changing diagnostics,
  annotations, or static-information rejection.
- Run `moon run rhodium:check-boundaries` after changing imports, moving machinery, adding a
  layer, or changing profile composition.
- Run `moon run rhodium:lop-test` after changing the curated or base profile surface.
- Run `moon run rhodium:frontend-test` for changes to shared layer or support machinery.
- Run the focused backend fixture when the elaborated core operation sequence or
  type shape changes.

Keep generated Racket, CIRCT, and Verilator artifacts out of version control.
