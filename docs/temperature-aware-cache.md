# Cache correctness and temperature placement

The common host-arrival observer runs before either cache changes a request.
Cache retries, eager destaging, dirty eviction, read fills and PHY completions do
not observe additional host writes. Physical user-data allocation queries current
history with the writeback's stream and LPA; a cache slot carries no temperature.

## Ownership and stream isolation

`Data_Cache_Slot_Type::Stream_id` records the stream supplied at insertion for both
read and write data. Cache lookup keys already combine stream and LPA. Slot
updates retain that ownership, and eviction returns it with the data, sector
bitmap and timestamp. Both cache managers construct dirty eviction writebacks
using the evicted stream, including evictions triggered by a read fill. These
internal eviction writes use source CACHE and have no host request attached.
This prevents a shared cache from writing another stream's LPA or querying the
wrong classifier partition. Equal-partition caching uses the same interface.

The existing cache admission/destaging sets (`bloom_filter`) are separate from
the temperature classifier. SIMPLE now indexes these sets by stream rather than
sharing stream zero's LPA history. Both managers clear all sets at their shared
reset milestone. Their timing and eager-destaging policy remain cache behavior;
they do not define placement temperature or populate classifier history.

The host interface owns user requests. Cache waiting queues and DRAM transfers
borrow pointers to them. Cache destruction clears waiting queues without deleting
their requests, allowing the host owner to release incomplete work once. Original
transactions absorbed entirely by the cache are deleted locally; transactions
dispatched to flash retain the existing PHY completion ownership.

## Backpressure, read fills and partial writes

SIMPLE retries queued requests until the queue empties or backend backpressure
requires a later completion. Processing a single queued request could leave
other requests stranded when that request was buffered without scheduling a new
flash write. The corrected loop preserves stream rotation and counts the sectors
of every scheduled destage against backend pressure.

`Data_Cache_Flash::Update_data` defaults to marking an update dirty. Read fills
pass `mark_dirty=false`, preserving CLEAN, pending-writeback or already-dirty
state while merging sectors and choosing data by the existing timestamp rule.
A clean read fill must not manufacture a dirty eviction or an unrelated physical
program. READ_CACHE write-through requests invalidate older cached data at arrival
and completion. SIMPLE continues to support TURNED_OFF and WRITE_CACHE; the
additional READ_CACHE and WRITE_READ_CACHE modes belong to ADVANCED.

An eager destage snapshots the entire merged slot, including sectors buffered by
earlier writes. The dispatched transaction uses that slot's content, bitmap,
timestamp and resulting transfer size. Counting only the latest incoming write's
sectors could discard older dirty sectors when the slot was removed after
writeback. Host volume and page observations remain based on the original request
before any of these changes. Physical programs still count full NAND pages.

## Validation and remaining endpoint work

Temporary validation outside the repository reproduces the original SIMPLE
254-of-256 completion failure and heap error, then verifies all 256 requests
complete with clean teardown. Sixteen scenarios cover both mechanisms, shared and
partitioned caches, multiple streams, disabled placement, bursts, partial writes,
mixed reads/writes, buffering, and GC with ordinary/copyback relocation.

Debugger traces compare dirty eviction writebacks against their original cache
keys, sector bitmaps and timestamps, check exactly-once request completion and
compare classifier FIFOs/frequencies with an independent history of original
arrivals. Endpoint inspections check page bookkeeping, physical mappings,
accounting and empty cache/mapper/backend wait queues. A targeted partial-sector
trace crosses the legacy filter reset: both caches retain all three written
sectors after the correction. The previous implementation loses the buffered
sector. Forced stops with borrowed requests verify incomplete-run teardown.

A request acknowledged from DRAM need not have reached NAND. The
[measurement endpoint](temperature-aware-endpoint.md) now flushes remaining dirty
data and mapping entries after host work completes, and verifies quiescence.
Snapshot mode still leaves dirty data buffered and unverified. Mapping write
dispatch and tiny-CMT warmup are covered by
[mapping integration](temperature-aware-mapping.md).
