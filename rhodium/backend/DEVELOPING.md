<!-- Guides maintenance of target-specific RTL emission and its semantic regression suites. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing hardware backends

Read [README.md](README.md) for imports, supported operations, representation,
DPI ABI, and deliberate limits. This guide owns implementation boundaries,
extension workflow, and validation. The [package graph](../DEVELOPING.md) owns
allowed imports; [test maintenance](../../tools/testing/DEVELOPING.md) owns CI
and generated-artifact policy.

## Architecture and ownership

`compile_program` selects a target. CIRCT, direct SV, and rsim share `RTLTarget`
for fresh verified RTL preparation. `.plan(prepared)` accepts an existing
`PreparedRTL` without preparing again, including instrumentation results.
`RsimTarget` configures that shared lifecycle: its plan factory captures the
selected partition strategy and optional SV binding. Option validation and
target identity remain in the backend adapter. Both
paths return the backend's artifact set: one RTL artifact, the rsim C++ model (with optional support header), or
that model with an SV/DPI binding.
Compilation owns requests/results; lowering owns copying and metadata remapping; each backend owns its representation. Frontend and Flow libraries
need no backend-specific branches.

The concrete emitters consume public core IR and cannot import frontend,
compilation, or analysis policy. Only target adapters import compilation.
`emit_circt`, `emit_module_circt`, and `emit_verilog` are internal implementation
utilities for targets and focused backend tests. Production drivers use an
explicit target and top through `compile_program`; there is no whole-inventory
program compilation API.

CIRCT emission produces MLIR; the external CIRCT pipeline owns optimization,
sequential/memory lowering, and SV export. Direct emission owns the complete SV
artifact without loading CIRCT. Keep representation helpers backend-local unless
a shared semantic responsibility actually belongs in core.

## Implementation map

| File | Responsibility |
|---|---|
| `circt-target.rhm`, `verilog-target.rhm` | RTL targets with shared ordinary/prepared plan construction |
| `circt.rhm` | CIRCT types, aliases, operation lowering, and textual MLIR |
| `verilog.rhm` | Opcode inventory, packed types, names, nets, state, and SV rendering |
| `rsim-target.rhm` | Rsim configuration and scheduling over shared RTL preparation, with optional SV binding |
| `rsim/plan.rhm` | Reduction lowering to predicates/Boolean chains before conditional planning, recursive type capability checks, occurrence bindings, dependency schedule, register/memory sinks, per-occurrence assertions, and scalar foreign calls |
| `rsim/decode.rhm` | Scalar constant and range folding, decode specialization and bounded native lookup tables |
| `rsim/array-updates.rhm` | Exact array-update recovery and read forwarding, using shared liveness pruning |
| `rsim/cse.rhm` | Scalar cast aliasing, exact expression sharing, and complete schedule-value remapping |
| `rsim/evaluation.rhm` | Pre-edge/output evaluation bodies, materialized constants, value/storage dependencies, shared schedule pruning, and ordered final consumers |
| `rsim/conditional.rhm` | Bounded placement of pure producers beneath selections, shared zero guards and explicit consumer guards in each evaluation phase |
| `rsim/register-arrays.rhm` | Exclusive array update/selection trees and their external leaves for direct next-state assignment |
| `rsim/regions.rhm` | Contiguous cost-based regions, exact value boundaries, shared constant references, and current-storage reads |
| `rsim/cache.rhm` | Experimental cache eligibility by backing lifetime and logical-resource invalidation masks |
| `rsim/layout.rhm` | Structured backing references, aggregate borrowing, and typed scratch allocation for each evaluation body |
| `rsim/arrays.rhm` | Element, fill, and affine-gather runs for existing vector constructors |
| `rsim/types.rhm` | C++ structs/arrays, per-artifact type interning, leaf normalization, canonical packing casts, typed masked merges, and decode comparisons, constants, and indexed tables |
| `rsim/emit.rhm` | C++ rendering of expressions, storage and array plans, bounded helpers, evaluation frames, and simultaneous commits |
| `rsim/rsim-bits.hpp` | Portable wide scalar carrier and explicit bit conversions |
| `rsim/sv-binding.rhm` | Scalar boundary validation, state-only output dependencies, SV wrapper, and C++ DPI bridge |
| `tests/rsim/` | Builder fixtures, standalone native harness, integer/state oracles, and optional direct-SV comparison |
| `tests/*-test.rhm` | Host contracts, prepared graph reuse, invalid uses, determinism, and source preservation |
| `tests/verilog/fixtures.rhm` | Builder-owned semantic fixtures shared by both backends |
| `tests/verilog/emit-{direct,circt}.rhm` | Explicit-target fixture emission |
| `tests/verilog/support.py` | Tool execution, logs, and packed stimulus tables |
| `tests/verilog/scalar_cases.py`, `state_cases.py` | Independent integer/state oracles |
| `tests/verilog/rtl.py` | Combined scalar, aggregate, hierarchy, and state bench |
| `tests/verilog/memory.py` | Synchronous-memory oracle and isolated per-width simulations |
| `tests/verilog/assertions.py`, `dpi.py` | Assertion and foreign-effect families |
| `tests/verilog/run.py` | Family selection and optional CIRCT comparison |
| `tests/verilog/run-integration.py` | Event and UART benches/native model |

### Representation invariants

Rsim keeps graph scheduling separate from C++ rendering. Its schedule is a
backend-private representation, not another public hardware IR. Resolve wire
and hierarchy bindings before scheduling typed dependencies. Forward static
record/vector projections through their constructors without scheduling sibling
fields; otherwise legal field-wise feedback appears as a whole-bundle cycle.
Carry the requested field/index path through lookup and one-hot muxes: schedule
the whole selector and the same projection from every branch, following core's
direct dependency semantics. Memoize by occurrence, source value, and projection;
whole-value requests remain distinct. Static scalar leaves of a cast from a
packed scalar become canonical bit slices before region formation, without
materializing the aggregate. These slices still depend on the whole packed
producer. A dynamic scalar lane read from the same cast becomes a private
`packed_index` step. It carries the enclosing vector's low bit and length,
and depends on both the packed producer and the full unsigned index.
Check bounds before computing the bit offset unless every index fits.
A miss returns zero even if adjacent record fields contain data. Narrow reads
use an unsigned shift and wide reads slice only the selected words.
Literal ROMs retain direct indexing into shared constant storage.
Whole-aggregate users and aggregate-valued projections retain their
materialization. Other computed aggregates keep whole execution followed
by typed projection. Register reads terminate dependency
walks; next-state expressions are separate sinks. Allocate register slots per
occurrence, even when preparation reuses a module definition.
Retain occurrence paths for diagnostics and emitted state comments. Scheduling
maps and storage descriptors belong to one compilation, never an elaboration cache.
Verified CDC metadata has no separate simulation action: keep its ordinary
register stages and storage, and apply the same root-clock checks to them.
Steps, ports, and state descriptors retain hardware types; only scalar operations
query a scalar width.
An optional `RsimKernel` binds pure calls to an exact module identity.
Intern calls by occurrence and entry before partitioning. The producer
may share a value across an offer, a successor and linked consumers.
Only the successor may depend on acceptance feedback. Preserve each
register slot, clock check, assertion and simultaneous commit. The
successor already includes reset. For a kernel with private state, stop
collecting the hierarchy at its boundary and allocate a zero-initialized
register per occurrence. Check the incoming clock against the root clock.
Schedule that register's successor with all other next-state sinks, so
evaluation and failed ticks cannot commit the model early.

Schedule linked combinational outputs by member so reverse readiness
can settle independently of forward data. A selected payload stays in
its original hardware type through an indexed mux. The caller owns the
packing adapter and proof of each direct connection. The backend never
imports the spec language.

`plan.rhm` owns the explicit pure-computation inventory used by capability
admission and conditional placement. Opcode namespaces do not imply purity.
Inputs and current-storage observations remain roots; ordered effects remain
separate consumers. Purity alone does not authorize expression sharing,
cross-evaluation caching, or moving a value across its users' lexical scopes.
Test dependency, ownership, and storage-allocation decisions on the structured
plans; reserve generated-text assertions for C++ representation and rendering
contracts, with executable oracles covering behavior.

`CppTypes.name` keeps standalone scalar expressions and public scalar ports in
uint64_t through 64 hardware bits. `storage_name` narrows private registers,
held read/foreign results, frame payloads, scalar boundary slots, and leaves
of records, vectors, and persistent memory arrays to unsigned 8/16/32/64-bit
words; wider leaves retain the wide carrier. Public aggregate ports use that
same recursive representation. Keep named records and native alignment; no
packing or reinterpretation of C++ object bytes defines hardware bit order.
Aggregate construction explicitly casts normalized scalar members to their
storage word, while scalar projections materialize ordinary arithmetic carriers.
Canonical packing widens compact leaves before shifting: C++ integer promotion
must never turn a byte/halfword shift into signed arithmetic or truncate a
32-bit member shifted into a 64-bit packed result. Vector-write helpers infer
enable, index, and element carriers independently. These representation choices
do not change evaluation, borrowing, bank selection, or commit ordering.
Frame addresses use their authored index width, not the memory depth: truncating
an out-of-bounds address could turn a skipped write into a valid write. Arithmetic
and imported scalar backing explicitly widen to uint64_t before operations;
functional DPI and the SV bridge retain their existing ABI.

Both rsim targets specialize `rtl.decode` selectors immediately after scheduling.
`specialize_values` propagates conservative known bits through constants,
canonical aggregate construction/projection, casts, slices, extensions, and
bitwise operations. Mutable state, memory, foreign results, and unsupported
operations remain unknown. A fully known scalar becomes a constant of its
original hardware type. Constant arithmetic wraps at the result width and
shifts saturate at that width. A known scalar mux selector forwards the chosen
arm or default. The pass leaves zero-divisor remainder behavior to the renderer.

For equality, disagreeing known bits prove inequality. For less-than, setting
unknown bits to zero or one gives inclusive bounds. Signed comparison flips
the sign bit where known before comparing those bounds. This can prove that a
register fits a range from its RTL width alone. Assertion entries and effect
order survive folding. Ordinary liveness removes unused expression producers
after sharing and array rewrites.

For decodes, the pass rejects impossible rows, folds constant results,
and gathers only residual care bits into a compact scalar selector. Record
fields pack high-first and vector elements low-first; native C++ layout never
defines this analysis. Input cubes remain disjoint after restriction. Uncared
output bits retain rsim's deterministic zero choice, and runtime inputs never
become don't-cares. The pass changes only the private schedule, preserving the
prepared RTL and compilation manifest.

Both rsim targets then apply `share_scalar_expressions` before binding validation
or evaluation planning. Verified equal-width scalar casts alias their source
representation, including nominal and wide scalars. Aggregate packing casts remain
explicit. This removes work before partitioning without weakening hardware
type equality or changing port/resource descriptors. The pass retains the first matching pure
scalar expression in dependency order, matching opcode, ordered remapped operands,
semantic attributes, and hardware type equality. Only the diagnostic value `name`
is excluded from attribute comparison; the retained step keeps its original
attributes. Width is only a lookup bucket; nominal
types with equal widths or descriptions remain distinct. Static scalar projections
may share their aggregate source; other admitted expressions require scalar
operands. Mutable roots, aggregate computations, and partial operations remain
distinct. This pass performs no algebraic rewriting or cross-evaluation caching.

After scalar CSE, `compact_array_updates` recognizes a complete vector whose
lanes are `index == lane ? replacement : base[lane]`. All lanes must use the
same base, index, and replacement, with exact lane constants and array types.
Equal-width scalar carriers remain compatible after CSE removes bit-preserving
casts; nominal aggregate elements still require exact type equality.
Wrapped constants or mismatched lanes remain ordinary computations. Equality may
place the constant on either side; indices remain at most 64 bits. A lane's old
value may instead be a static projection distributed through constructors and
lookup muxes. A memoized structural comparison can recover an earlier whole
array as the base: require equal array types, exact source/selector identities,
ordered mux keys and defaults, and matching projections for every lane. Only
diagnostic names are ignored. Keep original constructor provenance during this
comparison, including constructors already recognized as updates. Candidate
buckets and recursion depth are bounded; an unproven match retains its ordinary
computation. This does not create new whole-value dependencies during scheduling.

Lane comparisons may be conjoined with the same one-bit enable, in either
operand order. If the fallback lanes have no proven whole base, recursively
match earlier writes on those lanes under the same query budget. Apply the
innermost write first so the outermost matching lane wins a collision.
The query also transposes common lookup selectors around
recognized updates, preserving ordered keys, defaults, and clear/write priority.
Every lane must agree on the selector and enable identities; unmatched sibling
branches retain their original elements. Accept a transposition only when it
contains a proven indexed update, and decline the whole query if its budget of
64 lane-group visits is exhausted. Emit ordinary aggregate muxes and vector injections in
dependency order, then let existing pruning and destination fusion remove
unshared lane computations. Shared element observers and old-state reads retain
their original semantics.

After recovery, forward static and dynamic reads through updates and bounded
lookup-mux trees, carrying nested field/lane paths into the selected element.
Later updates retain priority. Dynamic comparisons explicitly zero-extend unequal
index widths and guard the read index against the array length: equal invalid
indices still produce rsim's zero element. Static lanes beyond an update index's
representable range cannot select that replacement. These preserve native choices
for partial operations without defining new public HDL behavior.

Each query visits at most 64 distinct value/path pairs before declining the whole
rewrite. Query-local recipes use shallow IDs and are materialized once per accepted
node, so shared mux DAGs do not expand exponentially. Repeated queries and newly
generated expressions share exact results; expression sharing checks hardware
`type_equal`. Constructors and muxes are traversed only to plan these queries;
queries that expose no update leave the original computation intact.

The pass uses the existing `rtl.vector_inject` schedule operation, then removes
unused value producers in dependency order. Inputs, outputs, state sinks, every
assertion, and foreign/memory operands remain roots; shared lane consumers and
all resources survive. No high-level library or core IR changes are required.

Region and storage planning run only after this rewrite and evaluation planning.
Ordinary array injection copies the base into fresh local or unique scratch
storage, then conditionally replaces the selected lane. Evaluation planning folds
exclusive register-bound injection/lookup-mux trees into one inactive-bank
destination. Each selected path copies its leaf once, then applies writes from
base to outermost update. Reset takes precedence; out-of-range indices retain
the base. Current state and constants remain immutable.

Use counts include every step operand, pre-edge sink, reset operand, and output.
For a private injection selected over its exact base by a one-bit enable, both
base references belong to one guarded write. Visit that base once and guard
only the indexed store. Any additional consumer stops folding at the shared
value and keeps its ordinary materialization. Selectors,
indices, and replacement values remain precomputed against current storage;
they never read a partially updated destination. Only absorbed steps disappear
from pre-edge evaluation, leaving original schedule IDs and output evaluation
intact. Assignment leaves become sink dependencies before region/liveness
planning. Failed ticks may dirty the inactive bank, so every retry must assign
the complete destination again. No in-place mutation of current state or
cross-evaluation reuse is permitted.

The returned schedule remaps ports, register next/reset values, memory read/write
controls and data, assertions, and foreign arguments/enables. Resource indices,
occurrence paths, labels, locations, and effect ordering do not change. Derive
evaluation bodies, dependencies, regions, and storage from this returned schedule;
never carry old step indices across the rewrite. Schedule liveness uses the
original `pre_edge_sinks` inventory, before array assignments absorb producers.
After graph rewrites, shared `prune_schedule` removes unused pure producers while
retaining public inputs and every state/effect operand. Resource slots, occurrence
identities, reset sampling, assertion/DPI order and failed-edge retry semantics
remain unchanged. Regions and dependencies are rebuilt from that live schedule.

`plan_decode_tables` runs on the live schedule, including RTL that remains
around certified rspecsim models. It considers non-Boolean results with at
least four cases for selectors up to 12 bits and at least 32 cases for
13–16 bits. It visits masked rows in reverse order, writing only matching
keys so the first match wins. It falls back to ordinary comparisons above
262,144 writes per candidate, 64 KiB per table or 1 MiB per schedule.

Small selectors index row IDs directly. For larger selectors the planner
also compares every high/low split. Interning pairs of adjacent IDs at each
level identifies equal pages without rescanning their contents. The smallest
layout wins, with ties favoring direct lookup. A directory maps high bits to
a shared page and low bits select a row ID within it. Page and row IDs use
independent 8- or 16-bit carriers. The byte budget includes both arrays and
64-bit pointers into the immutable typed constant pool. Identical relations
share one plan and budget charge. Region cost includes the directory read
when present. All of this is private to native simulation.

The emitter renders evaluation/assignment plans derived from its supplied
schedule. The forced-region fixture target
uses the same two passes before applying its smaller partition budget.

`RsimSchedule` checks its immutable step list at construction; `emit_rsim` checks
the incoming schedule. Private renderer helpers receive that same list and use
the static-only `:~ List.of(RsimStep)` annotation. A checked `:: List.of(...)`
parameter would traverse the whole schedule on every per-step call, making
emission quadratic. Preserve the checked entry boundary when adding callers;
do not extend this trust to unrelated lists or externally supplied values.

`build_evaluation_plan` derives the two evaluation bodies from the existing
schedule without preparing or copying RTL. Each body references original step
indices and ordered final consumers. The dependency inventory separates value
operands from current-storage reads: registers, synchronous-read results, held
foreign results, and asynchronous memory contents. Input steps remain explicit
value roots. Memory resources never pull in writers. Final consumers also record
sink-only uses, including reset operands, read/write controls, masked-write old
words, assertion predicates, call arguments, and every held foreign result even
when unused. Storage dependencies are conservative; alone they establish neither
cache eligibility nor permission to skip an effect. By default both bodies sample
afresh and can observe different state.
When adding a storage-reading step or a pre-edge consumer, update the planner's
dependency inventory together with its renderer and dependency tests.

After evaluation planning, `plan_conditionals` applies one ownership rule to
both pre-edge and output bodies. Lookup and one-hot muxes, and one-bit AND/OR
gates, own pure producers whose uses all belong to one branch path; their
results remain available to every consumer.
Boolean gates keep the authored left operand eager and move only exclusive
right-hand producers: AND false and OR true assign their absorbing value without
running that cone. Wider bitwise operations remain eager. This first rule does
not commute operands or combine separately authored Boolean guards.
Explicit register reset, memory-port, foreign-call, and assertion guards can also
own exclusive
data operands. Uses are counted independently in each body, including repeated
operands and arguments. Admission waits until every use edge requests the same
lexical path from already admitted consumers. This allows shared computations
within a branch; the renderer declares each producer once. Different mux arms
have distinct paths, and sharing across paths or consumers outside the owner
stays unconditional. Up to 16 adjacent consumers with identical explicit guard
identities and polarities can share one scope and its bounded pure cone. This
requires moving at least one producer shared between consumers; otherwise each
consumer retains its own conditional budget. Candidate walks visit at most 128
pure steps per member. This does not reorder consumers or infer Boolean equivalence. Each group is an atomic
region item. Its disabled path initializes frame fields and completes every
inactive-bank destination, including reset values and held foreign results.
Separate mux arms still have distinct scopes; grouping does not speculate
across their selections. Selectors, Boolean left operands, constants,
input/storage roots, and existing fused array assignments retain their ordinary
scheduling. This is conditional
evaluation within one invocation. Cross-cycle reuse belongs to the separate
experimental region cache.

For Boolean vectors with at least eight lanes, look for a common set of
operands whose simultaneous zero forces every lane to zero. Trace the left
input of one-bit AND and both inputs of one-bit OR. A static bit or lane
projection is zero when its source is zero. Limit each search to 4096 gates
and four guard operands, each a native scalar or a Boolean vector of at most
16 lanes. Require at least 64 distinct gates to amortize the shared test.

Every visited gate has the same zero guarantee. Prefer the smaller proven
guard for a gate reached from several vectors. Only use operands that precede
the gate and remain available in this phase. Preserve individual gate results
for other consumers, including direct scalar reads of a lane. Each successful
owner records its guard dependencies before partitioning. The renderer shares
the test within each helper and explicitly writes zero on the inactive path.

For a packed kernel, the provider can identify arguments that together
guarantee a zero result when all are zero. Trace these arguments through
casts and vector constructors. Every lane must have a one-bit AND gate.
The leftmost enable of each conjunction remains eager. If all enables
are low, assign zero without computing private arguments or calling the
kernel. Otherwise evaluate those producers in schedule order in one scope
so different lanes can share their route lookup. Other consumers retain
their producers. State holds and nonzero defaults do not qualify.

Large datapaths can feed several lookup arms across helper boundaries.
For lookups with at least four keys and a selector of at most six bits,
`lookup_guards` collects explicit keys in a 64-bit mask per selector.
It walks uses backward before branch placement hides individual edges.
A miss can suppress a pure producer only when every use is guarded by
that same selector. Defaults and selectors inherit the result's demand.
Effects and independent uses keep their dependencies eager. Lookups that
return one identical value on every path can alias that selector.

Partition runs of at least 64 remaining steps at guard boundaries, retaining
the usual cost budget within each run. A guarded helper with scalar exits
writes zeros to owned scratch slots on a miss. The original lookup still
computes its exact default. Keep aggregate exits eager to preserve borrowed
references. Include guard reads in boundary liveness and transitive cache
invalidation so changing only the selector reactivates the entire datapath.

Moved work is bounded per owner by the same step-cost estimate as regions.
The defaults are 4096 cost units and 128 producers for nested branch trees,
or 8192 cost units and 1024 steps for straight-line work under a proven
zero guard. A subtree beyond either limit stays
unconditional, retaining existing helper splitting. Each owner is one atomic
region item; its cost includes moved producers and its external leaves replace
the original dependencies before boundary/storage planning. Nested muxes follow
lookup priority or the existing one-hot first-set-bit/zero fallback choices,
including selectors wider than a machine word. Unconditional one-hot aggregate
selections can borrow stable arm storage,
including a pooled zero fallback; only proven evaluation-long backing may cross
a helper boundary. Conditional mux results own their storage so branch-local
references cannot escape. Register paths assign the complete inactive-bank
destination, including holds, with reset precedence. Disabled frame fields and
synchronous-read results remain initialized. Assertions and DPI retain their
coordinator ordering, and all effect operands still sample pre-edge state.
Keep the ordinary step renderer's normalization and aggregate representation
when moving computations into a branch.

`build_regions` partitions each body's remaining values and consumers separately,
preserving their step-then-consumer order. A region contains only ordinary value
steps or only consumers. Conditional producers and fused array assignments stay
attached to their owners; the separation must not make guarded work eager.
The private default budget of 4096 estimates expanded carrier work: aggregate
leaves, wide limbs, selection/decode arms, and frame/output copies. Masked writes
also charge merge granules. It is a starting heuristic, not a compiler resource
limit. An oversized step or consumer occupies a region alone; an empty body has
no regions. Keep the cost model aligned with emitted work without materializing
large host lists for vector shapes.

`RsimTarget(~partitioning: "module")` selects instance boundaries as preferred
cuts, independently of caching. The adapter maps the validated policy to the
internal emitter switch `~module_cuts`; default targets retain cost-only cuts.
On budget overflow, use the last instance transition whose prefix fills at least half the
budget, retaining the suffix for the next region. Otherwise use the ordinary
budget cut. Oversized items stand alone and a final fitting chunk stays intact.
This coalesces tiny instances and splits large ones without changing value or
consumer order. Conditional owners remain indivisible. `RsimStep.occurrence` is
a deterministic traversal-local instance ID, independent of shared module
definitions. Scalar CSE ignores it and keeps the first producer's owner; array
rewrites preserve it, with new forwarding recipes owned by their requesting
projection. It is a locality hint, never expression identity or cache validity.

Regions retain original step IDs and consumer descriptors. Inputs name values
consumed in the region but defined earlier; outputs name values defined in the
region and consumed later, including by frame/output consumers. A value that
passes across an unrelated region is not an input or output of that region.
Boundary lists use ascending value IDs; current-storage reads are deduplicated in
encounter order. Constants have a separate inventory and never require boundary
temporary storage. Constant casts refer directly to their materialization rather
than another step's alias. Planning rejects missing producers and reordered
steps before emission. Boundaries describe one evaluation invocation; retaining
their values across edges requires the cache eligibility and invalidation rules
below.

Production emission reuses large groups of pure pre-edge helpers when their
complete inputs are unchanged. `cache.rhm` traces each value through conditional
leaves and lookup selectors to current registers or previously computed scalars.
An opaque operation such as a memory read stays eager. Its scalar result can
start a new dependency proof downstream. Groups have bounded key size and cost
at least 6144 planning units to amortize the comparison. They export only
scalars. `layout.rhm` reserves their results across ticks and keeps computed
keys live until the snapshot is saved. Other scratch retains normal reuse.

Each model compares the current key by value, runs the group on the first tick
or any change, then saves the key. This also handles independent changes during
idle cycles, such as vector alignment requests. Only the arithmetic is reused.
Consumer preparation, assertion checks, foreign effects, register publication
and output refresh still run in order, including on retries.

The separate `emit_rsim(..., ~cache_regions: #true)` experiment replaces group
reuse with per-region dirty bits and is disabled in
production targets. It retains eligible pure-region results across calls without
changing partitioning or inlining. `cache.rhm` walks original value dependencies,
including conditional branches, to individual input ports and logical storage
resources. A changed resource dirties its dependent regions in both phases;
pre-edge and output evaluation clear their own bits independently. This is
conservative transitive invalidation, with no output-change pruning or event queue.

Direct `StateStorage` references qualify because every use resolves them against
that evaluation's current bank; they store no pointer across calls. Retained
pointer slots qualify only when backed entirely by immutable constants: decode
rows, static projections into those rows, and mux chains whose every arm is
immutable. `cache.rhm` derives this from the existing backing descriptors in
producer order. Mixed state/constant pointers stay eager across bank swaps.
Pointers into owned scratch also stay eager because copying a model would leave
those pointers referring to the original object's scratch. Owned value slots
are never reused for another value. Consumer helpers, assertions, enabled foreign
calls, and publication remain eager and ordered. Public inputs are compared at both `eval`
and `tick` entry. Committed registers, synchronous-read results, and held foreign
results are compared before switching banks; failed assertions do not publish
state or invalidate from abandoned next-state. Enabled in-bounds memory writes
dirty all cached readers of that memory. Aggregate comparisons visit members,
using loops for arrays, and never inspect C++ padding. Dirty bits start set,
including for all-zero inputs. Inline bodies retain eager behavior.

This first cut still scans dirty bits, prepares every consumer, compares watched
state, and refreshes mutable borrowed boundaries each cycle. It establishes reuse;
it does not make a whole idle tick constant time. Keep it private until compile-time
and active/idle runtime measurements justify selecting it for normal emission.

`layout.rhm` plans one authoritative value-to-backing map for each body. A
`StorageRef` contains a state, constant, or scratch root and an ordered static
field/index path. Scratch roots identify a typed group, slot, and indirection;
group descriptors retain the physical C++ carrier and allocation count. Whole
scratch ownership and borrowing are derived from these references, not parallel
maps of rendered expressions. `emit.rhm` owns C++ names, dereferences, projection
parentheses, and declarations. Keep allocation deterministic and independent of
rendering; this is private backend storage policy, not a new RTL representation.
Normalized scalar state and static aggregate projections resolve directly to
their existing backing, just like aggregate views. External input values and
computed memory reads still require normalization/materialization.

Eager scalar scratch uses full-region live intervals. A slot becomes reusable
only after its final consuming helper has returned, so inputs and outputs of
the same helper never overlap. Allocation uses deterministic carrier-specific
free lists. Aggregates, wide values, and pointer slots keep unique storage
because projections/borrows can retain references. The experimental persistent
cache disables scalar slot reuse entirely; values retained across evaluations
must not be overwritten by another producer.

The emitter renders bodies exceeding the budget as private C++ helpers. Bodies
whose total cost fits the budget, or which consist of a single oversized item, stay
inline in their coordinator. The mandatory value/consumer cut alone does not
force small bodies into helper calls. Value helpers receive writable
scratch and read-only current state, with no next-state, frame, or output
destination. Consumer helpers receive read-only scratch and their preparation
destinations. Ordinary emission calls every helper on each invocation; the private
cache experiment applies the eligibility rules above. Assertion reporting,
DPI execution, state publication, and output publication stay in the coordinators.
This separation does not add cross-tick caching: region budgets bound generated
C++ functions, while evaluation dependencies describe the computation and layout
owns storage lifetime. Cross-tick pointer validity requires the separate
immutable-backing proof above.

Aggregate current-state roots bind directly to their model's active `State` bank
by const reference, including registers and synchronous-read results with
nested/wide payloads. Crossing roots
need no scratch payload or pointer slot; each consumer helper resolves its binding
afresh. Local roots use the same reference policy. State stays unchanged until
all pre-edge consumers finish; frame and output sinks copy their values, while
next-state sinks either copy a value or construct an exclusive array assignment.
Static aggregate record-field and vector-index projections also borrow subobjects
when their parent has evaluation-long backing in state, constants, scratch, or a
borrowed binding. Follow only static projection chains when finding that backing;
parenthesize dereferenced parents before appending a field or index. Such crossing
projections need no additional slots. A computed helper-local parent cannot back
a crossing reference: materialize the projection without promoting its parent.
Local projections may reference earlier locals in the same helper. Resolve constant
symbols before layout so projected consumers need no undeclared ancestor aliases.
Scalar roots and static projections also use this backing map, loading values
into arithmetic carriers instead of retaining references. External input
normalization and dynamic/asynchronous reads keep their materialization.
Other nonconstant values consumed in later regions
receive scratch slots. Slots are grouped in typed arrays by C++
carrier; a producer writes its slot directly. Scalar reads through 64 bits widen
to unsigned 64-bit arithmetic values, both after producer writes and at helper
imports, including conditional results. Aggregate and wide reads retain const
references. Keep exact hardware-width normalization before storing; compact
storage must not introduce signed integer promotion or narrow shifts.
Aggregate lookup-mux results use const-pointer slots when every branch already
has evaluation-long backing storage: an immutable constant or an earlier boundary
value, including a direct state binding or another borrowed mux. Selection takes the chosen lvalue's address
without copying its aggregate. Helper-local branches retain materialized results;
do not promote extra values merely to enable borrowing. Scalar results keep their
ordinary normalization and materialization. Aggregate and pointer slots are never
recycled within an evaluation, so later consumers can safely follow borrowed chains.
Aggregate decode rows and their default share the immutable constant pool,
with uncared bits still deterministically zero. Each decode selects a const
reference locally or a const-pointer slot across regions; nested projections
borrow the selected row through the ordinary backing map. Every arm has the
same physical type and static lifetime, including empty-table defaults.
Row selection runs anew in each evaluation; this is not a cache or conditional
dependency scheduling. State/output consumers still copy values. Scalar results
remain ordinary scalar values whether selected by an indexed table or a fallback
expression. Region costs charge selection instead of constructing each row's
aggregate leaves.
Nonconstant vector constructors with boundary slots write each normalized operand
directly into its indexed element before binding the result alias. The destination
is unique and cannot alias any earlier operand, including a borrowed mux result;
this avoids the temporary required by general C++ aggregate assignment. Keep this
optimization confined to those slots, not arbitrary frame or state destinations.
`arrays.rhm` uses structured scratch locations to plan `ArrayElement`,
`ArrayFill`, and `ArrayGather` runs, covering every constructor element exactly
once in logical order. Gathers match affine runs in one group, including
descending indices and strides; projected subobjects are not whole scratch
locations. Repeated operands become fills. Runs of at least four elements use
loops; irregular elements retain assignments. The emitter renders these runs
without rediscovering their structure. Never infer storage from generated C++
strings or move an operand's computation into these loops.
Local constructors may use fresh local array storage for such kernels; other
locals retain ordinary initializers, and constants retain their immutable
materialization. Every element is assigned before the const result alias is
bound. Region order and costs remain unchanged: this is compact rendering of an
existing operation, not fusion, rescheduling, or a new public array IR.
Other intermediates remain function locals, while constants reference the shared
immutable pool. Each phase has its own model-owned scratch, initialized once and
overwritten before every use. This physical reuse provides no cross-invocation
validity: do not skip a helper based on old scratch contents. Helpers cannot retain
references in the sampled frame or outputs; sinks still copy values. Pointer slots
are refreshed before every read, including after a model copy or move, and never
provide validity across phases or calls. No evaluation allocates or clears a
scratch buffer, and separate models have independent buffers.

Region helpers use a local no-inline annotation for Clang/GCC and MSVC so native
optimization cannot reconstruct the monolithic evaluator; other compilers may
ignore this performance boundary. Expression/runtime helpers retain ordinary
optimization. All regions execute in order, including regions containing only
frame consumers. Scratch layout and function policy belong to C++ emission, not
the schedule or public target options. The budget remains a soft work estimate:
a single oversized expression or consumer can still produce a large function.

The model owns two initialized `State` banks and an active-bank index. Banks
contain registers, synchronous-read results, and held foreign results; memories
remain separate. The pre-edge evaluator receives explicit `const State& current`
and `State& next` references to distinct banks. It reads only current state and
writes every next-state field before returning a frame of pending memory writes,
the first failing assertion index, and foreign-call arguments/enables. Both inline
bodies and bounded helpers follow this protocol; helpers receive the bank
references rather than resolving the index at each state access. Logical
dependency and backing plans remain independent of physical bank identity.

Every next-state and frame field is assigned on every attempt, including
register holds, disabled-call holds, and inactive read/write/check controls.
`Frame frame;` omits redundant clearing; persistent banks are zeroed once.
When checks exist, evaluation initializes one failure index to the assertion
count. Within a helper or inline region, up to 64 consecutive assertion sinks
share a local failure mask. Checks with the same guard and reset share a branch.
Private predicates stay inside that branch. Each bit uses the original assertion
index relative to the batch start, so the lowest set bit selects the earliest
failure even across interleaved guards. A shared producer group ends a batch
and samples its own checks individually. Only failures update the frame's
minimum index. After evaluation, `tick()` selects the original diagnostic
before any foreign calls or commits.
Never use the inactive bank's old contents as a hold value. A failed assertion
can dirty that bank and scratch, but changes neither active storage nor cached
outputs. Retry recomputes all pending fields. After assertions and foreign calls,
`tick()` switches the active index, commits the sampled memory writes, and
refreshes outputs. Publication performs no whole-state assignment, bank swap,
allocation, or clearing. The extra persistent bank replaces state formerly held
in the stack frame; model copying now copies both banks.

An index rather than persistent self-pointers preserves model copy/move ownership.
Borrowed state references belong to one evaluation phase; output evaluation binds
the newly active bank. Scratch pointers are refreshed before use after bank
switches, failed attempts, and model copy/move construction or assignment.
Adding a next-state or frame field requires assignment on every evaluation path;
never rely on initial zeros or a preceding successful evaluation.
`eval()` instead emits only the planner's output dependency closure: seed output
step indices, mark operands in one reverse schedule scan, and render marked indices
in their original forward order. Region traversal preserves this sequence.
State roots stop the walk; asynchronous reads include their addresses but not
their writers. Both bodies use the same step renderer and immutable constant
pool. `eval()` computes a local `Outputs` and publishes it after all output
expressions finish, without constructing a frame,
checking assertions, or invoking foreign calls. Empty output lists have no
evaluation steps; their checks and effects remain live in `tick()`.
Persistent memory arrays live outside the frame: evaluation copies no complete memory. Register
reads and asynchronous memory contents both come from old storage; a memory
read schedules its address but never its writers. Collect all memory declarations,
including unused/read-only/write-only resources, and intern their element types.
Synchronous read results terminate dependency walks like registers; collect their
slots before scheduling address, enable, mode, and write-data sinks. This permits
feedback through a stored read result without inventing a combinational cycle.
`RsimRead` identifies that result's memory and sampled controls; shared reads and
writes test opposite values of the same mode. Root-clock verification covers
every memory write and synchronous-memory declaration through occurrence aliases.
`tick()` samples the complete frame, commits registers, synchronous read results,
and guarded memory writes, then calls output-only `eval()` for post-edge outputs. A consuming
register therefore captures the preceding read result. Register reset does not
gate reads or writes. Disabled/shared-write read results use zero as this backend's
choice for unspecified data; tests must not make that choice a portable guarantee.
Masked writes retain their mask value and granularity in `RsimWrite`. During
evaluation, the effective write enable guards both the old-word load and the
merge, including the write-mode check for shared ports. Disabled writes initialize
their pending data to zero; all operand producers remain scheduled normally.
Enabled writes use the sampled mask/data and old storage to produce the complete
pending word. `CppTypes.masked_merge` maps canonical granules onto individual
scalar leaves and constructs a typed result without packing the aggregate.
Narrow leaves and masks retain constant intersections. When either is wide,
the support helper builds a selection mask for each 32-bit limb from the leaf's
canonical offset and the sampled mask. This handles granules spanning limbs,
fields, or vector elements without growing expressions of wide constants.
Disabled granules preserve their old bits. All merging happens
before the shared commit phase; mask zero never changes shared-port read/write mode.
Collect assertions independently of value reachability and include their clocks
in root-clock validation. `RsimAssertion` retains condition/reset/guard references,
the occurrence path, label, and source location. Evaluation records the first
failure in the private frame without throwing. `tick()` reports a failed sampled
check with `std::runtime_error` before committing any state or refreshing outputs.
Keep reporting separate from evaluation so retries and ordinary `eval()` remain
side-effect free. Do not implement hardware checks with the C++ `assert` macro.
Collect live foreign operations independently of value reachability, including
outputless children and unused function results. Validate scalar ABI capabilities
at these operations, not at unused design imports. Allocate foreign result roots
before scheduling argument sinks so feedback terminates at stored state. Each
result is keyed by both its call occurrence and its position in the result list.
`RsimForeign` retains the import plus enable/argument references. Evaluation
samples them into the frame and copies held results into pending state. After
all assertion checks, `tick()` invokes enabled functions/procedures using only
sampled arguments, then commits all results and ordinary state together. Native
`out` parameters point to temporary objects of their exact ABI types, never
directly to model state. Collect their values and the return value from a single
invocation, normalize each result by its own width,
and store them in the inactive state bank. Allocate and pass every declared out
parameter even when its RTL result is unused.
Declare C symbols once in a private namespace; use width-selected native types
and bit-preserving argument conversion rather than implementation-defined signed
casts. Foreign declarations, helpers, and includes are emitted only for live
calls. Foreign frame and result fields use hardware-derived scalar carriers.
Collect all live import types before header emission, including unconsumed outs,
so signature-only wide results still package the support header. Marshal
non-native inputs into `ceil(width / 32)` separate `std::uint32_t` words from the
sampled frame, low word first. Packed outs receive separate word arrays. Wide
marshalling uses explicit word copies in the support header, clearing outgoing
padding and discarding incoming padding without reinterpreting object layouts.
Narrow packed values retain their unsigned shifts and masks. Packed returns are
scalar uint32 values and remain limited to 32 bits; the native width-64 return
is unchanged. Never introduce scope emulation or a callback registry in this ABI.
For widths up to 64, unsigned 64-bit carriers plus an
explicit mask at every scalar value boundary preserve modular arithmetic, including
width 64. Width conversions and concatenation use scheduled operand widths.
Variable shifts check the full unsigned count before executing a C++ shift,
unless its declared width proves the count is below the result width;
arithmetic right shifts construct sign fill explicitly. Sign extension and signed
comparison transform unsigned bit patterns, avoiding signed C++ overflow and
implementation-defined right shifts. Preserve normalization before widening.
Wide scalar storage uses `WideBits<W>` with low-word-first 32-bit limbs. Keep
normalization at value boundaries, explicit conversions, and operation-level
signedness. Zero-extending limb reads pass the actual storage pointer and length
to one limb-span accessor, keeping shared GCC accessor code independent of
width-specific `std::array` object bounds. `check_wide_operation` admits only implemented operand/result
combinations; inspect nested leaves and operands even when results are narrow.
Foreign ABI checks retain their separate return-value limits. Scalar reinterpretation
casts preserve bits; aggregate casts use the canonical packed layout.
Wide add/subtract propagate carry/borrow through the 32-bit limbs. Truncated
schoolbook multiplication accumulates each limb product, stored limb, and carry
in `uint64_t`; their sum is at most `2^64 - 1`. Discard overflow above the declared
hardware width before subsequent operations, including widening. Unsigned ordering
visits limbs from high to low. Signed ordering first compares declared sign bits,
then uses unsigned ordering for equal signs. Wide unsigned remainder uses binary
long division with a separate trial-overflow bit, preserving all declared bits
without a signed carrier. Narrow remainder guards C++ `%` against zero; both
native paths choose zero for the unspecified zero-divisor result, including
eager evaluation behind an unselected mux. This is not a portable value guarantee.
Keep signedness in the operation and
preserve the existing machine-word emission for widths through 64.
Wide concatenation places normalized operand limbs at canonical bit offsets into
one zeroed result; unaligned fields split across adjacent limbs. Left shifts use
the same placement with truncation, and right shifts reuse slicing. Arithmetic
right shifts fill bits above `width - count` from the declared sign bit.
Saturate shift counts to the value width only after inspecting all count limbs;
never discard high count bits during host-index conversion. Inspect narrow counts
as scalars and wide counts through their own bounded limb array before converting
the low 64 bits. Keep this path independent of zero-extending `word` access so
sanitizer-instrumented GCC optimization retains the carrier's storage bounds.
Mixed narrow/wide data and counts use the support helpers. Preserve local uint64 helpers when
both widths are at most 64, emitting those helpers only when actually called.
For wide left shifts, a bounded producer walk recognizes zero/one constants,
one-bit values, scalar casts/zero extensions, and muxes whose every arm satisfies
that proof. Emit `shift_single_bit` to zero the destination and place its only
possible bit in one limb. The proof has a 64-visit budget; unsupported producers
or exhausted queries retain general shifting. Keep the original operand and
dependencies, so shared values and region imports follow ordinary storage rules.
This consumes scalar RTL semantics without identifying frontend mask calls.
The wide oracle covers constant, Boolean, and mux seeds, non-binary fallback,
wide overshifts, and bounded logical shifts across forced region boundaries.
`CppTypes` selects carriers and splits host constants; the support header owns
portable limb operations. The emitter reads that header relative to its installed
module at emission time, preventing cached bytecode from embedding stale support.
Package it only for models that need it. The hyphen in `rsim-bits.hpp` prevents a
collision with any legal module header name. Keep the shared include guard and
contents identical across models compiled by the same compiler revision.
Struct declarations are interned by recursive representation shape, independent
of preferred names and global IDs. Arrays retain logical index order. Normalize
external aggregate inputs leaf by leaf; copies and constructors preserve that
invariant without packing aggregates into machine words. Packing casts use
explicit canonical offsets. For totals above 64 bits, place every leaf into one
zeroed packed carrier and unpack using slices of its original width. Preserve
the shift/OR path for narrow totals. Aggregate-to-aggregate casts evaluate their
packed temporary once, then construct the destination's typed leaves. Support
packaging must detect wide cast temporaries even when every stored leaf is narrow.
Decode compares cared bits leaf by leaf using `CppTypes.cube_match` and builds
outputs with `CppTypes.constant`. Host-side slicing of arbitrary-width constants
keeps every emitted integer literal within a scalar carrier; wide scalar masks
and lookup keys use the same limb constants as ordinary data. Evaluation planning
propagates canonical constant bits through casts; the emitter renders their
destination leaves directly. Host leaf extraction uses shifts and masks, avoiding
large-integer division while decomposing ROMs and decode constants. Equal rendered
values of the same C++ type share
namespace-level
`static constexpr` storage with internal linkage. Each constant step aliases its
canonical object directly, so rendering a step does not require another step's
local alias. `emit_constants` owns the per-emission pool; `step_declaration`
renders an original schedule index with the same expressions and normalization.
This avoids per-evaluation ROM unpacking and array copies without changing schedule
identities, dynamic casts, or per-occurrence state. The constant maps belong to
one emission; they are not elaboration caches. One-hot selection
tests a bit in its containing limb, retaining machine-word masks for narrow
selectors. Verified disjoint
rows permit a conditional chain without giving row order meaning. One-hot muxes
select whole typed values; their invalid-selector fallback is unconstrained by
core. `dont_care` and uncared decode bits choose zero without introducing runtime
unknown-state tracking. Keep these partial choices out of behavioral expectations.
Dynamic vector helpers check bounds before subscripting. Injection and write
sets modify value copies, keeping scheduled operands and old register state
immutable. Partial operations may execute behind unselected muxes, so invalid
indices cannot throw or invoke C++ undefined behavior. The helper's zero read,
skipped invalid writes, and write-loop order are implementation choices for
unconstrained results, not circuit guarantees or collision priorities.
Core requires vector selectors and write-set indices to have exactly
`count_index_width(length)` bits. Small vectors cannot receive arbitrary wide
indices; a vector requiring more than 64 index bits cannot fit in a host array.
Keep this verified type constraint rather than broadening core to exercise a
backend index-conversion path.
Extend the capability list and renderer together with an independent behavioral
oracle. Do not introduce dirty flags, state-update elision, or a public optimizer
framework while extending baseline semantic coverage.

Direct SV gives each IR result a width-constrained net. This preserves modular
arithmetic before later widening; changes to expression inlining must retain
those boundaries. Signed operations opt in explicitly and shifts retain every
count bit. Packed layouts follow core record/array ordering. Projected drives
are already materialized by preparation and must not produce duplicate drivers.

`SvTypes` is local to one artifact and owns an ordered shared type package.
Reserve authored scope and member names before allocating aliases. Physical
shape identity ignores preferred names; equal shapes reuse the first alias.
Package-prefixed types prevent local names from hiding typedefs. Internal net
names use module-local traversal order, independently of global IR IDs. Allocate
references before rendering statements so forward-driven wires remain legal.

CIRCT shape/render caches also belong to one emission. Collect aliases before
rendering types, index aliases by canonical shape, and preserve first-seen
naming/order. Standalone module emission has an empty alias environment. Never
reuse rendered types between those environments.

Register, memory, and DPI result updates use nonblocking assignments so other
edge-triggered consumers see pre-edge values. DPI calls receive blocking private
temporaries before publishing result state. Never reorder or merge observable
foreign effects. Each memory has one procedural write owner; separate valid
writes retain simultaneous semantics. Core owns collision and invalid-address
preconditions, and the emitter must not invent priorities or defined values.

Keep assertion sampling synchronous: condition, guard, and reset are sampled
together before state updates. `SYNTHESIS` removes assertions but must reject
live DPI, whose functional effects cannot be discarded. CDC attributes attach
only to verified synchronizer stages; clocking analysis stays a separate target.

The CIRCT adapter folds a one-bit whole-word mask into write enables because
CIRCT 1.155 omits that mask from generated memory helpers. On shared ports,
select the masked enable only in write mode so zero-mask reads remain enabled.
The focused regression belongs in `tests/sync-memory-masked-test.rhm`; both
backend memory oracles cover the runtime behavior.

## Change workflow

1. Confirm the verified core meaning and public representation contract.
2. Add or adjust the owning backend's lowering. Keep target adapters thin and
   avoid adding frontend-specific decisions or broadening undefined behavior.
3. Update the explicit direct opcode inventory when core schemas change. All
   live operations must be supported before an artifact is published.
4. Add the smallest host or behavioral regression that distinguishes the change.
   Use an independent oracle rather than copying the emitted implementation.
5. Update the README support contract and this guide's implementation map when
   responsibilities move. Run boundary checks after import/module changes.

Do not add tests merely asserting that an unimplemented feature is absent.
Invalid type/operand combinations of supported operations are valid host cases.
Keep generated RTL, DPI headers, executables, and stimulus tables temporary.
Portable language behavior lives in `tests/rsim/` and runs through
`python3 tools/testing/rsim/run.py --group language`. These drivers check
arithmetic, vectors, records and interfaces, memories, hierarchy, synchronous
clocking, and assertion enable/reset behavior directly through C++ model ports.
Keep HDL-specific assertion failure, DPI scheduling, emitter diagnostics, and
formal/backend differential tests at their existing boundaries.

The [CIRCT guide](../../tools/testing/circt/DEVELOPING.md) owns example-backed
lowering and HDL simulation fixtures.

## Validation

All Racket/Rhombus commands use repository wrappers and their worktree-owned
cache. The root targets below already do so.

| Scope | Command |
|---|---|
| Compiler/backend host contracts | `moon run rhodium:backend-test` |
| Standalone C++ simulator, with undefined-behavior sanitization | `moon run rhodium:rsim-test` |
| C++ simulator and direct SV against the same oracle | `moon run rhodium:rsim-differential-test` |
| Direct SV and authored integrations, without CIRCT | `moon run rhodium:verilog-test` |
| Both backends against oracles and each other | `moon run rhodium:backend-differential-test` |
| CI no-CIRCT smoke | `moon run rhodium:ci-verilog-direct-test` |
| CI compiler comparison and authored direct behavior/manifests | `moon run rhodium:ci-backend-differential-test` |
| One family | `python3 rhodium/backend/tests/verilog/run.py --family sync-memory --differential` |
| One authored integration | `python3 rhodium/backend/tests/verilog/run-integration.py --fixture uart-dpi --differential` |

`--family` accepts `rtl`, `assertions`, `sync-memory`, and `dpi`, may be repeated,
and defaults to all. `--differential` additionally requires the pinned CIRCT
executable (`CIRCT_OPT`, PATH, or repository installation). Both routes use
Verilator with runtime assertions; direct-only execution must not require CIRCT.
Failed runs retain their temporary logs/artifacts; successful runs remove them.

The authored runner's `--check-manifests` compares both targets' signatures,
module inventories, portable-lowering decisions, trace descriptors, and source
preservation, but simulates only direct SV. CI uses this mode because the
language, standard-library, and protocol lanes already run the same authored
CIRCT benches. The planner always selects those owners alongside the
differential lane. Local `--differential` retains both behavioral routes for
self-contained integration checks. The full direct suite remains available
locally; CI's independent direct lane runs the independent memory oracle with an invalid
`CIRCT_OPT` to protect backend independence without repeating the full suite.

`tests/rsim/wide.py` checks widths 64/65/127/128/129/512 against Python integers and
optionally direct SV, compiling native execution with ASan and UBSan. It covers
bitwise operations, equality/ordering, modular arithmetic, muxes, constants, cross-word extraction, narrowing,
zero/sign extension, dirty external padding, reset/hold behavior, simultaneous
state sampling, and repeated instances. Arithmetic patterns exercise carry/borrow
chains, multiplication overflow, signed extrema, comparisons whose low bits match,
and widening of already-wrapped results. Shift counts cover limb boundaries,
width-minus-one/width/width-plus-one, and high bits through bit 128, including
dirty padding beyond a 129-bit count. Narrow 5/64-bit data also uses wide counts.
Concatenation covers mixed-width operands, all-narrow operands forming a wide
result, unaligned fields, and extraction round trips. Selection covers full-width keys,
selectors whose low bits match but high bits differ, every bit of a 129-bit
one-hot selector, and narrow/aggregate results selected by wide values. Decode
checks cared bits across limbs, wide output constants, row permutation,
empty/catch-all tables, and partial output masks. Invalid one-hot results and
uncared decoder bits are excluded from portable expectations, while guarded
contexts and output padding are checked. Multiple generated headers share one
support header in the same translation unit. Run the focused slice with
`python3 rhodium/backend/tests/rsim/wide.py --differential`; both ordinary rsim
suites include it. Host tests check support packaging, deterministic emission,
manifest identity, and preservation of source/prepared graphs.

The same wide runner covers nested records/vectors with 21/65/129/512-bit data
leaves and mixed narrow fields. It observes both packed bits and typed leaves,
including different-layout casts, to prevent opposing layout bugs from cancelling.
It checks dirty input padding, constants/decode, aggregate one-hot selection,
guarded dynamic reads/injection/write sets, write-port permutation, reset, and
pre-edge capture during state updates. A separate 96-bit cast between aggregates
with only narrow leaves verifies support packaging without any wide scalar IR
value. Native execution uses ASan/UBSan, and the packed Python oracle is shared
with direct SV.
The same runner checks constant ROMs with 5- and 65-bit data leaves, nested
record/vector cast chains, dynamic reads and injection, zero constants, and
repeated instances with independent addresses. Repeated evaluation verifies
that a modified vector cannot mutate shared constant storage. Host emission
checks protect one-array materialization and the absence of runtime unpacking
for these constant casts.

Rsim's native fixtures exercise widths 1/5/63/64, overflow, forward connections,
reset sampling, repeated evaluation, simultaneous swaps, holds, priority, constant-input
feedback, resetless sampling, keyword/underscore names, and independent child/model
state. Aggregate copy/move construction and assignment checks destroy the source
after populating evaluation bindings, then evaluate and tick the destination
against an independent copy at both bank parities.
The native driver default-constructs models over nonzero byte patterns
and checks inputs, cached outputs, and evaluated cold state, so static-storage
zeroing cannot mask a missing persistent initializer. To expose missing frame
assignments as well, run the native suite with a compiler supporting automatic
variable pattern initialization, for example
`CXX="clang++ -ftrivial-auto-var-init=pattern" python3 rhodium/backend/tests/rsim/run.py --region-budget 24`.
The same suite's ordinary default budget covers inline evaluation of small models;
forcing 24 exercises region boundaries. `tests/rsim/arithmetic.py` supplies
independent integer expectations for
signed extrema, shift counts at and beyond width/64 (including large 64-bit counts),
concatenation and cross-boundary slices, and modular results before widening.
`tests/rsim/aggregate.py` adds field-level oracles for nested records/vectors,
lengths 1/3/4, totals through 341 bits, preferred-name collisions, aggregate
reset/swap/hold behavior, independent instances, and 64-bit canonical packing.
The baseline matrix crosses 8/9, 16/17, and 32/33-bit storage boundaries as well
as 1/5/63/64 bits. Native aggregate checks assert leaf storage sizes; numeric
transcripts explicitly widen byte leaves. Projected-member multiplication and
high-offset packing run under UBSan to expose accidental signed promotions or
narrow shifts, alongside the independent packed SV oracle.
A nested cast-to-record/vector projection covers computed parents whose subobjects
may need copies across helper boundaries.
Its record/vector feedback through lookup and one-hot muxes has acyclic field
dependencies. Separate observations check both selectors and repeated module
instances, while nested projections and aggregate state share the integer oracle.
These deliberate whole-aggregate loops require the Verilator `UNOPTFLAT`
allowance; its `class` field also requires `SYMRSVDWORD`. Other diagnostics remain
fatal. SV binding host checks separately verify that projected muxes retain
selector dependencies but omit unrelated sibling-field dependencies.
`tests/rsim/dynamic.py` covers all selector/index/enable combinations at lengths
1/3/4 for scalar and nested record elements, write-port permutation, disabled
invalid indices, and pre-edge read capture with vector state updates. Invalid
partial results are masked by fixture muxes; only defined outputs are compared.
Additional raw reads through update chains cover full-width update indices and
nested field projections. Their native oracle checks zero-on-miss reads; the SV
oracle ignores precisely those additional outputs whose original HDL operation
has an out-of-range index. Its separate native harness uses
address/undefined-behavior sanitization at
`-O0` to keep eager partial computations visible to bounds checks; the baseline
harness retains its optimized build.
`tests/rsim/memory.py` tracks per-word definedness across two occurrences at
depths 1/3/4 with scalar and nested aggregate data. It covers multiple readers
and writers, register capture before writes, simultaneous read-dependent writes,
addresses from old registers, writes during reset, disabled/invalid addresses,
and storage-only declarations. Address/undefined-behavior sanitization checks
guarded access; the oracle discards knowledge after conflicting or invalid writes.
`tests/rsim/sync_memory.py` covers 1R/1W/1R1W/1RW ports at depths 1/3/4,
scalar and aggregate payloads, stored-read feedback, consuming-register latency,
independent occurrences, and control changes between edges. Mask cases include bit,
byte, whole-word, and cross-field granules on 133-bit aggregates; bit 63 of the mask;
partial initialization; zero-mask writes with unknown data; and masks from old read
results. Its packed-integer oracle tracks definedness per bit independently of C++
leaf traversal, excluding disabled, uninitialized, invalid, and colliding read bits
while checking later reads of written storage. The native harness also uses address
and undefined-behavior sanitizers.
The wide runner reuses both memory fixtures and oracles at 65/129/512-bit leaf
widths, with two independent occurrences at depth 3. Its synchronous matrix
includes unmasked, bit, byte, whole-word, and cross-field writes; masks through
512 bits; and a 133-bit mask over an aggregate containing only narrow leaves.
It checks each mask position during partial initialization and preserves the
same definedness rules for old-read data/mask feedback, collisions, disabled
reads, and invalid addresses. Native carriers receive dirty input padding;
the direct-SV adapter masks every control and copies only declared input bits.

`tests/rsim/membership.py` exercises authored `.is_one_of` through native C++
and direct SV against a packed-integer oracle. It covers exact sparse/dense
sets, duplicate and empty alternatives, signed/nominal types, dynamic mixtures,
64/65-bit boundaries, dirty wide input padding, reset, hold, and repeated eval.
The native build uses ASan/UBSan. Both ordinary and forced-region runners include
it; run `python3 rhodium/backend/tests/rsim/membership.py --differential` for
focused coverage. Exact Boolean decode relations with scalar selectors up to
64 bits use a C++ switch; other shapes use the bounded table selection described
above or their existing typed fallback.

`tests/rsim/mask_index.py` checks authored hardware mask indexing, total
`Mask.from_index` construction with optional enable gating, clipped prefix/range
constructors, and scoreboard reads against integer membership oracles.
It covers widths 1/3/31/32/63/64/65/129, independently sized 2/64/128-bit
bounds and host literals, equal/reversed/oversized intervals, out-of-range reads,
dirty padding, reset, hold, and repeated
eval under ASan/UBSan. Native and direct-SV coverage runs in the ordinary and
forced-region suites. Run `python3 rhodium/backend/tests/rsim/mask_index.py
--differential --circt` for a focused three-backend check; `--circt` additionally
requires the pinned `circt-opt`, overridable with `CIRCT_OPT`.

`tests/rsim/remainder.py` checks authored `%` at 1/5/32/64/65/129/512 bits against
Python integer remainder, including dirty padding, carry boundaries, host
divisors at and above the type's capacity, width-preserving addition before
remainder, and guarded hardware zero divisors. Native runs use ASan/UBSan and
exclude raw zero-divisor results from comparison. Both ordinary and forced-region
rsim suites include it. Run `python3 rhodium/backend/tests/rsim/remainder.py
--differential --circt` for native, direct-SV, and CIRCT coverage.

`tests/rsim/selection.py` covers scalar widths 1/5/63/64, one-hot selectors of
1/3/64 bits, unknown choices hidden by selection, and nested aggregate decode
inputs/outputs through 139 bits. Its packed-integer oracle checks care masks,
defaults, empty/catch-all/reordered tables, scalar-carrier boundary crossings,
and register capture with reset and repeated evaluation. Invalid one-hot results
and uncared bits are excluded from comparisons; surrounding defined behavior is
still checked. The native family uses address/undefined-behavior sanitizers.
`tests/rsim/assertions.py` runs three passing and eight expected-failure scenarios
on native C++ and assertion-enabled direct SV. It checks reset/guard suppression,
pre-edge state and reset sampling, repeated instances, outputless verification
children, top-level/unlabeled checks, and repeated `eval()` calls. Native cases
move the first simultaneous failure across 65 interleaved checks and retry
with reset asserted to verify priority across batches and regions. Native failures
also exercise repeated rejection and retry at both bank parities, verifying
unchanged cached outputs, registers, asynchronous/synchronous memory, and
read-result state. Native builds use `NDEBUG` plus
address/undefined-behavior sanitizers, and check quoted/multiline source diagnostics.
`tests/rsim/foreign.py` links the same host implementation into native and
Verilator models, compiling it against Verilator's generated DPI declarations.
It compares effect multisets and held/consumer state at every observation for
widths 1/8/16/32/64, including signed and high-bit patterns, disabled holds,
feedback, resets, repeated evaluation/instances, and outputless/unused-result
calls. A mixed-width function exercises every native out-pointer type, a return
whose type differs from the first out, simultaneous result publication, separate
enables, and feedback through both an out result and the return. Other calls
consume only the return or leave every result unused. Packed widths 3/5/31/33/63
exercise mixed native/packed signatures, low-word-first input/output arrays,
scalar packed returns, feedback, and unused packed results. Host code deliberately
sets high padding bits in results; the oracle checks they cannot reach held state
or later procedure arguments. Boundary and asymmetric-word inputs distinguish
word order and correct input padding. The native sanitizer build additionally
checks independent model objects
and that repeated assertion failure suppresses all calls and preserves state before
retry at both bank parities.
`tests/rsim/wide_foreign.py` extends that ABI proof to 65/129/512/513-bit
inputs and outs, mixed native/wide results, and signed bit patterns. It compares
all argument words, effect counts, held results, and pre-edge consumers with a
Python oracle. It includes unused wide outs and a separate model whose only wide
type is an entirely unconsumed foreign result, plus dirty input/result padding,
feedback, repeated occurrences, independent objects, and assertion suppression.
The native build uses ASan/UBSan; direct SV compiles the same host implementation
against its generated DPI declarations. Run it with
`python3 rhodium/backend/tests/rsim/wide_foreign.py --differential`; both rsim
suites include it through the foreign-call family.
`tests/rsim/uart.py` compiles one authored pair of production `UartDPI` instances
through rsim and optionally direct SV, checking compatible manifests and source
preservation. Both executables link the unchanged device PTY model and its
existing test access helpers. A shared C++ serial/PTY scoreboard checks two model
IDs at different baud rates, queued input under backpressure, bidirectional bytes,
reset retention, bad-stop delivery, framing-error history, and absence of duplicates.
The native build uses address/undefined-behavior sanitizers. Host I/O is bounded;
compare protocol outcomes rather than OS-dependent polling latency. This smoke
runs in the ordinary rsim suites; for a focused run use:

```sh
python3 rhodium/backend/tests/rsim/uart.py --differential
```

Omit `--differential` to run without HDL tools. Changes to the production UART,
its PTY model, or shared test helpers must also select the host/backend CI lane.

Both rsim targets inherit ordinary preparation and prepared-RTL consumption
from `RTLTarget`, using the same `plan_rtl` factory for scheduling. `RsimPlan`
stores the manifest, schedule, and selected partition strategy.
SV binding validates the detached manifest signature and scheduled dependencies,
then wraps that model plan without another graph preparation or schedule.
Concrete instrumentation passes their final verified graph to `.plan`.
The binding emitter propagates external-input dependency flags in schedule order; state roots break those paths. Keep this check separate from
native model capabilities. The bridge retains unsigned 64-bit DPI carriers for
narrow ports and uses two-state packed vectors for wider scalar ports. Wide
inputs/outputs use the same explicit word-copy helpers as functional DPI, with
padding normalization and no reinterpretation of model storage. Keep the wrapper
ABI distinct from functional foreign signatures. Both representations use
model-specific C symbols and private SV names allocated outside the authored
port namespace. Initialize outputs with a
side-effect-free `eval()` so constant outputs are available before the first
edge. Keep DPI output buffers private and publish through NBA assignments.

`tests/rsim/sv_bridge.py` compiles the same Builder circuits through the binding
target and direct SV. It runs both with unchanged `sims/TestDriver.v` and its native lifecycle runtime, a separate
two-instance scoreboard, and a scalar-port conversion bench. The shared host
callback verifies pre-edge state, context scope, VPI arguments, and exactly one
call per edge. The scoreboard checks independent resets, wraparound, output
stability between edges, and external synchronous consumers. Both routes must
terminate on a hardware assertion; the bound model's exception must appear as
an SV fatal. Conversion coverage includes widths 1/5/31/33/63/64, high bits,
authored keywords/private-name collisions, a nonstandard clock name, and constant
outputs before the first edge. A two-instance wide bench checks 65/129/512/513-bit
ports, initial constants, reset/hold behavior, pre-edge consumers, and output
stability between edges against direct SV and an SV state oracle. Wide assertion
failures must also cross the bridge as SV fatals. A standalone ASan/UBSan driver
calls the generated bridge ABI with dirty input padding, checks output padding,
and verifies unchanged output buffers and held state after a caught failure and
retry. The separate benches force-include Verilator's generated DPI header when
compiling the bridge to check its C ABI against the SV declarations. The
production-driver run links the runtime with its own `noexcept` declarations.

```sh
python3 rhodium/backend/tests/rsim/sv_bridge.py
```

This requires Verilator but no CIRCT. It runs in the rsim differential suite,
not the HDL-free native suite. Changes to `sims/TestDriver.v` or its native
lifecycle runtime also select that CI lane. Generated models, wrappers, builds, and logs remain temporary; failed
runs retain them for diagnosis. Host contracts in `tests/rsim-sv-test.rhm` cover
boundary diagnostics, source preservation, deterministic artifacts, shared
manifests, identical standalone model artifacts, and single graph preparation.
This fixture's scope is the binding contract. Separate full-SoC smoke
qualification is described in the [simulator guide](../../sims/DEVELOPING.md).

`tests/rsim/chi_memory.py` qualifies one production `CHIDPIMemory` with 512-bit
DAT and its native registry/storage implementation through SV-hosted rsim and
direct SV. Testbench launch registers place the combinational CHI ready/valid
interface inside the clocked wrapper; they do not alter the memory controller.
The scoreboard compares cycle/response transcripts, read data, byte masks across
word boundaries, independent RSP/DAT stalls, capacity backpressure, and reset
of an incomplete transaction. A host helper freezes and checks one reset-time
registration, preloads bytes through the real store, and verifies reset retention.
Compile the production DPI adapter against generated declarations on the direct
route; the rsim route also checks its wrapper declarations. Run it with
`python3 rhodium/backend/tests/rsim/chi_memory.py`. It runs in the differential
suite, and CHI protocol/subordinate changes select that CI lane.


The differential runs compare only defined values, using identical stimuli and
observation points. Register fixtures initialize through reset; memory fixtures
initialize through writes and never assume portable zero contents.
`CXX` selects the native compiler. The host/backend CI target includes the small
native run without HDL tools; the existing backend differential lane also runs
the rsim/direct-SV comparison. Host tests additionally cover source preservation,
deterministic naming independent of global IDs, and prepared-graph reuse.
Structural emission checks protect output-only evaluation at state roots and
empty output dependency sets while retaining pre-edge updates and foreign
effects. Behavioral scoreboards cover the resulting output and edge semantics;
CI does not impose runtime thresholds for this optimization.
`tests/rsim/branches.py` checks conditional computation against independent
oracles and direct SV. Native-only execution counters verify skipped arithmetic
under output muxes, register capture/reset, memory read/write enables, DPI
enables, and assertion guards. Nested selections, aggregate captures, shared
producers and mux results, datapath-derived enables, resetless state, model
copying, and failed-edge retries retain their behavior. Repeated arithmetic uses
and DPI arguments check that shared branch producers execute once; a producer
used in alternative mux arms checks that sharing cannot escape branch scope.
The same conditional scoreboard runs with lookup, 3-bit one-hot, and 65-bit
one-hot selections, with the default choice on the highest bit.
Paired consumers check shared-guard computation counts for registers, calls,
assertions, reads, and writes. A 256-entry peer memory checks byte-sized frame
addresses at the carrier limit.
One-bit AND/OR cases count exclusive arithmetic in both evaluation phases,
including nested Boolean/mux selections, reset-gated captures, shared outputs,
and repeated operands. Wider bitwise AND retains eager operand computation.
The ordinary and forced-region native runners both include these fixtures.
The cache fixture counts arithmetic across lookup helpers while only the
selector changes, including disjoint keys, the highest mask bit and default
misses. Planner tests cover competing selectors and independent consumers.

`tests/rsim-evaluation-test.rhm` checks planned consumers, value availability,
storage dependencies, shared output computation, and occurrence identity with
Builder fixtures. Scalar scratch checks cross the 8/16/32/64-bit storage
boundaries and require arithmetic-carrier loads at producer aliases and helper
imports. Reused scalar slots must have disjoint full-region live intervals, while
cached layouts retain unique slots. Compact state/frame fields and direct state
bindings are checked separately. Small forced budgets check region boundaries against an
independent backward liveness walk, including shared constants and final consumers.
`tests/rsim-decode-test.rhm` compares specialized schedules against an independent
canonical-integer interpreter, exhaustively covering dynamic bytes with constant
record fields, noncontiguous cubes, bitwise facts, vector packing, wide extensions,
partial outputs and defaults. Sparse wide relations retain bounded fallback;
state remains unknown despite reset values. Effect-root checks cover registers,
memory, assertions and ordered foreign calls after pruning. `tests/rsim/decode.py`
executes generated aggregate-table models with AddressSanitizer and UBSan,
including model copying, dirty input padding and shared tables. It checks
every 16-bit input to masked and sparse paged decoders, covering overlapping
rows, partial output care, default values, and 16-bit page and row IDs.
The native runner includes this fixture, and forced
region fixtures use the production target's optimized schedule.
`tests/rsim-cse-test.rhm` checks transitive expression sharing, operand order,
type/attribute distinctions, scalar cast chains with preserved public types,
retained aggregate packing casts, deterministic and idempotent rewriting, complete
consumer remapping (including optional value zero), and preserved effect/resource
identity. Native and direct-SV scoreboards exercise the optimized target with
independently authored duplicate arithmetic and existing state, memory, assertion,
and DPI fixtures at ordinary and forced-small region budgets.
`tests/rsim-array-updates-test.rhm` checks exact lane matching, common clear/enable
wrappers, wrapped-index non-matches, retained shared consumers, deterministic
pruning, and effect/resource remapping. An independent schedule interpreter compares original and forwarded
reads with mixed 1/2/64-bit indices, 129-bit nested leaves, equal invalid indices,
update priority, and ordered lookup arms. Bounded-query and shared-DAG cases
check deterministic/idempotent rewriting and dependency order. Projected nested
muxes must match every lane, selector, and ordered key
before reusing an earlier aggregate. Dynamic native/direct-SV scoreboards observe
expanded updates, a prioritized work/grant chain with shared whole-array and row
consumers, and old-state capture across reset, eval-only calls, and out-of-range
indices. Guarded updates additionally check clear-over-write priority, shared
lane observations, and old-state capture for scalar and record elements.
Constant-ROM fixtures cover aggregate updates containing wide leaves.
`tests/rsim-register-arrays-test.rhm` checks exclusive destination assignments,
retained shared versions, reset at step zero, unchanged schedule identities, and
leaf availability across region boundaries. A row-only observer must stop holding
an update live after forwarding, while a genuine whole-array observer still blocks
fusion. Dynamic scoreboards cover chained write priority, shared output/register consumers, old-state reads, reset and
unreset destinations; wide fixtures add wide record leaves and mux keys.
Assertion fixtures observe forwarded pending-array reads in failure/retry
snapshots. Foreign fixtures consume forwarded reads as effect-only arguments while
retaining the existing call-order, feedback, and reset oracle.
Wide/aggregate copies check the cost heuristic and oversized-item handling.
Planner checks validate structured backing, borrowing and helper-local fallback,
deterministic slot allocation, and array-run expansion against the original
ordered operands, including direct/indirect and descending/strided gathers.
For rendering-neutral refactors, compare complete generated fixture artifacts
before and after at both default and forced small region budgets; use the simple
RV5Stage SoC to check large-layout emission as well.
Emission checks additionally protect local-only intermediates, crossing-value
slots, aggregate borrowing and its local-operand fallback, direct vector
construction into distinct boundary slots, deterministic helper order, and
effect-free helper bodies. The aggregate native/direct-SV scoreboard
checks chained and multi-arm selections with constants, nested records/vectors,
dirty padding, repeated constructor operands, and pre-edge register capture;
it also checks forward/reverse/strided gathers, mixed loop/scalar runs, fills,
and gathered state before and after an edge. The wide scoreboard repeats fills
and direct gathers through wide carriers. Structural checks ensure the split
aggregate fixture actually emits both direct and indirect loops; behavioral
oracles check their values under ASan and UBSan. Force small boundaries through
the existing native Builder scoreboards and sanitizers with:

```sh
python3 rhodium/backend/tests/rsim/run.py --region-budget 24
```

This fixture-only control covers scalar/aggregate/wide evaluation, reset and
simultaneous updates, asynchronous/synchronous/masked memory, assertion failure
and retry, DPI arguments/results, independent models, and repeated `eval()`.
Add `--differential` for the same direct-SV comparisons. Production integration
fixtures (UART, CHI, and the SV bridge) keep the ordinary target and default
budget. Keep these dependency contracts alongside behavioral tests when changing
evaluation planning or frame construction. For helper/layout changes, run both
the default differential suite and the forced-boundary native command, then
qualify optimized SoC compilation and smoke execution separately.

### Behavioral coverage

| Family | Required distinctions |
|---|---|
| RTL | Widths 1/5/65; modular arithmetic and overshifts; shared hierarchy; packed layouts/casts; dynamic vectors and write sets; partial outputs; reset/hold/edge timing; asynchronous memories; CDC stage latency |
| Synchronous memory | Depths 1/3/4; 1R/1W/1R1W/1RW; scalar/aggregate data; bit, granule, and whole-word masks; per-bit definedness; old read results; independent instances |
| Assertions | Guard/reset suppression; pre-update sampling; occurrence/label diagnostics; two passing and six expected failures; all eight scenarios with synthesis defined |
| DPI | Native and packed widths through 129 bits; wide inputs/out results; held results; independent clocks/enables; call multisets and instance scopes; generated C-header ABI; explicit synthesis rejection |
| Authored integrations | UART bidirectional serial/PTY behavior, and event runtime/elastic lineage and functional equivalence, reusing package-owned benches and native models |

Only defined output bits enter comparisons or differential transcripts. Oracles
track startup and partial initialization explicitly; undefined addresses,
collisions, invalid write sets, and unconstrained decode bits do not gain a
promised value. Stimuli use temporary hex tables rather than enormous unrolled
SV benches. Wide transcripts are chunked to respect Verilator argument limits.

CIRCT memory helpers are isolated per artifact/width. The reference pipelines
lower high-level memories before sequential lowering and use memory simulation
with randomization disabled and undefined disabled-read results. Synchronous
memory benches run with `SYNTHESIS` defined. DPI runs separately because it
rejects that mode. The reference type fixture renames a `Packet` output to
`restored` to avoid the pinned CIRCT exporter's typedef-shadowing issue; the
direct fixture retains the collision and both share the same bit-level oracle.

Event integrations select `event_trace_pass` through the RTL pipeline and compare
JSON/C++ descriptors across targets. Their event and Flow dependencies select
both backend CI lanes.

Authored integrations compare logical signatures, module inventories, portable
lowering decisions, and source preservation. Their shared behavioral benches
are not complete cycle-trace equivalence proofs. The UART minimum-divider
fixture permits `UNSIGNED` for a legal constant comparison; other diagnostics
stay fatal. SoC smoke validation and its additional warning allowances belong
to [simulation maintenance](../../sims/DEVELOPING.md).

After changes, run boundary, license, parameter-annotation, and whitespace audits
as applicable. CI runs the direct lane without CIRCT and the differential lane
with both tools. Keep dependency routing current when fixtures reuse another
package's circuit, bench, or native model.

For the private persistent-region experiment, run
`python3 rhodium/backend/tests/rsim/cache.py` to count actual pure helper calls
and multiplication executions across settled ticks, input-only evaluation,
an unrelated active counter, resets, and independent model copies. Its aggregate
fixture also checks direct state projections, chained immutable decode pointers,
mutable-pointer rebinding across bank swaps, decode defaults/selector changes,
and copy/move independence after the source model is destroyed. Run
`RHODIUM_RSIM_TEST_CACHE=1 python3 rhodium/backend/tests/rsim/run.py --region-budget 24 --differential`
for existing native/SV behavioral oracles with cached Builder fixtures. Branch
execution counts become upper bounds for cached pure work; consumer effects
retain exact count checks. The normal suite keeps the original eager counts.

For forced-budget module-cut coverage, add `RHODIUM_RSIM_TEST_MODULE_CUTS=1`
to either forced-budget command above, with caching independently on or off.
`rsim-evaluation-test.rhm` checks unchanged ordering, exact liveness, conditional
ownership, budget limits, coalesced tiny instances, split large instances, and
repeated-definition instance identity. Compare runtime, native compile time,
executed helper counts, and boundary storage at the same budget before changing
the default partitioning.

`rsim-sv-test.rhm` also exercises both public partition strategies on a hierarchy
large enough to form different helpers at the default budget. It checks native
and SV-bound models, ordinary and prepared compilation, ordered pipeline sidecars,
distinct result identities, repeatable emission, and unchanged source graphs.
