<!-- Describes the row-banked physical data cache selected by RV3Wide. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Row-banked L1D

RV3Wide selects `BankedL1DCache` from `cores/common/cache/banked-l1d/cache.rhdl`.
It shares the simple cache's [lookup and authorization interface](../README.md),
but allows the load/store reply reordering described below. There is still
only one external demand port; internal banking does not let the core issue
two scalar loads at once.

Four single-ported data banks per way are interleaved by **row**, not by
line or way. On RV64, consecutive 16-byte rows of one line occupy banks
0, 1, 2, and 3. A bank can accept a read and a write to different rows
together by buffering the write. Up to three more speculative scalar reads
can use the bank before the write drains. Matching reads see the buffered
bytes. The drain can accept another write but not a read in that bank. A speculative
load and a refill can also use the same row in different ways without
buffering the write. The filling way cannot supply a hit.
Tags and permissions are banked by set instead, since a
cache line has just one tag. Each lookup needs all its required banks in
the same cycle.

The fresh-demand path can read alongside the older service/replay path when
their banks and ordering constraints permit. When service has no lookup,
an authorized load can use that lane alongside a speculative scalar load
if their tag and data banks differ. A conflict favors the scalar lookup
on admission and the authorized load on retry. An accepted, authorized
request is never sent back to the caller. Dirty victim reads and refill writes
use the row banks directly. A held outgoing CHI data beat does not reserve
the SRAM bank, but its victim stays protected until copyback finishes.
An ordinary load can hit a different way of a set being refilled or
written back. The outgoing victim remains visible to snoops but cannot
supply a demand hit. Only one replacement at a time can own a set.
Misses to distinct sets can request dirty copybacks independently. The first
granted victim can drain even if the older miss is still waiting for its grant.
Their writeback engines share one victim reader and one outgoing CHI data port;
refills can finish out of order.

On a speculative scalar load hit, the youngest committed store overlapping
any requested byte can supply the data, including a store committing that
cycle. It must cover the entire load. A partial overlap causes a replay;
the cache does not merge bytes from multiple stores or from SRAM.

An ordinary load looks up tags and its data row on admission, even behind
older disjoint loads. A bank conflict holds the accepted read at ingress.
A safe hit captures its bytes in a 24-entry return queue; delivery waits
for older load data, but neither a way nor an MSHR is pinned by the consumer.
A miss or a lookup that cannot safely complete uses the ordered service
window for acquisition, same-line merging or retry. When a queued
load bypasses older disjoint stores, its descriptor becomes available for a
new request on the cycle after its reply enters the response FIFO.

A younger ordinary store can enter the window on the same cycle that a
load captures a hit. If the load is retrying a bank read or needs the
window itself, one accepted store can wait at ingress. The store cannot
become visible before the older load has captured its data or taken its
earlier place in the window. When the window has space, the next load
can enter on the returning lookup's cycle. It may hit past a waiting
store only on a different line.

For arbitration before the demand port, `cached_load_blocked` and
`cached_store_blocked` report whether an ordinary, default-locality request
of that kind lacks ingress space. They account for the first lookup, replay
descriptor and store operand as applicable. They are independent of the
offered address and do not promise a hit or override the request handshake.

RV3Wide's eight miss slots share that window. A distinct miss that finds
all slots occupied waits in the window, not
in the SRAM lookup path. It rechecks the tags once a slot becomes available.
An eligible head load requests its data even while an unrelated miss is
outstanding. A blocked head can lend the service port to a younger request
for tag-only miss discovery; that probe does not retire the younger request.
Stores, store-conditionals and AMOs also reserve one of sixteen write-operand
slots. Loads need no operand slot, so a full write pool alone does not block
a load. Neither limit changes the one-request-per-cycle demand port.

Same-line loads can share an acquisition. Even when the oldest store cannot
replay, a younger ordinary demand in a different set can use a spare tag bank
and MSHR to acquire its line. This moves permission, not data: a store's byte
mask, data, and acknowledgement stay in store order. A probe that revokes its
ownership forces a fresh lookup.
An ordinary load can capture a resident line before older disjoint requests
complete. It cannot sample stale bytes across an older same-line access
or a nonordinary operation such as an atomic or cache-management request.
Load data stays in load order and store
ACKs stay in store order, including under backpressure. A plain store ACK
uses a separate context-only queue. An ACK and a disjoint load hit can enter
their respective queues in the same cycle, even if the external sink is stalled.
The ACK has priority on the shared Decoupled reply port and can displace
a load offer that has not transferred; the data
stays queued. SC status and AMO results are data, not plain store ACKs. This rule applies
equally to scalar and raw-beat requests; response context is opaque.
These are properties of the banked cache, not configuration options on the
[simple L1D](../l1d/README.md).

RV3Wide always uses the address-only [MLOP predictor](mlop.rhdl). It learns
signed line offsets from ordinary load and store misses and from the first
load or store to a hardware-prefetched line. Two active 4 KiB regions can
each hold one prediction. If one targets a set reserved by a miss or
writeback, the other can still use the shared tag probe.
For a learned unit stride, acquiring a line lets the nearest prediction
advance up to four lines ahead of the latest demand sample, in either
direction within the page. Other learned offsets keep their own lookaheads.
Acquisition alone never trains the predictor.
Both loads and stores predict read fills;
a store still needs ownership before it can modify the line. The predictor
keeps each offered address stable through tag-bank or allocation contention
while continuing to learn. The cache consumes the suggestion when it starts
the fill, finds it redundant, or rejects it by policy; it does not wait for DAT.
For readable, idempotent, data-cacheable physical lines, the L1D can issue
background `ReadClean` requests to different sets concurrently. Each uses an
ordinary miss slot and leaves at least one free for demand. Prefetch prefers
an invalid way; in a full set it may silently evict a
clean, unreserved victim selected by tree PLRU. A queued load selected for
service keeps its line out of that choice through its array read. If no
eligible way remains, the L1D skips the prefetch.
Installing a prefetch marks its way recently used, just like a demand fill. While its data is outstanding, a hit in
another way can return and a miss to another set can retire. A different
miss to the reserved set may still wait. Same-line loads share the fill;
a snoop before installation can force them to reacquire the line.

MLOP can repeat a suggestion without reading the banks again. The L1D skips
a probe if that line is already being prefetched, if no slot beyond the demand
reserve will be available, or if it tracks the line in a valid way and the set
is not changing. A granted probe uses tags alone when the set has a vacancy;
a full set needs both tag
and state banks. Demand wins conflicts on
either resource. A background acquisition never initiates a dirty writeback. In a trace,
`dcache/prefetch.offer` shows the selected candidate (at most one per cycle),
`dcache/prefetch.probe` counts accepted tag lookups, and
`dcache/prefetch.acquire` counts actual background miss-slot allocations;
its `clean_victim` field distinguishes clean replacements from vacant-way fills.

The banked L1D always performs eager writeback. When a hit leaves a dirty
way at the cold end of a full set, a four-entry FIFO remembers the set;
a full FIFO drops the hint without stalling the access. The cache rechecks
the current PLRU victim before issuing a `WriteCleanFull`. At most one clean
is in flight. It writes the bytes to Home without evicting the line or giving
up exclusive write permission. An ordinary load can hit another way in the
same set while the clean is outstanding, provided the required banks are free.
A speculative scalar load can take one read turn ahead of a competing
eager-clean row. This priority does not extend to evictions or snoops.

In RV3Wide Perfetto traces, expand `dcache/request` to follow an access,
`dcache/arrays/{tags,data}` to inspect simultaneous SRAM use, or
`dcache/background/prefetch` to see predictor offers, probes, and acquisitions.
Per-slot refill and writeback remain under `dcache/mshr[i]`. Select a writeback
phase to see its CHI `opcode`: `WriteCleanFull` for an eager clean that retains
the line, or `WriteBackFull` for a dirty eviction. These folders are
display paths; queries using the original event labels in track descriptions still work.

Trace names describe actions. `dcache/demand.access` is the speculative hit
decision. `dcache/service.lookup` is an authorized lookup (or prefetch), and
an ordinary ordered load hit can return its SRAM data at `dcache/replay.hit`.
`dcache/row.hit` marks an admission hit or a queued bypass hit. An admission
hit can use the service lane without generating a `dcache/service.lookup`
event because it never enters the service window.
Transactions needing a retained decision go through `dcache/service.resolve`.
A fresh authorized hit can resolve without a second lookup; an ordered load
forwarded from the installing row cites `dcache/refill.data` instead. These are not
consecutive stages that every access traverses.

See the [contributor guide](DEVELOPING.md) for miss ownership and focused fixtures.
