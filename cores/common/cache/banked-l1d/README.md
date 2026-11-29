<!-- Describes the row-banked physical data cache selected by RV3Wide. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Row-banked L1D

RV3Wide selects `BankedL1DCache` from `cores/common/cache/banked-l1d/cache.rhdl`.
It exposes the same [lookup, authorization, and ordered response contract](../README.md)
as the simple cache. There is still only one external demand port; internal
banking does not let the core issue two scalar loads at once.

Four single-ported data banks per way are interleaved by **row**, not by
line or way. On RV64, consecutive 16-byte rows of one line occupy banks
0, 1, 2, and 3. Tags and permissions are banked by set instead, since a
cache line has just one tag. Each lookup needs all its required banks in
the same cycle.

The fresh-demand path can read alongside the older service/replay path when
their banks and ordering constraints permit. A speculative conflict replays;
an authorized request stays queued. Dirty victim reads and refill writes
use the row banks directly. A held outgoing CHI data beat does not reserve
the SRAM bank, but its victim stays protected until copyback finishes.
Misses to distinct sets can request dirty copybacks independently. The first
granted victim can drain even if the older miss is still waiting for its grant.
Their writeback engines share one victim reader and one outgoing CHI data port;
refills can finish out of order, but authorized responses stay ordered.

RV3Wide's eight miss slots share one ordered window of 16 request descriptors.
A distinct miss that finds all slots occupied waits in that window, not
in the SRAM lookup path. It rechecks the tags once a slot becomes available.
Stores, store-conditionals and AMOs also reserve one of eight write-operand
slots. Loads need no operand slot, so a full write pool alone does not block
a load. Neither limit changes the one-request-per-cycle demand port.

Same-line loads can share an acquisition. A younger store may acquire a
distinct line early, but its byte mask, data, and acknowledgement stay in
request order. A probe that revokes its ownership forces a fresh lookup.
These are properties of the banked cache, not configuration options on the
[simple L1D](../l1d/README.md).

RV3Wide has no hardware prefetch predictor enabled. With a predictor and
platform permission supplied, the banked L1D can issue one background
`ReadClean` into an invalid way. While its data is outstanding, a hit in
another way can return and a miss to another set can retire. A different
miss to the reserved set may still wait. Same-line loads share the fill;
a snoop before installation can force them to reacquire the line.

Trace names describe actions. `dcache/demand.access` is the speculative hit
decision. `dcache/service.lookup` is an authorized lookup (or prefetch), and
an ordinary ordered load hit can return its SRAM data at `dcache/replay.hit`.
Transactions needing a retained decision go through `dcache/service.resolve`.
A fresh authorized hit can resolve without a second lookup; an ordered load
forwarded from the installing row cites `dcache/refill.data` instead. These are not
consecutive stages that every access traverses.

See the [contributor guide](DEVELOPING.md) for miss ownership and focused fixtures.
