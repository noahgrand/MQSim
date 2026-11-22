# Temperature-aware data placement

This optional policy aims to reduce write amplification and GC copying by
separating user data with different recent update frequencies. Reduction is an
experimental goal, not a guaranteed result. Placement distributions describe
policy decisions, not classifier accuracy; accuracy would require an independent
future-write reference.

## Configuration

Set these fields inside `Device_Parameter_Set` in `ssdconfig.xml`:

| Field | Default | Meaning |
| --- | --- | --- |
| `Temperature_Aware_Placement_Enabled` | `false` | Enable temperature-specific data allocation. |
| `Temperature_History_Window_Size` | `4096` | Maximum retained host page-write observations **per stream**. |
| `Temperature_Warm_Threshold` | `2` | Inclusive lower frequency for WARM pages. |
| `Temperature_Hot_Threshold` | `4` | Inclusive lower frequency for HOT pages. |

Missing fields retain these backward-compatible defaults. The boolean accepts
only `true` or `false`, case-insensitively. Numeric fields require decimal digits
only and must fit an unsigned 64-bit integer; signs, fractions, whitespace, and
overflow are rejected. Require `window_size > 0` and
`2 <= warm_threshold < hot_threshold <= window_size`, even when disabled.
Enabled classifier construction additionally checks representable FIFO storage
and total observation occupancy. Choosing a large representable window still
requires sufficient host memory.

Enabled placement requires `Address_Mapping=PAGE_LEVEL`; HYBRID and other mapping
modes are explicitly rejected by the shared configuration validator during
parsing, serialization, and before device construction. Device construction also
checks stream and geometry restrictions described below. All four selected
settings are serialized in configuration XML and exported in results XML.

## Exact history and classification

One FTL-owned classifier maintains one FIFO of recent LPAs and one frequency map
for each stream. The effective key is `(stream_id, LPA)`. The window is the last
N **page-write observations**, not N requests, N unique pages, or a time interval.
Repeated writes in different requests occupy repeated FIFO positions. Reads and
elapsed time do not age history; new observed writes in that stream do.

At original host write arrival, before any cache processing, every distinct LPA
in the segmented request is observed once, in transaction-list order. Duplicate
LPAs inside that request do not add observations. A request touching several
pages contributes several observations and may evict several old observations;
a request larger than N leaves only its last N distinct page touches in history.
Each observation increments its frequency, expires the oldest entry if needed,
decrements the expired page's frequency, and removes zero-count entries.
Other streams' histories are unaffected.

Queries use the retained frequency after expiration:

| Class | Count `c` |
| --- | --- |
| COLD | Missing key, or `c < warm_threshold` |
| WARM | `warm_threshold <= c < hot_threshold` |
| HOT | `c >= hot_threshold` |

With defaults, counts 0 and 1 are cold, 2 and 3 are warm, and 4 or more are hot.
Queries never insert missing keys, refresh entries, or otherwise extend history.
Cache writebacks, retries, partial-update reads, GC and wear leveling do not
create observations, even when an internal write uses source USERIO.

The history initially is empty. Preconditioned user data is assigned to cold
blocks, with history empty after initialization. Synthesized data for a first
read is explicitly cold and creates no host-write observation. History clearing
is separate from measurement counters; reporting does not reset learned history.

## Allocation and garbage collection

See [cache correctness and stream ownership](temperature-aware-cache.md) for
writeback identity, backpressure, partial writes and cache endpoint semantics.
See [mapping integration](temperature-aware-mapping.md) for finite-CMT scheduling,
translation-page initialization and preconditioning warmup.

Immediately before successful user-data destination allocation, mapping queries
the current temperature using stream and LPA. Host writes and cache writebacks
use that temperature's user frontier; GC/WL data relocation uses that
temperature's relocation frontier. A delayed write can therefore receive a
different class from what it would have received at arrival. Retried allocation
queries again. Transactions and cache slots do not carry a frozen classification.
Already placed pages are not migrated just because their observed class changes.

Each plane has separate user and GC frontiers for each stream and each of the
three temperatures. Blocks come dynamically from the existing shared free-block
pool. Data frontiers are opened lazily, closed when full, and replaced only on
demand. An opened block keeps its temperature until erase, even if later writes
change the temperature of an LPA stored there. Translation writes, translation
GC and mapping initialization retain separate translation frontiers and do not
query user-data history. Channel/chip/die/plane selection and TSU priorities are
unchanged by the temperature routing policy.

All active frontiers are excluded from GC/WL victim selection. Full closed
blocks become eligible under existing safety and victim-policy rules. Normal
read/write relocation and copyback both use the temperature-aware data allocator;
relocations preserve dependencies and do not teach the classifier. Destination
capacity is reserved before old-page invalidation. A failed data reservation
keeps the old mapping valid and enters the existing plane wait/resume path.
Disabled placement retains the baseline data, GC and translation frontier paths
and allocates no classifier history.

## Capacity restrictions and open-block cost

Let S be the device's configured streams (one for SATA), B blocks per plane,
P pages per block, and T the GC trigger in blocks after the existing concurrency
minimum of ten. Enabled admission uses `R = T + 4*S + 1` reserved free blocks and
requires `B >= R + 7*S + 1`. Opening a normal data frontier requires more than R
free blocks; existing frontiers can still accept pages without opening a block.

Construction additionally requires a conservative full-live-page bound
`L < (B-R-7*S)*P` per plane. L includes all advertised logical data and translation
pages, with per-stream placement rounding. The first check runs before NAND
construction; actual shared assignments receive a second per-plane check before
mapping construction. A low working-set percentage does not relax this admission
rule. Some small geometries previously admitted by the block-count check alone
now require more overprovisioning or fewer streams. Existing configurations and
their advertised address space are not silently rewritten.

GC/WL relocation may draw from the reserve. Positive dimensions, supported stream
counts (`1..MAX_SUPPORT_STREAMS`), representable page counts and an integral
positive number of 512-byte sectors per page are required. The aggregate device
page count must fit MQSim's unsigned page counters. GC threshold must be finite
and between zero and one. Enabled preconditioning also checks each initialization
plan against remaining data, translation-replacement and reserve headroom;
unsupported occupancy plans are rejected rather than silently reduced.

Up to six data frontiers per stream per plane replace the baseline two, while
translation frontiers remain separate. This can hold up to four additional open
data blocks per stream per plane, tying up unused page capacity. Lazy opening
makes the actual cost workload-dependent; the XML reports current open blocks
and unused pages/bytes rather than assuming every frontier is open. Reserved
free blocks also restrict normal-write capacity. These are not permanent
temperature partitions of device capacity.

The reserve is an admission margin, not a universal progress guarantee. Progress
assumes suitable reclaimable full victims, eventual command completion, bounded
concurrent relocation, and enough room for concurrent mapping writes. General
translation-write backpressure is not added by this implementation. See
[GC reserve assumptions](temperature-aware-gc.md) and
[preconditioning capacity checks](temperature-aware-preconditioning.md).

## Measurements

Counters are unsigned 64-bit, with overall and useful per-stream totals:

- Original host write requests, sectors, bytes, and distinct page observations.
- Successful user/cache and GC/WL data placements by temperature.
- Completed user/cache data, GC/WL data, and mapping page programs and bytes;
  relocation mapping is explicitly a subset of all mapping programs.
- GC/WL victim valid and invalid pages at selection, completed erases, net
  reclaimed invalid pages, and gross erased source pages, by victim class.
- Existing GC/WL executions and scheduled copied-page movements, reused once.
- Current open-frontier blocks and unused capacity, FIFO observation occupancy,
  distinct tracked pages, and known outstanding allocated programs/erases.

Let H be original host write bytes, U completed user/cache data program bytes,
G completed GC/WL data program bytes, and M all completed mapping program bytes:

```
Total WAF     = (U + G + M) / H
Data-only WAF = (U + G) / H
GC copies per execution = scheduled GC copied pages / GC executions
GC copies per reclaimed page = scheduled GC copied pages / net GC reclaimed invalid pages
```

Each physical page program charges full configured NAND page data capacity,
even for a partial logical write. Each participating multiplane or copyback page
counts exactly once at program completion; reads, allocation, grouping and
suspend/resume add no programs. OOB bytes are not added. Preconditioning is
excluded from runtime host, placement and physical program counts.

Results XML includes raw numerators and denominators with each ratio. A zero
denominator gives value zero and `Valid=false`. Host arrivals, successful
allocations, scheduled GC copying and completed NAND execution are different
events. A finite run with buffered or in-flight writes can understate WAF.
Known pending physical work excludes dirty cached data, unallocated work and
host-side queues. The richer measurement-endpoint snapshot exposes cache,
mapping, scheduler and physical state. Standalone runs default to flushing and
draining; require `Drain_Verified=true` for drained WAF comparisons.
See [raw counter semantics](temperature-aware-accounting.md) and
[XML schema and endpoint limitations](temperature-aware-reporting.md).

## Implementation scope and build integration

This first implementation covers the standalone classifier, firmware observation,
common cache arrival hook, page-level mapping, temperature-specific user/GC block
allocation, normal and copyback GC/WL relocation, cold preconditioning, runtime
accounting and XML reporting. The common hook serves both existing cache
implementations. The [standalone measurement endpoint](temperature-aware-endpoint.md)
adds finite-workload data/mapping flush and drain. The implementation does not
include hybrid mapping support, a temperature scheduler, predictive accuracy
evaluation or production performance guarantees. An exploratory paired comparison
and the correction-validation evidence are in
[validation and benchmark results](temperature-aware-validation.md). Those runs
show hot/cold improvement and a uniform-write regression; the feature remains
disabled by default.

Classifier metadata consumes **host simulator memory**: the FIFO and frequency
maps are C++ structures, with up to N retained observations per stream. This first
implementation does not model additional SSD DRAM access latency for classifier
operations and does not subtract classifier storage from configured data-cache
capacity. History occupancy is reported, but not exact container memory usage.

`Data_Temperature.h` and `Data_Temperature_Classifier.h/.cpp` are registered in
`MQSim.vcxproj` and its existing `ssd` filter. The Makefile already discovers
`src/ssd/*.cpp` through its source-directory wildcard and requires no change.
The classifier is C++11-compatible and independent of the simulator event engine.
