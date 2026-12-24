<!-- Guides changes to RV3Wide's banked arrays, miss slots, and ordered request window. -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Developing the banked L1D

Read the [banked cache contract](README.md) and [shared cache guide](../DEVELOPING.md)
for the bank geometry, shared CHI engines, and fixture commands.

## Dirty-state forwarding

Each logical state reader (service, demand/bypass, snoop and prefetch) captures
the store's dirty mark and the eager cleaner's clear as separate way masks.
Each mask is zero unless its full set matches. Do not gate these registers
with the grant. The registered read-bank selector and response valid identify
which return can use them. A store and a clean may update different banks
together, but each bank accepts only one dirty write per cycle.

Suppress a physical dirty SRAM read only for a granted collision in that
set and way. Keep the permission and dirty bits separate through the bank
return mux: apply the reader's masks before encoding the CHI state, since a
suppressed SRAM output is undefined. A full state replacement owns the bank
port and cannot collide with a read in that bank.

Run `cache-banked-l1d-states` for simultaneous four-reader collisions,
denied candidates, and replacement clearing. The integrated `cache-banked-l1d` fixture also
checks that a store hit squashed before WB leaves both data and snoop state clean.

## Scheduling and ownership

[The resource scheduler](scheduler.rhdl) is the only client of the banked
arrays. Clients offer typed Decoupled commands, not bank enables. On a
transfer, the scheduler grants all required ports together. A denied command
owns nothing. The synchronous SRAM result is Valid one cycle later; the
client must have space for that result before it issues. The scheduler does
not hold request payloads or coherence permissions.

For speculative loads, use the [store buffer](../l1d/store-buffer.rhdl)
forwarding result only after the normal tag, permission and snoop checks.
Select the youngest overlap before checking coverage, with a transferring
enqueue ahead of every queued entry. Pass the row to scalar extraction;
raw reads require full-row coverage. Keep the hazard outputs independent
of forwarding for the simple L1D and for probes. Run `cache-store-buffer`
for wraparound and `cache-banked-l1d` for WB commit and partial overlaps.

Size the resident tag banks from the highest cacheable data address, not the
CHI port width. Only admitted fills may write a shortened tag. Speculative
lookups, snoops and predictor probes compare against a zero-extended bank
tag; permission and prefetch feedback still use the original physical address.

Snoop gather wins a read collision with the victim reader; refill wins a
write collision with a store. For a speculative load and a full-row refill at
the same index, the [data bank](arrays.rhdl) writes the filling way and
reads the other ways immediately. Keep the filling mask with the lookup
through physical tag resolution. Never use the writing SRAM's output,
even if its MSHR has released. Authorized reads still need every way.

Prewrite the local index, way, bytes and mask on every incoming bank write.
Only `pending` makes the saved payload live. A direct write or exact-row
split does not create a pending write. For different indices in the same
bank, the read uses the 1RW SRAM immediately and the write remains pending.
Drain on the first unused turn or after three additional
speculative scalar reads, whichever comes first. An incoming write or
waiting gather, victim or service data read in that bank forces a drain.
Only an actual read grant can postpone it. Register the local row match
with the read and forward only masked bytes of the saved way on return.
The saved entry stays stable through that return because a borrowed turn
cannot accept a replacement. On a drain turn, block all reads of that
bank but accept a replacement write. With no read or pending write, write
directly to SRAM.

Dirty marks, acknowledgements and refill forwarding use the write grant,
not the later SRAM drain. No reader can observe stale bytes in between.
Include pending writes in quiescence and maintenance drain. Run
`cache-banked-l1d-scheduler` for grants, collisions and returned bytes.

Tag and state banks default to the prefetch address. Row banks default to
the demand/bypass address and select the write address on a drain or direct
write. Only another granted client overrides a default. A tag-only prefetch
can therefore read one set while a state update writes another in the same
bank. Keep the default reader first in both state forwarding and return
routing. Qualify bank enables and returns with the actual transfer, never
the address alone.

A background fill yields its first eligible tag-publication opportunity to
a speculative scalar pipeline lookup in the same metadata bank, unless
row traffic already excludes that lookup. Use the same bank lending decision
for tag arbitration and data admission: a buffered write that can yield does
not exclude the lookup. One owed-turn bit prevents repeated deferral under
sustained demand. Snoop/update priority and demand-fill
publication are unchanged. Fresh authorized accesses, including vector rows,
do not defer publication. Queued bypass reads share the physical demand
port but do not defer publication: their eligibility depends on retiring
responses, which can themselves depend on a tag install.

For both data and store ACK credit, predict the ordered refill turn with
`publish_available` before speculative deferral. It includes snoop and
update conflicts. An ordered refill never yields, and a non-installing
completion needs no metadata bank. Check the turn against the completion
transfer and the store ACK claim against the actual FIFO enqueue. Use
the same ordered data claim to veto a queued bypass hit and to predict
next-cycle reply space. Only the transfer can enqueue a refill reply or
release the MSHR.

[The controller](cache.rhdl) reserves an ordered return entry before
accepting a data-producing request. Retry a denied ordinary load lookup
at ingress. At the return edge, recheck coherence and older aliases,
including a store still at ingress. Capture a safe hit's bytes in its
return entry independently of slow FIFO credit or ordered replies;
otherwise enqueue the descriptor for replay and mark the entry to consume
a slow reply. Only the oldest entry may deliver data.

A returning ordinary load has already used its banks. Allow a
speculative scalar load of another set to launch even if the older load
spills. Check the returning and incoming requests separately. A waiting
store still blocks this overlap.

An authorized load can borrow the service lane alongside a speculative
lookup on admission or retry. Require separate tag and row banks and no
service offer, even if the service offer would stall. Otherwise, the
speculative read wins on first admission and the authorized load wins on
retry. Register the granted route: the borrowed return belongs to the
ingress ticket, never the service window. Simultaneous hits update PLRU
with each set's own way.

A waiting store can enqueue alongside a captured hit, but cannot pass
an older spill. If a new load replaces that spill, preserve the waiting
store's priority over the new load.

Registered demand-window occupancy selects the service lookup payload
before the issue decision. Software hints can only issue from an empty window;
drop an ineligible hint rather than holding it across an ownership change.
The selected address alone never grants a bank read.

For service reads, pair the one-cycle SRAM result with its
physical window entry ID, or the address of a prefetch. Never hold a bank
return for a downstream client. Only act on a demand result if its ID still
matches the classification or retirement cursor. A load hit can go straight
to the ordered response FIFO; transactions needing a retained decision
enter the resolution slot.

A distinct miss with no free MSHR leaves the cursor unadvanced. The window
remembers that descriptor's ID and suppresses its reads while all slots
are occupied. Older classified head entries can still replay. When capacity
returns, read the tags again: a wakeup is not a coherence permission or an
MSHR reservation. This capacity wait is separate from waiting on an
acquisition that has already accepted a request.

Book an ordinary head load's read against space in the two-entry reply FIFO
**after this edge's actual enqueue and dequeue**. Never assume that the sink
stays ready next cycle. The scalar speculative hit
does not use this FIFO. Plain store hits and ordered store fills check the
separate two-entry ACK FIFO before committing their write. It holds only
store contexts. Admit store replays against the space left after actual
ACK transfers on this edge, not the presence of a store in resolution.
Enqueue disjoint returning load data independently
on the same edge, with its own producer and context. Keep the two dequeue
handshakes independent through the banked port. Neither queue may be omitted
from fence or management drain. In
`cache-banked-l1d`, the four-row replay
case checks uninterrupted returns with one physical row-6 read, then holds
the first return for eight cycles and requires exactly one row-6 read
across the entire stalled run.

## Address-only hardware prefetch hook

`BankedL1DCache` takes an optional host factory, `~prefetcher`. Given the
physical **line-number** width, it returns a circuit with `port` in the
predictor role of `L1DPrefetch`. Training and acquisition feedback are
independent Valid pulses; `candidate0` and
`candidate1` are independent Irrevocable physical line numbers.
RV3Wide's superscalar memory attachment selects MLOP on every
profile and imposes no restriction beyond the cache's whole-line PMA check.
Standalone cache users can leave the factory unset to omit predictor hardware.

- **Train (cache → predictor):** one sample on each accepted MSHR allocation
  for an ordinary load or store that must install an absent line. The ordered
  head, younger classifier and discovery path share this allocation point.
  Prepare the training line in that priority order, defaulting to discovery
  without waiting for its hazard checks. Check reacquisition using this line,
  not the shared allocation payload. Only an actual demand fill qualifies
  the sample. Zero-extend the admitted cacheable address; candidate probes
  still use the full physical line-number width. A hardware-prefetched line also
  trains once, on its first ordinary load or store. For a request queued before
  tracking began, count a load when its hit reply enters the response FIFO,
  or a store when it writes the owned line or acquires permission to do so.
  A speculative store hit counts only when committed to the store buffer.
  The demand miss takes the train port first; first-use feedback waits
  without stalling demand. SRAM retries, CHI retries, later
  row waiters, software hints, ordinary hits, and upgrades of resident lines do
  not generate extra samples.
  The port does not identify the instruction or distinguish load origins
  that the cache request itself does not distinguish.
- **Acquired (cache → predictor):** report the physical line on the
  background allocator transfer, not a probe, a candidate dismissal, or
  a CHI retry. This is speculative progress, not evidence of first use
  or a guarantee that the line will remain resident.
- **Candidate (predictor → cache):** offer a metadata read to the resource
  scheduler. If the set is full, request its state bank atomically with tags;
  otherwise read only tags. All foreground clients have first claim on the
  banks they actually use. A miss may acquire a way only if the entire line is readable,
  ordinary cacheable memory **and** the platform's `~prefetch_line_allowed`
  predicate authorizes fetching that aligned physical line. Without this
  predicate probes have no effect. Do not derive permission from a nearby
  training address or wire the predictor into the software hint port.

The predictor holds each address until the cache consumes it. Select an
unreserved set first, alternating attempts between equal-priority offers.
A reserved set cannot launch a probe, but a redundant offer can still be
dismissed. Each valid attempt sets the next preference to the other lane,
even if the probe stalls. Only a grant sets `probing`; on the return cycle,
the inverse preference selects the granted lane. The grant does not
acknowledge the candidate. If the allocation loses,
arbitrate again without reserving a way. Consume on allocation, an existing fill or resident hit, or
a policy rejection (including no clean victim or the unused-line limit).
Neither a held suggestion nor a lost grant owns a demand drain resource. Once allocated,
the MSHR owns its prefetch bit, address, way and snoop revocation until
completion. Match demands and snoops against the live slots, not the latest
probe. Suppress duplicate probes for the same in-flight line (including a
same-edge allocation); a distinct line can probe independently. Account for
current MSHR grants and completions when checking the demand reserve before a probe.
Precompute room with and without one allocation. Count a completion only
on transfer. Select with the combined demand and cleaner offers: any offer
takes one free slot, and with no free slots neither case permits a probe.
A returning prediction can allocate only while a new probe is already blocked.
Keep the actual grant for set conflicts and ownership.

Reuse the first-use tracker even after first use: a matching physical tag
and valid marked way prove residency unless the set is still filling or its
metadata can change on this edge (allocation, publication, copyback release,
or snoop invalidation). Compare each allocator input's target set with the
selected candidate in parallel with arbitration. Only the input that fires
counts, including a cleaner that reserves the set without installing a line.
Keep the allocated payload mux off the probe decision path.

The tracker captures only the physical tag bits that vary across readable,
idempotent, data-cacheable PMA regions. Bits that distinguish two such regions
are variable even if fixed within each region. Restore fixed bits for every
comparison and deferred training sample; never project an incoming candidate
or snoop onto the admitted domain. Keeping the packed tag until reporting
allows replacement and revocation without dropping pending feedback.
On a possible metadata change allow a fresh lookup, subject to the
normal bank arbitration. Do not suppress on the candidate address alone.

The candidate must still win admission on the tag-return edge. Start only
when ordered I/O and local management are neither offered nor outstanding:
`quiesce_prefetch` vetoes new probes and allocations, not an accepted MSHR.
The cache's drain status accounts for an eligible tag return independently
of its same-cycle grant, so it cannot depend on I/O acceptance. Allocate only
with no competing set owner and at least two free MSHRs. Prefer an invalid way,
then walk PLRU among clean ways excluding the LR reservation and the selected
queued load's line. A returning tagged read already excluded a same-bank
prefetch probe at grant; a returning tagless read reserves its certified set.
Neither protection extends the lifetime of a miss slot. A race with a
store resolving, awaiting commit, or in the committed FIFO vetoes eviction of
its line. Only a granted allocation invalidates the victim, before any refill
row can change. Touch PLRU on installation for both background and demand fills;
issuing a prediction alone does not change recency.
An unordered `ReadClean` may overlap distinct-set demand or prefetch misses.
Keep at most one unused prediction per set;
do not overwrite that line's feedback if a miss wins the train port. The
acquisition never takes a demand descriptor or reply
credit. A matching demand remains in the ordered window until the slot
finishes; replay checks the installed permission (including for stores).
A matching snoop before publication discards the tag installation. The CHI
engine still drains DAT and acknowledges normally, and waiters retry.

`cache-banked-l1d` checks tag-port competition and training across retries
and same-line waiters. Its scripted acquisition case withholds every prefetch
DAT while a same-set resident load and a distinct-set demand miss retire.
It then checks ordered same-line waiters with and without an intervening snoop.
`cache-concurrent-prefetch` blocks one lane behind an occupied set while the
other acquires two lines, uses the reserved fourth slot for demand, snoops
one partial fill and completes the three in reverse order. The blocked
offer must still acquire after release.
The first-use regression admits two loads before their prefetch, holds the
reply sink stalled, and checks that one sample unlocks the next same-set
prefetch for both ordered hits and hits bypassing an older store.
Warm-set cases also exercise clean replacement alongside a dirty resident,
store commit on the probe-return edge, and an all-dirty set. A repeated
candidate checks the exact probe cycle on background publication and on
accepted snoop invalidation, including a stalled snoop response. Repeat the
resident offer on each lane to check its acceptance when demand wins over
the cleaner and when the cleaner gets the next nomination.

### MLOP

[`mlop.rhdl`](mlop.rhdl) implements a small version of
[Multi-Lookahead Offset Prefetching](https://dpc3.compas.cs.stonybrook.edu/pdfs/Multi_lookahead.pdf)
behind [the shared port](prefetch-port.rhdl). Each of 16 direct-mapped
entries tracks one tagged 64-line region, its accessed-line bitmap and the
last seven positions. XOR the two lowest nibbles of the physical page number
to select the entry; the stored tag and predicted address remain unhashed.
Before recording a sample, score offsets ±1 through
±8 against the map, excluding the last 0, 1, 3 or 7 regional observations for
lookaheads 1, 2, 4 or 8. Scores are global across regions. Once after reset,
the 32nd training sample selects an initial winner per level with at least
24 votes, including that sample. This selection does not clear the scores
or restart the epoch. On every 256th
sample, include its vote, then select one offset per level with at least
64 votes. Ties favor smaller magnitude, then positive offsets. Clear the
scores, not the access maps.

Register each sample's four pre-insertion vote windows before counting.
Save the unmasked neighborhood with its regional prediction cursor. On a
decision, bypass the newly selected winners to the offer for that sample;
the following edge retains them. A following sample must not lose its vote
or inherit scores from a completed epoch.

Two cursors share the winners. A sample refreshes its physical region's
base, seen window and 64-cycle lifetime, restarting only that cursor at
level one. A new region uses a free cursor or replaces the least recently
trained one. Match the full region, not the access-map hash. Each cursor
skips duplicate offsets, observed lines and targets outside its region.
Each cursor advances when it first presents a line on its own lane. A
stalled lane holds that address through training, replacement or expiry.
The other lane can continue advancing. Only the cache knows which sets
are reserved; the predictor receives no cache geometry or hazard state.

Each live cursor remembers acquired positions in a separate 64-bit bitmap.
On a simultaneous refresh, match feedback against the resulting physical
page. Carry the bitmap across refreshes of the same live page; discard it
on replacement or reuse after expiry. Suppress already acquired positions
at all levels. For a level-zero winner of +1 or -1, skip the contiguous
acquired prefix and offer the first missing line within four steps of
the demand base. Higher levels retain their learned offsets, including
longer ones. Feedback does not update scores, history or the 64-cycle timer.

Run `cache-mlop` for cycle-by-cycle comparison with a regional timestamp
oracle, including interleaved regions, cursor replacement and an epoch
change while the offered line is stalled.
`cache-mlop-acquisition` checks probe timing when publication coincides with
a disjoint store allocation and when CompAck stalls. `cache-banked-l1d`
checks that a cleaner taking the second free slot defers the probe until release.
`cache-mlop-acquisition` also makes a demand take the MSHR allocator and train
MLOP on a prediction's probe-return edge. The same address must remain
pending through a fresh probe and acquire before demand DAT arrives,
even if the other lane is selected between attempts.
A subsequent committed store, but not
a speculative store probe, trains first use. Its two cacheable regions differ
only in PA bit 32: first use in the low region must not suppress the prediction
at the same offset in the high region.

## Eager writeback

[`L1DEagerWriteback`](eager-writeback.rhdl) owns the four-entry FIFO of set
indices and pairs each granted hint probe with its one-cycle metadata return.
A hint leaves the FIFO on probe grant, not MSHR grant. The one-stage
`ValidPipe` samples the head unconditionally. Only `awaiting_result` qualifies
`checked_set` and routes the shared bank return to the cleaner. The result rechecks
the current PLRU victim and resource availability; if a preceding probe claimed
the clean slot in the meantime, the hint is discarded rather than retried. The
cache supplies live set hazards and arbitrates the shared tag port: a
predictor probe wins over a cleaner probe.
A clean uses the last MSHR only when a second slot is available; foreground
allocations win. Once started, it reserves its set against demand mutation.
The MSHR bank advertises readiness whenever any slot is free, independently
of arbitration. The cleaner must recheck its fixed slot on the probe return
edge before offering a command; the bank asserts this precondition.
The cleaner is the allocation arbiter's last input, with or without a
prefetcher. Pass the combined offer of the higher-priority clients to the
MSHR bank alongside the command. Those clients use the circular one-hot
grant directly. Only the last slot merges a cleaner grant; a transfer to
that slot wraps priority to zero regardless of the requester. A free
slot has both engines idle and no pending replacement; the checked transfer
must reach that slot on the same edge. Use the opcode to check ownership,
not to select the slot.

Loads may probe the set and return a valid hit in any way except the pinned
way. The scheduler still arbitrates the actual metadata and data banks.
Same-set replacement waits for release. The victim reader chooses a waiting eviction
before the cleaner, but a granted packet stream keeps the reader until release.
On a same-bank conflict with a speculative scalar load, an eager-clean row
yields once. Keep the row reserved against writes and grant it the next
available read turn even under sustained load traffic. Do not advance the
gather cursor until the read transfers. Evictions and snoops do not yield.

Before a copyback grant, snoops may downgrade or invalidate the line. Only a
grant for a still-UniqueDirty line changes local permission to UniqueClean.
Use the dirty clear port, not a full permission replacement: ownership
does not change, and another way can hit on the grant edge.
The granted line remains protected until the last data packet transfers;
release neither invalidates the way nor starts a refill.

Run `cache-eager-probe` for denied probes, consecutive grants to different
sets and a return losing the slot to its predecessor. The
`cache-eager-writeback` rsim fixture exercises a racing
store, a pre-grant invalidation, and revalidation after another set's clean.
It also holds one clean in flight while five more sets nominate victims: all
five accesses retire, but only the first four sets can later trigger a clean.
The three-slot `cache-mlop-acquisition` fixture times the cleaner's return
before, on and after a demand allocation and checks the CHI IDs and residency.
It also checks that a demand taking the last slot on or just before the
cleaner return leaves slot zero available to the next demand before refill.

## Miss ownership and ordered replay

In [`mshrs.rhdl`](mshrs.rhdl), each slot owns one retryable refill and one
writeback. The classifier and the resolved head each offer an allocation containing the acquisition
and its victim; an invalid victim state means no copyback. The bank arbitrates
whole allocations and rotates among free entries. Capture the replacement target
once, on allocation. A direct refill uses the incoming line for its home lookup
on that edge; deferred launch, retry, installation and stalled completion use
the slot's held target. Both allocators evict from that target's set. Retain
only the victim's cacheable physical tag until copyback releases it; combine
it with the held set and zero line offset for retries, row reads and protection.
A matching snoop changes only coherence state. Compare the full snoop line
against the reconstructed address so high physical aliases cannot match.
RV3Wide uses CHI IDs
0 and 3–9 for refills and 1 and 10–16 for copybacks; ID 2 stays reserved
for maintenance. The two-slot fixture uses refill IDs 0 and 3 and copyback IDs 1 and 4. DAT and
tagged responses identify their transaction; untagged PCrdGrant matches one
waiting home/type pair. A grant freezes only its own victim's snoop state.
Round-robin arbitration among granted victims assigns the one SRAM reader to a
whole line. The [victim reader](victim-reader.rhdl) advances its cursor only
on a granted read, bypasses the final returned row into the offered packet,
and retains bytes if DAT stalls. The reader request names the address, way, and packet index;
after the last DAT handoff, a release request names the victim to invalidate
without reading another row. Never switch owners while a read or
backpressured data packet is outstanding.
The slot declares the trace scope once; both engines inherit it. Under the
enclosing hart, each slot has `dcache/mshr[i]/refill` and
`dcache/mshr[i]/writeback` tracks with the shared event identities
`dcache/refill` and `dcache/writeback`. The [trace hierarchy regression](../tests/mshr-trace-test.rhm)
checks both sites under each slot, not just their display names.

The bank owns one shared line of staging for unordered dirty-victim
`ReadClean` allocations. It reserves the buffer on allocation and permits the
slot to start acquiring before copyback grant. The slot offers refill packets
and a completion; the bank chooses the packet destination, holds completion
until publication is safe, and suppresses installation on discard. Route
that slot's DAT by transaction ID even while copyback owns
the SRAM; send CompAck independently of victim release. Track arrived packets
by DataID and drain them through the existing installation port only after
the owning victim completes. Direct DAT normally takes the install lane. If
the buffered line matches the valid demand-window head, give it a turn, then
let offered direct DAT win the next available turn. This arbitration does not
delay DAT entering staging or grant early permission to return load data.
Keep the MSHR until every buffered row installs
or an accepted snoop to the unpublished line discards it. Never block a victim
probe on the staged line's CompAck. Only clean acquisitions with their demand
still in the ordered window can discard a line this way.

[`demand-window.rhdl`](demand-window.rhdl) holds descriptors in 24 fixed slots.
A packed list of five-bit slot IDs gives their acceptance order. A normal head
transfer and an interior load reply may release distinct slots on one edge.
Prepare the free ID at the registered tail independently of ingress. Select
row data from the shift distance alone; use enqueue only to enable the
unshifted tail. A shift without enqueue can leave a speculative ID beyond
the live prefix. Only ranks below occupancy own descriptors. Reuse is from the
registered free mask, not that edge's releases. Prewrite the selected free
descriptor whenever there is room, even on idle or stalled cycles. Only
`ingress.fire()` publishes the ID, records its nomination and allocates any
write operand. A full window cannot prewrite on a release edge.
Shrink the classified prefix only for removals within it, including a
descriptor classified on that edge.
Bank lookups, deferred misses and trace ownership use physical IDs. Write
operands occupy a separate FIFO: allocate on accepted Store/SC/AMO, release
only when that descriptor leaves the head. Classification alone releases
neither resource. Both use registered capacity. Check the full physical byte address
before admitting a demand. Window ports and descriptors carry only the width
required by cacheable data regions; zero-extend for wider tag comparisons.

The free operand range runs from `write_tail` through `last_free` inclusive
unless `write_full` is set. An allocation consumes the tail. A retiring
writer supplies the new `last_free` from its descriptor and clears full,
even if an allocation consumes the last previously free slot on that edge.
Interior load releases never return operand credit.

Carry the predecoded operand requirement through window arbitration. Generate
deferred return tickets in parallel: the highest-priority load spill needs
registered descriptor credit, and a serial non-store already has exclusive
access and credit at admission. SC and AMO need both an operand and a ticket.
Plain stores use only the ACK queue for replies, even on the serial path.

Check that a deferred ticket coincides exactly with a non-store window
transfer. A blocked spill cannot yield to a waiting store or issue a ticket.
A captured hit can coincide with a store transfer, but never with a deferred
ticket. The earlier reservation at core acceptance covers both kinds of data
return; only a data reply releases it.

The service port chooses between **completion** and **discovery**. Prefer
the ordered head when its predecessor, set and reply capacity permit it.
A load requests the data bank with its lookup; a store needs permission,
then a masked write and an ACK. An unrelated busy MSHR does not turn a
completion lookup into a tag-only probe. Check the returned slot ID against
the cursor named by the issued command, not the cursor selected this cycle.
Prepare the head and discovery slot IDs in parallel, then let reply credit
select the ID for the shared descriptor read. A current in-flight lookup
advances only the matching rank; at prefix zero both ranks match. A stale
return advances neither. The next head may launch alongside retirement of
its predecessor.

When the head is blocked, the discovery cursor can attach an ordinary
request to a covering MSHR, allocate a distinct miss, or remember a hit way
without returning data. The discovered prefix remains in the window until
retirement. Discovery cannot pass a nonordinary operation or a store
awaiting an ownership upgrade. A shared-way observation waits for ordered
service or a change to that set rather than polling tags. Snoop, reservation
and slot-reuse invalidation apply to discovered ways as to installed ways.
Keep set reservation for replacement and mutation separate from load-hit
eligibility. Launch the synchronous load read without waiting for a physical
way. On return, check the selected set and way against active installations
and the eager cleaner. A dirty victim can still have a valid snoop tag until
copyback releases it. A nonallocating read does not pin a way. The integrated
fixture withholds the copyback grant and CompAck to check sibling hits,
victim exclusion and ordered responses.

Independently of that prefix, a nonempty window checks the spill line and
the store queue's actual output set in parallel before arbitration. Both
checks use the registered live entries, including any retiring on this edge.
A matching set blocks that candidate; an older nonordinary operation or
non-default locality blocks both. Carry the resulting nomination bit with
each offer through arbitration. Serial offers never nominate. The oldest
nominee may probe tags and state through the auxiliary bank port. A miss
can allocate after foreground clients, leaving one MSHR free for ordered
progress. Recheck set ownership, victim state and outstanding mutations
before allocating. The outgoing MSHR still reserves its set on the CompAck,
tag-publication and copyback-release edges. Discovery may allocate in a
different set on those edges. Decode each validity writer into a per-set
way mask. On the same line, publication wins over discovery or prefetch
eviction; snoop invalidation, demand allocation and eviction copyback
release win over publication. Cleaner release preserves the line.
Bank arbitration still applies to the
probe read itself. A rejected probe falls back to ordinary service; it
cannot mark a descriptor classified, consume data, write bytes or issue an
acknowledgement. The eager-writeback fixture pins the head's set and tests
acquisition before its release, both with and without an intervening LR.

Each dirty miss can start its writeback before the other is granted. A
set wakeup releases waiting descriptors but grants no permission. Full
publication certifies the installed way for matching ordinary requests; a
discovery hit certifies the observed way for that descriptor alone. Stores
require unique permission in both cases. Clear that proof on a new reservation or
snoop state change in its set, maintenance, or slot release. A certified
load requests only its data bank. A certified store skips the tag read but
still needs the ordered masked-write, dirty-mark and ACK grants. A certified
load may return while the service port classifies a resident ordinary load to
the same physical line, even a different row. A same-set classification that
could replace the line or change ownership still blocks the return. Pair the
return with its slot and reject a revoked proof; never interpret unrelated
SRAM outputs as tags, permissions, or a cleaner nomination. Normal lookup is
the fallback. The integrated fixture holds replies, reuses an invalidated
way, and downgrades a store's unique permission before replay.

Before publication, only the installing row of the active ordered load
can forward: enqueue the leader's response first, then
only forward to a classified ordinary load at the FIFO head matching the line
and row. A matching probe disables further forwarding for that miss. Never
hold installation or CompAck for a forwarded response or publish a partial tag.
Trace the selected **response producer**, not every concurrent array access.
A forwarded leader or waiter inherits the particular `dcache/refill.data` row;
a replay that returns SRAM data directly inherits `dcache/replay.hit`;
a hit processed through the resolution slot inherits `dcache/service.resolve`. Keep that
reference with the response FIFO entry during backpressure. The VLSU separately
joins its ordered request metadata, so a merged waiter retains its own AGEN
event even when its bytes come from another request's line acquisition.
On a successful SRAM replay, `dcache/service.lookup` also cites the acquisition
that the demand allocated or joined during classification. The trace keeps
the completed acquisition with the parked descriptor until it retires; it
does not look up the current MSHR slot or the last fill to an address. A
discarded fill or a hit parked behind an unrelated miss creates no such edge.
Once the ordered miss has delivered its own response, a disjoint ordinary
load at the head can replay without waiting for the remaining refill rows.
Stores still wait for release of the ordered transaction context. Replay
the classified prefix only when the target way is available. A failed
sibling lookup waits for set release before trying to allocate. Recheck
the hit at lookup; a store needs unique permission. An owned store hit can
retire during an unordered installation in a different set. The scheduler
must still grant the data write and any dirty mark. Same-set and ordered
publications retain priority. The write and ACK are one transfer.
If no response credit remains for the hit, leave the lookup replayable rather
than blocking probes behind the resolution slot. Atomics and ownership upgrades cannot retire this way.
Held refill packets retain their own install set/way. Compare that captured
set, not an incoming packet's set, with the completing MSHR. A data write
for a different set may coincide with tag publication and waiter wakeup.
For the same set, wait until the held packet has drained, including its final
row. Snoop, mutation, copyback release, and tag-port arbitration still apply.
Compose line-valid updates on the same edge: an allocation in another set
must not drop a demand publication. The `cache-banked-l1d` fixture overlaps
these two transfers and checks that a second store hits the published line
without reacquiring it or losing the first store's bytes.

For a queued load bypass, the window selects the oldest unfinished descriptor
that is not an ordinary store. Only an ordinary load is eligible; compare its
physical line against every older store and the operation held outside the
window in resolution or refill. A free demand-read port can probe that row.
Revalidate the descriptor, hit, coherence hazards and reply credit on return;
ordinary completions have priority. Use the selected descriptor to format
the SRAM row (raw beat or scalar extraction) and echo its context without
interpreting it. While a probe is in flight, select its successor independently
of the returning slot. Grant the successor only if the older hit enqueues its
reply on this edge and space remains for the next result. A miss, lost
permission, or blocked reply cannot advance the stream. Only enqueueing a
response releases the returning descriptor. The response FIFO owns its data,
context and ancestry from then on. No row data is stored in the window. A bypass miss stays on the
ordinary classification/replay path.

Run `cache-demand-window` for repeated operand wraparound with concurrent
allocation and release, independent operand and descriptor backpressure,
full-window release and reuse, and simultaneous head retirement, interior-load release,
enqueue, and classification at the removal boundary.
Use `cache-banked-l1d` to check a blocked spill, a store handoff as the last
hit fills the return queue, serial store ACKs with no free data tickets,
and SC/AMO admission with the operand pool or return queue independently full.
The `cache-banked-l1d` fixture holds A and B outstanding while counting C's tag reads, then frees either slot and checks one fresh read and correct slot reuse. It checks
ordered data and contexts under backpressure. It also fills the replay window
behind a held store, recycles interior slots while the reply sink is stalled,
and checks that younger loads neither pass an older load nor read a same-line
store's old bytes.
For stores it also snoops B
before mutation, invalidates it, and checks masked writes after reacquisition.
The two-dirty-victim case retries B, grants it first, and checks
B-first installation with ordered responses and bytes. It probes A before A’s
grant in one run and grants A while B's first data packet is stalled in another.
The buffered-load case withholds both copyback grants through reordered
replacement DAT and CompAck. It probes either the dirty victim or the staged
clean replacement, checks every returned row, and verifies older-first responses.
The early-retry case holds victim DAT while the replacement retries and receives
CompAck; a third miss must wait for publication before reusing that slot.
The victim-tag case stalls a same-set copyback retry above 4 GiB. While DAT
is held, a high-address alias must get a snoop miss and the real victim must
remain protected until release.
