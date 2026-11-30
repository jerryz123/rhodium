<!-- Documents RHEG collector, snapshot, timing, and C++ Perfetto export contracts. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# RHEG: Rhodium Hardware Event Graph

RHEG represents microarchitectural activity as a graph of event occurrences:
nodes record annotated transfers, and edges identify their nearest contributing
parents. The compiler derives possible dependencies from typed flow semantics
and instruments actual transfers; see the
[graph-model overview and diagram](../rhodium/event/README.md#event-graphs).

This package is the independent C++ collector and export library for that graph.
Its namespace is `rheg`, and DPI symbols use the `rheg_` prefix.
It does not depend on `flow` or compiler implementation modules; the
[compiler event pass](../rhodium/event/README.md) generates its descriptor and DPI calls.

For a ready-to-run pipeline trace, start with the
[RV5Stage SoC simulator](../sims/README.md#export-rv5stage-soc-events-to-perfetto).
For a custom simulator, bind the [manifest](#validated-trace-snapshots) and
[timing](#optional-trace-timing), then choose [streaming or replay](#streaming-to-perfetto).
The [Perfetto display contract](#perfetto-display-and-queries) explains tracks,
slice names, timing, and queries.
Contributors should read [DEVELOPING.md](DEVELOPING.md) and the repository's
[source documentation requirements](../AGENTS.md#source-documentation),
including the exemption for files under `tests/`.

## DPI runtime and visualization handoff

The collector requires C++17 and the standard library. Link
[`runtime/rheg.cc`](runtime/rheg.cc) into the simulator.
Its [header](runtime/rheg.h) defines the fixed ABI and `graph()` API:

- `rheg_node` records a site, sequence, cycle, and payload width.
- `rheg_end` closes that identity at a release cycle for a `residency` site.
- `rheg_phase` records a phase change on a phased residency.
- `rheg_payload` supplies zero-padded 32-bit words, least-significant
  word first, so arbitrary fixed-width packed payloads use the same ABI.
- `rheg_edge` records an exact parent/child reference pair.
- `rheg_unknown` marks an occurrence whose immediate ancestry is incomplete in partial mode.
- `rheg_reset` clears the graph on an asserted sampled reset.

The site number is the zero-based index into **the accompanying manifest's
`sites` array**, not a hash. Together with the per-site sequence it identifies
one concrete occurrence, even for repeated module definitions. Manifest IDs
retain the exact human-readable hierarchy path.

The collector tolerates node, payload, and edge callbacks in any order and
deduplicates edges. After the simulator has settled the sampled edge, call
`rheg::graph().json()` for deterministic output; incomplete callbacks
and duplicate identities are errors. The export uses decimal strings for
64-bit sequence/cycle values to avoid rounding in JavaScript. Join numeric
sites with the compiler manifest to recover labels, hierarchy,
source locations, and payload schemas. The collector itself has no visualizer
or runtime manifest parser; the optional Perfetto library provides snapshot parsing.

## Validated trace snapshots

Generate a companion C++ header with
`event_manifest_to_cpp(traced.manifest)` from the **same** `instrument_events`
result used to emit RTL. Put `rheg/runtime/` on the C++ include path, include the
generated header, and bind its descriptor before evaluating the simulator:

```cpp
#include "my_trace_manifest.h"

rheg::graph().bind_manifest(rheg_generated::manifest());
// Evaluate the simulator, including its initial sampled reset.
// After all callbacks for an edge have settled:
const auto snapshot = rheg::graph().snapshot();
const auto trace_json = snapshot.json();
```

The generated header contains both the complete manifest JSON and
matching numeric site-width/dependency tables. It defines one
`rheg_generated::manifest()` function per instrumented top; do not
combine headers for different tops in one translation unit. The descriptor is
trusted compiler output, not an API for parsing arbitrary JSON. Binding copies
it, is permitted only once before any callback (including reset), and survives
reset. A consumer cannot attach or swap manifests after collecting a run.
Build systems must keep the generated header and RTL together: the unchanged
DPI ABI does not authenticate a wrong but structurally compatible descriptor.

With a bound manifest, validation also rejects unknown sites, mismatched payload
widths, edges outside the possible static dependency set, and parents whose
cycle is later than their child. Same-cycle edges and distinct occurrences of
one parent site are valid. Missing nodes and incomplete payload callbacks remain
permitted during collection, but must resolve before validation or snapshot.
These checks validate observed edges, not whether every required join input
emitted an edge; completeness remains enforced by the instrumented logic.

`snapshot()` requires a bound manifest and returns an owning, read-only copy
with `nodes()`, `edges()`, and `manifest()` accessors. Later callbacks and resets
do not change an existing snapshot. The call must run on the simulator thread
at a settled boundary; it is not a concurrent snapshot API. Its JSON is a
`rhodium-event-trace` object containing `manifest` and `occurrences`,
each retaining its own format discriminator. It preserves decimal-string
64-bit identities and deterministic ordering. Reset clears live occurrences,
not saved snapshots; never merge reset epochs by site/sequence alone.

The occurrence-only `graph().json()` is also available. Snapshots copy the
current epoch and require additional memory proportional to the retained graph.

## Instance context

Optional manifest `instances` entries define `{id, label, width}` for hardware
scopes. An optional `under` names a display group inside the enclosing scope:
for example, `"under": "dcache"` puts `mshr[0]` alongside other cache tracks.
The matching leading component of an event label is displayed only once; its
original label remains in the track metadata. `site_instances` gives each
site's ordered outer-to-inner scope indices.
An epoch's trace envelope holds registrations as
`{"scope": 0, "value": "2", "cycle": "17"}` in its optional `instances` array.
Values and cycles are decimal strings; scopes are numeric manifest indices.

Instrumentation calls `rheg_instance(scope, value, cycle)` once per active scope
per reset epoch. The host binds the descriptor before callbacks. Call order
within a cycle is arbitrary; settled snapshots/batches require every event's
contexts to have registered no later than that event. Duplicate, out-of-range,
unknown, and already-streamed registrations are rejected. Reset permits new
values; `clear()` preserves epoch context. These IDs are not node payloads and
do not replace `(site, sequence)` occurrence identity.

The exporter nests the existing label hierarchy under groups such as `hart[2]`
and `bank[5]`, inheriting scope through the hardware subtree. It never merges
distinct scopes solely because their values match. Explicit shared-track groups
must stay within one scope chain. Old traces without instance tables retain
their existing layout; per-transaction changing IDs are not supported.

## Residency occurrences

A manifest's `residency` site represents one retained owner's lifetime, with
the same identity, captures, and graph edges as other occurrences. The typed
descriptor lists these indices in `Manifest::residency_sites`. `rheg_end` /
`Graph::record_end` attaches an optional `end_cycle` to the existing node; it
must be later than admission. The snapshot records it as a decimal string.
An absent end means ownership is still open, not a zero-duration event.

Streaming batches carry release updates separately in `CycleBatch::ends`
(JSON `ends` entries have `site`, `sequence`, and decimal-string `cycle`). An
end may refer to an already streamed node, but must itself be newer than the
watermark. Payload and ancestry remain immutable. Ends and node callbacks are
order-independent within an unsettled batch. Duplicate, orphan, mistimed, and
non-residency ends are rejected.

Perfetto emits a half-open `[capture_cycle + 1, release_cycle + 1)` slice,
showing the cycles in which the registered owner is observable. The occurrence
and its `cycle` argument still identify the admission edge. Identity and
outgoing arrows remain usable after release. Explicit track groups may combine
residency sites of alternate modes, but cannot mix residency and transfer sites;
overlapping owners on one track are rejected. End-of-export does not invent a
release: unfinished slices retain Perfetto's incomplete duration (`-1`). As
before, each streaming writer covers one reset epoch and must finish before reset.

Completed residency and stall slices include `duration_cycles` in their event
details (SQL key `debug.duration_cycles`), including intervals lasting one cycle.
Residency counts `release_cycle - capture_cycle`; stalls count
`last_observed_cycle - first_observed_cycle + 1`. Counts use exact hardware
cycles, independent of nanosecond rounding. They are integers through `INT64_MAX`
and exact decimal strings above it. The exporter adds the argument at slice end,
so unfinished intervals have no final count. Ordinary transfer slices omit it;
event names, graph storage, and DPI callbacks are unchanged.

Phased residency sites have `phased: true` and a labeled enum field named
`phase`. That field holds the initial phase. Sparse `rheg_phase` callbacks
add `phases` entries to saved occurrences and streaming deltas. Each entry
identifies the original site and sequence, the cycle that observes the new
phase, and the enum value. Perfetto partitions the occupancy into consecutive
enum-named slices on the same track. Each slice reports its own
`duration_cycles` and shares the original occurrence's other arguments.
Flow arrows remain attached to the admission slice.

## Named captures

Compiler manifests include an ordered `fields` schema for every site and
matching C++ `Manifest::fields` tables. Each field has a unique ASCII identifier
name, positive width, LSB offset, and encoding. Fields exactly cover the compact
capture in declaration order, most-significant first; omitted observations do
not occupy bits or generate callbacks. A zero-width site has an empty field list.

At a settled boundary, use `graph.field(ref, "pc")` or
`snapshot.field(ref, "pc")`. `FieldValue` provides width, encoding, LSW-first
words, lossless `hex()` and `decimal()`, and checked `unsigned_value()` /
`signed_value()` access for values up to 64 bits. `decimal()` interprets the sign
only for the `signed` encoding. `capture_field(node, field)` also works on a
cycle batch without requiring a retained graph.

Perfetto preserves capture names such as `pc` and `instruction`
(SQL keys `debug.pc`, etc.). The built-in names `cycle`, `sequence`,
`ancestry_unknown`, and `duration_cycles` are reserved and rejected as capture
names. Bitvectors default to fixed-width hex
strings. Booleans and integers use native scalar arguments; values wider than
64 bits, and unsigned values above INT64_MAX, use exact decimal strings.
Raw word arrays and aggregate widths are no longer normal display arguments.
An explicit raw capture appears as `raw`.

Snapshots without named-field metadata use raw-word display and cannot provide
named lookup.
Mixed schema presence, duplicate names, overlaps, gaps, out-of-range fields,
invalid encodings, and JSON/C++ table mismatches are errors. The collector
validates typed descriptors without acquiring a JSON dependency; the shared
export library interprets the same schema for streaming and replay.

## Partial ancestry

Partial compiler traces retain known edges and describe missing contracts in
the manifest's optional `gaps` table (`site`, `boundary`, `reason`). These gaps
appear in Perfetto track descriptions as `ancestry_gaps`. `rheg_unknown(site,
sequence)` marks an occurrence whose immediate parent set is incomplete;
the order-independent collector stores `Node::ancestry_unknown` and emits
`ancestry_unknown: true` only on affected JSON nodes. Perfetto displays the
corresponding `debug.ancestry_unknown` string argument as `true`. Absence means
no unknown contributor, not necessarily a parent: inferred roots can be
completely known and parentless. Descendants name the checkpoint
normally; the flag is not a transitive taint. Stall runs split when it changes.

## Enum labels

Fields with `encoding: "enum"` carry a nonempty `symbols` array of
`{"value":"2","name":"ReadClean"}` entries. Values are exact unsigned decimal
strings; names and values must be unique and values must fit the field's width
(1–64 bits). The compiler supplies these tables from hardware enum declarations.
`Field::symbols` carries the matching numeric/string pairs in the C++ descriptor.

Perfetto enum arguments display the member name, or fixed-width hex for unknown
values. Numeric captures remain unchanged in the graph and saved JSON; the
static symbol table preserves their encoding without a duplicate numeric argument.
An explicit `label: true` also selects one enum field per site as the Perfetto
transfer slice name using the same formatting. Track names are unchanged. Enum labels take precedence
over instruction mnemonics; without selection, existing naming behavior remains.
Stall slices are always named `stall`. Symbol tables live in static track
descriptions, not repeated event arguments.
RHEG contains no CHI-specific opcode table and does not correlate transactions.

## Instruction disassembly

Fields with `encoding: "riscv"` include `isa` (an explicit RV32I/RV64I ISA
string) and `pc` (a same-site hex/unsigned capture alias of XLEN width).
Instructions may be 16 or 32 bits; a 32-bit capture can hold a zero-extended
compressed instruction. Unsupported widths, missing PC references, and malformed
ISA configurations are errors. This format is opt-in: a field merely named
`instruction` is still ordinary hex unless tagged.

The shared C++ exporter uses Spike's pinned disassembler to show assembly under
the original field name. It resolves relative branch/jump targets using the
associated PC, wrapping at XLEN; it does not resolve ELF symbols. Unknown or
unsupported encodings retain fixed-width hex. Disassembly is presentation, not
an architectural legality check. The graph and snapshot preserve the original
bits, available through the normal field accessors. Live and standalone exports
use the same formatter.

Without an explicit enum label, a site with exactly one `riscv` field names each
transfer's Perfetto slice with its disassembled mnemonic (including aliases such as `li`
and `j`), or raw hex for
an unknown encoding. The full assembly remains in the field argument. Track
names retain the leaf labels, such as `s2.decode` under `core`; queries selecting
stages should use the full label in the track description. Sites with no instruction
field or multiple instruction fields use the final dot-separated component of their leaf label.

## Optional trace timing

Before any simulator evaluation or callback, bind run timing separately from
the compiler manifest (the two bindings may occur in either order):

```cpp
rheg::graph().bind_timing(rheg::TraceTiming{100000000, 0});
```

`TraceTiming` holds a positive 64-bit `clock_frequency_hz` and a 64-bit starting
`epoch_id` (default zero). Binding copies the values and is allowed only once,
before any callback including reset. There is no assumed frequency default.
SoC integration should supply `SoCClockConfig.clock_frequency_hz`, not
`timebase_frequency_hz`; standalone integrations supply their own frequency.
The [RV5Stage SoC simulator](../sims/README.md#export-rv5stage-soc-events-to-perfetto)
supplies this timing in its opt-in trace build; other integrations bind it explicitly.

`Snapshot::timing()` returns a const optional timing value. Untimed snapshots
remain supported and retain their existing JSON shape. Timed snapshots add an
optional `timing` object to the trace envelope, outside `manifest`:

```text
"timing": {"clock_frequency_hz": "100000000", "epoch_id": "0", "origin": "cycle-zero"}
```

Both integers use decimal strings to preserve all 64 bits. The fixed origin
means cycle zero maps to timestamp zero in each epoch; no wall-clock alignment
is implied. At 100 MHz, each cycle represents 10 ns. The collector keeps exact
cycles and does not perform timestamp conversion.

An initial asserted reset preserves the supplied epoch ID. After a deasserted
reset callback or any occurrence callback, the next asserted reset increments
the epoch once and clears live occurrences. Holding reset asserted does not
increment it repeatedly. Frequency survives reset, and old snapshots retain
their original epoch and data. Epoch exhaustion is an error before clearing
data, never wraparound. `clear()` only discards occurrences, not timing or epoch
state; it is not a substitute for the reset callback. Capture at a settled
boundary before asserting reset if the previous epoch must be retained. Epoch
IDs distinguish epochs within a run, not independently started simulations.
The existing RTL emits reset callbacks only while reset is asserted. Occurrence
callbacks distinguish nonempty epochs without harness changes. To count empty
epochs too, the harness must call `graph().reset(false)` after reset deassertion;
without that notification, empty intervals between asserted resets are
indistinguishable from continuously held reset and share an epoch ID.

## Streaming to Perfetto

The optional [`rheg_perfetto`](perfetto/rheg_perfetto.h) C++
library writes native `.pftrace` packets as settled batches arrive. The same
encoder powers the standalone `rheg-perfetto` snapshot converter.
Build with Moon, Python 3.9+, and a C++20 Clang/GCC compiler on macOS or Linux:

```sh
moon run rhodium:trace-converter
```

The exporter requires system zlib development headers/libraries and nlohmann
JSON headers as explicit build dependencies. On Debian or Ubuntu, install
`zlib1g-dev` and `nlohmann-json3-dev`; with Homebrew, install `zlib` and
`nlohmann-json`. It builds only the parser
and disassembler from the pinned [`riscv-isa-sim`](../riscv/riscv-isa-sim/)
submodule after applying the adjacent ordered patch series to a build-local copy.
Initialize that submodule before building RHEG. The Spike simulator and FESVR
are not built by this target. Python only materializes that patched source tree
during the build; no Python participates in conversion or at runtime.
No LLVM, external disassembler process, Perfetto SDK, or protobuf runtime is
required.

The build discovers the installed header through `pkg-config` when available,
then falls back to the compiler's normal include search path. To select a
specific installation, pass `NLOHMANN_JSON_INCLUDE_DIR=/path/to/include` to
the task environment, test runner, or simulator build. A missing header produces an
actionable build error; no dependency is downloaded automatically.

Outputs live under `.rhodium-cache/moon/trace/`. For integration, run
`moon run rhodium:trace-runtime` and link
`librheg_perfetto.a`, `librheg_runtime.a`, and system zlib in that order. Do not
also compile another copy of the collector. After binding a manifest and timing,
begin a stream on an empty graph:

```cpp
#include "rheg_perfetto.h"
#include <fstream>

auto& events = rheg::graph();
const auto header = events.begin_stream();
std::ofstream output("trace.pftrace", std::ios::binary);
rheg::PerfettoWriter writer(output, header.manifest(), *header.timing());
// Evaluate the simulator and let all callbacks settle for event cycle N.
writer.write(events.finish_cycle(N)); // Repeat at settled boundaries.
events.end_stream(); // Only after the final batch has been delivered.
writer.finish(); // Flush final framing and report output errors.
```

```sh
.rhodium-cache/moon/trace/rheg-perfetto snapshot.json > replay.pftrace
.rhodium-cache/moon/trace/rheg-perfetto --gzip snapshot.json > replay.pftrace.gz
```

The binary reads a complete timed `rhodium-event-trace` snapshot emitted by
`snapshot().json()`, validates it, and writes binary Perfetto to stdout with
diagnostics on stderr. A library caller can use `read_event_trace(input)` and
`write_perfetto(output, snapshot)` for the same operation. It is a snapshot
postprocessor, not a parser for the optional cycle-batch JSON log. Streaming
passes typed batches directly to the writer, without JSON serialization or a
helper process. Streaming and replay use identical uncompressed ordering and encoding.

### Shared tracks

Sites of the same kind with the same complete label automatically share a
Perfetto track when they have the same explicit instance-scope chain, regardless
of their RTL module paths. For example, ordinary vector result completion and
packed-load VRF writes share `vector/complete` across sibling modules. Packed
transport reclamation uses the separate `vector/slot.release` label and may
coincide with a result completion. Distinct declared hart or
bank scopes remain separate even when their runtime IDs match. Without instance
context, matching labels and kinds share a track across the whole design.
Their graph identities, captures, and parent edges remain distinct.
Same-cycle activity on an automatically shared track is rejected, so a common
label asserts that these modes are exclusive.

To move a lane without merging it, pass a `PerfettoTrackPaths` map after the
track groups argument to `PerfettoWriter` or `write_perfetto`. Keys are original
event labels; values are slash-separated display paths within the original
instance scope. The map does not change slice names, captures, or ancestry.
Explicit groups take precedence.

To group differently labeled sites, supply
`PerfettoTrackGroups` as the fifth `PerfettoWriter` argument or fourth
`write_perfetto` argument (after compression). Each group contains a display
`label` and at least two exact event-site IDs of the same kind (transfer or
residency). Stall companions automatically
follow their transfer site. This changes only presentation, not graph identity,
captures, or parent edges.

Both APIs accept groups parsed by `read_perfetto_track_groups(input)`. The
standalone converter accepts the same configuration with `--tracks`:

```json
{
  "format": "rheg-perfetto-tracks",
  "tracks": [
    {
      "label": "vector/s2.issue",
      "sites": [
        "SoCHarness/soc/rv5stage/core/wb_vector/execution/event:0",
        "SoCHarness/soc/rv5stage/core/wb_vector/execution/packed/event:0"
      ]
    },
    {
      "label": "vector/complete",
      "sites": [
        "SoCHarness/soc/rv5stage/core/wb_vector/execution/event:1",
        "SoCHarness/soc/rv5stage/core/wb_vector/execution/packed/event:1"
      ]
    }
  ]
}
```

These illustrative IDs must match the actual trace manifest; event indices can
change between builds. There is no wildcard or global label-based merging.
Name each instance's sites explicitly and use separate display paths such as
`core0/vector/s2.issue` and `core1/vector/s2.issue` for multiple vector instances.
Unlisted sites retain their original tracks. Unknown IDs, repeated membership,
stall IDs, groups smaller than two sites, and empty hierarchy segments fail
before trace output. Same-cycle collisions between any members, including
stalls, reject the entire batch without advancing the writer. Sharing a track
asserts exclusivity; it does not arbitrate or suppress events.

```sh
.rhodium-cache/moon/trace/rheg-perfetto --gzip --tracks vector-tracks.json snapshot.json > replay.pftrace.gz
```

Shared-track descriptions contain `label` plus a `sites` array with every
original transfer and observation's complete description. They do not advertise
one representative payload schema. Each slice is decoded with its originating
site's schema; slice names retain the usual site-specific rules. A stall run
ends when its originating site changes, even if captures and parents match.
No extra per-occurrence bookkeeping is emitted. The simulator binding accepts
this file through `RHEG_PERFETTO_TRACKS`; see the
[simulator trace guide](../sims/README.md#export-rv5stage-soc-events-to-perfetto).

### Compression and encoding

For live gzip compression, pass `rheg::PerfettoCompression::Gzip` as the fourth
`PerfettoWriter` constructor argument; `write_perfetto` accepts the same option
as its third argument. Uncompressed output remains the default. Compression runs
inside the C++ exporter with bounded scratch space and a persistent deflate
dictionary, not a subprocess or whole-trace buffer. Gzip preserves every protobuf
byte; compressed live/replay bytes may differ because of batch boundaries.
Open the finalized `.pftrace.gz` directly in Perfetto. The library does not infer
compression from filenames; the simulator adapter selects it from a `.gz` suffix.

The encoder interns repeated names, categories, and captured strings, and omits
flow starts for sites with no possible outgoing dependency. These are lossless
encoding optimizations: displayed events, arguments, timing, and dependency
arrows are unchanged. Intern tables are bounded, with inline fallback for new
strings when full; cycle and sequence values remain exact inline decimal strings.

### Stream lifecycle and failures

The caller owns the output stream and must keep it alive for the writer's
lifetime. Choose a fresh output path: ordinary file opening and shell redirection
can overwrite an existing file. Each writer represents one reset epoch.
Call `writer.finish()` after the final batch, before closing the output stream.
It is idempotent, rejects subsequent writes, and reports finalization failures;
the destructor only releases resources and does not silently finalize output.
The standalone converter finalizes automatically. In uncompressed mode, each
successfully written batch is flushed and leaves an importable prefix. In gzip
mode, output is compressed incrementally but Perfetto requires the final gzip
footer: import only after `finish()`. An interrupted process may leave an
incomplete gzip file; normal simulator exit and timeout both finalize it.
I/O failure can leave a partial final packet: treat the output as incomplete,
do not resume the same writer. Invalid batches do not advance writer state;
retain the batch returned by `finish_cycle` if retry is needed. A converter
error can leave partial stdout; discard that output. No recording service is
needed. This is incremental file generation, not a live-refresh connection to
the Perfetto UI.

`finish_cycle(N)` is a watermark: no later callback may supply a node at or
before N, a payload for a flushed node, or an edge to a flushed child. Watermarks
must strictly increase; the first may be zero and empty batches are allowed.
An old parent may acquire new children in later batches. Validation failures
leave the pending batch available for completion and retry. Batches own their
new nodes and edges. Capture mode still retains the complete in-memory graph
for snapshots; use callback APIs, not direct mutation of public graph containers,
while streaming. The exporter retains a compact identity/cycle index for the
epoch, so neither component claims bounded total memory.

End the stream before reset (except an initial held reset before activity),
then use a new header and output file for the next epoch. The simulator must
supply the instrumentation's event-cycle count, not an unrelated harness tick.

## Perfetto display and queries

Each transfer becomes a one-cycle slice spanning `[N, N+1)` on a track named
with the leaf of its annotated transfer label, without a synthetic thread-ID suffix.
Same-name sites of the same kind and explicit instance-scope chain share a
[track](#shared-tracks); its stall
observations share that track. These are non-thread tracks
grouped under a custom track named for the top-level design. Explicit labels use
`/` to create nested groups: `x/y.b/c` places track `c` under groups `x` and `y.b`.
Dots do not create groups. For example, `dcache/chi.txreq` creates a `chi.txreq`
track under `dcache`, alongside `dcache/s1.access`'s `s1.access` track.
Every group requests lexicographic child ordering, independent of site IDs or callback order; viewers
may override this display hint. Occurrence arguments contain only exact
cycle, sequence, and captured values (legacy snapshots retain their raw words).
Slice names normally use the final dot-separated component of their leaf labels:
`frontend/s0.request` displays as `request`, while the track is `s0.request`.
Leaf labels without dots or ending in a dot remain unchanged. A single tagged instruction uses
its [disassembled mnemonic](#instruction-disassembly) instead. An explicitly
selected [enum label](#enum-labels) takes precedence over both. Stall slices are
always named `stall`, retaining disassembly, opcode, and other captures as arguments.
Labels without slashes keep their previous display. Empty path segments (`/x`,
`x/`, or `x//y`) are rejected before output; there is no escaping or path normalization.
Only explicit labels are parsed: legacy sites without a label keep their entire
hardware ID as a flat track name. Display groups do not imply RTL hierarchy or
graph dependencies. Repeated complete labels in separate instances remain on
separate tracks;
an event named `x` is distinct from the group used by `x/y`. Stall companions
always use their transfer's track, regardless of their own label.
Frequency and epoch are emitted once before occurrences as trace metadata,
available in SQL's `metadata` table as `cr-rheg.clock_frequency_hz` and
`cr-rheg.epoch_id`, with exact decimal `str_value` values. Even an empty trace
or the first flushed prefix contains these values.

Each unshared event track's description is JSON containing numeric `site`, `site_id`, full `label`,
`source_location`, `payload_width`, `kind`, and, for named captures, the ordered
`fields` layout of its transfer site. A shared track also has an `observations`
array containing each companion's full site description, including `kind: "stall"`
and `observation_of`, the string ID of the associated transfer site.
Legacy manifests without `kind` default to `transfer`.
Stall occurrences use the same capture display as transfers, but cannot be
sources of downstream lineage.
See the [compiler stall contract](../rhodium/event/README.md#stall-observations).
The UI's
track description exposes this context without repeating it on every event.
SQL can read it through `EXTRACT_ARG(track.source_arg_set_id, 'description')`
and `json_extract`. Perfetto is a visualization projection, not a reversible
graph serialization: shared-track slices do not export their numeric occurrence
site IDs. Use the graph/snapshot for exact identities. In designs where transfer
names cannot equal `stall`, queries can select stalls by that display name.
The exporter rejects multiple occurrences on a shared track in the same cycle
before emitting the batch.

Consecutive stall observations become one continuous `stall` slice when their
site, captured bits, and complete parent-reference sets match. Cycle and sequence
numbers must both be consecutive. A gap, transfer, changed capture (including
hazard flags), changed parent, or different observer starts a new interval.
Identical unlinked offers may share a visual interval; this does not establish
transaction identity or eventual acceptance for a `Decoupled` offer.

The graph and snapshots retain every per-cycle observation and edge. In Perfetto,
`cycle` and `sequence` describe the first observation. Slice timing displays
the interval through the last observed cycle plus one, with `duration_cycles`
added when it closes; no range-end bookkeeping is exported. Each unchanged
parent gets one arrow to the interval, representing
its edges to all observations in that range. Transfers remain separate and stalls
never supply lineage.

Streaming emits the begin immediately and retains one open interval per active
stall track. A later settled cycle closes or extends it; `finish()` closes any
remaining interval at its last observed cycle plus one. An unfinished raw prefix
is importable but can contain open stall slices (`dur = -1`). Use `finish()`
for a complete display, including in uncompressed mode.

Both boundaries use `floor(cycle * 1000000000 / frequency)` with integer
arithmetic and reject signed-64-bit nanosecond overflow before writing a batch.
Fractional nanoseconds are quantized independently without cumulative drift;
sub-nanosecond cycles can quantize to zero duration. This one-cycle display width
does not infer occupancy or time stalled between checkpoints; stall durations
cover only explicitly observed consecutive blocked cycles.

Dependency arrows connect exact parent and child occurrences, including delayed
fanout and joins. Events within a batch are ordered by cycle and dependency;
same-cycle dependency cycles are rejected. The display width does not alter
graph lineage.

Query stage identity through the track, independently of each slice's mnemonic:

```sql
SELECT json_extract(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.label') AS stage,
       s.name AS mnemonic,
       EXTRACT_ARG(s.arg_set_id, 'debug.pc') AS pc,
       EXTRACT_ARG(s.arg_set_id, 'debug.instruction') AS instruction
FROM slice s JOIN track t ON t.id = s.track_id
WHERE json_extract(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.label') GLOB 'core/*';
```

## Scope and compatibility

The `rheg_*` ABI and `rhodium-event-*` format identifiers are unversioned.
Use producers and consumers from the same checkout and regenerate stale artifacts
after format changes. Parsers validate format identities and payload structure;
there are no version negotiation or migration paths.

The current collector supports one instrumented top per process on the
simulator thread. It retains the whole current epoch in memory. Instrumented
designs are simulation artifacts because of their DPI calls; keep using the
original elaboration for synthesis.

Contributors should read [`DEVELOPING.md`](DEVELOPING.md) before extending the
collector, trace formats, or Perfetto exporter.
