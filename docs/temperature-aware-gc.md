# Temperature-aware GC and wear leveling

## Victim safety and policy

The common active-frontier predicate covers baseline data/GC frontiers,
temperature-specific data/GC frontiers, and translation frontiers. Null lazy
frontiers are safe. Neither GC nor static wear leveling can select an active
frontier, an erased/free block, a block with pending programs, or a block already
being reclaimed. Enabled-mode victims must be full closed blocks. Outstanding
user reads defer movement until they finish; their block and logical-page barriers
remain installed throughout that wait.

GREEDY still maximizes invalid pages, RGA still maximizes invalid pages in a
uniform sample without replacement, and RANDOM variants retain their random
selection and occupancy/invalid-page criteria. FIFO retains the relative order
of skipped entries. A policy that finds no suitable victim returns without
switching to a different policy. RGA samples at most the number of safe blocks,
so it cannot loop forever trying to construct an oversized sample.

The configured GC and urgent-GC thresholds are unchanged. With temperature
placement enabled they are applied to free blocks above the relocation reserve,
as introduced by the block-manager reservation policy. Disabled placement uses
the original raw free-block counts. Static wear leveling chooses a least-erased
safe full block and shares the per-plane GC concurrency bound. It is deferred
while enabled-mode free blocks are at or below the normal-write reserve.

`Hot_block` has no operational readers/writers in this checkout. It remains
independent of the three-class `Temperature`/`Temperature_assigned` metadata.

## Relocation lifecycle

With temperature placement enabled, `Check_gc_required` coalesces pending checks
per plane and schedules a GC-unit event at the current simulation timestamp.
The event uses current free-pool state and all existing victim safety rules.
Checks requested by allocations within that event run in a subsequent same-time
event. This prevents recursive GC/copyback from modifying or evicting CMT entries
while an outer mapping operation is still committing. It adds no modeled delay
and leaves scheduler priorities unchanged. Disabled mode retains synchronous GC
checks. Victim choices and movement totals in enabled mode can change because
GC now observes committed mapping state. The GC base has a virtual destructor
so deletion through the device's base pointer also releases deferred-check state.

GC, static wear leveling, and victims deferred behind outstanding reads share
one setup path. The erase transaction is created before installing barriers.
Movement is submitted once, and every relocation write has a `RelatedErase`
dependency registered before it can be scheduled. Erase remains blocked until
all writes finish. GC and wear-leveling execution/movement counters are tracked
according to the erase transaction's origin, including deferred victims.

Normal relocation reads the source, recovers its logical page, reserves a
destination, and programs it. User data goes through the current temperature's
GC frontier. Translation pages use translation allocation. The translation
allocation receives its actual GC flag. Destination program counts are balanced
on completion for both baseline and temperature-aware placement. Barriers are
released on completed programs, and erased blocks return through the existing
wear-aware free-block ordering.

Copyback uses the same mapping allocation, but obtains the logical page through
the existing simulated metadata lookup before submission. The write transaction
keeps its source address separately from its allocated destination. The PHY
issues the internal read at the source, verifies the returned logical-page
metadata, then changes the command address to the destination for its program.
Both addresses must be in the same channel, chip, die, and plane. Multiplane
batching requires matching source and destination page offsets and cannot mix
copyback with ordinary programs. Die-interleaved and channel-waiting copyback
commands retain this two-phase sequence.

Copyback allocates at submission; normal relocation allocates after its read.
Both query current temperature at their actual allocation point. All relocation
transactions retain source `GC_WL`; neither path invokes the host-write observer
or changes classifier history. Mapping relocation is never temperature-classified.

## Capacity assumptions and limits of the reserve

For a plane, let `S` be its configured stream count, `T` the existing GC trigger
threshold in blocks, and `K` the maximum simultaneous GC/WL victims. Existing GC
initialization ensures `T >= K`. The block manager uses the conservative margin
`R = T + 4*S + 1` free blocks. Opening a normal data frontier requires more than
`R` free blocks; writing into an existing frontier consumes no additional free
block and remains possible. Relocation may draw from the reserve. Geometry
validation requires at least `R + 7*S + 1` blocks per plane to allow the six data
frontier types, translation frontiers, reserve, and a closed block to coexist.

That block-count margin alone is insufficient. Enabled construction also requires
`L < (B - R - 7*S)*P` in every assigned plane, where B and P are blocks/plane and
pages/block and L conservatively bounds all live pages in the **full advertised
logical space**, including translation pages. At reserve pressure, at least
`B-R-7*S` blocks are closed. If their capacity exceeds all possible live pages,
not all those blocks can be entirely valid: invalid space cannot be confined
solely to active frontiers. A uniform check rejects insufficient headroom before
NAND construction; a second check sums per-stream, per-plane bounds after logical
partitioning and before mapping construction. This also catches asymmetric shared
assignments. Resource IDs must be unique and within geometry. Device and mapping
rounding are included conservatively. This can reject a small geometry even if a
particular short workload would occupy only a fraction of its logical space.
Increase overprovisioning, increase blocks/plane, or reduce streams; the policy
does not silently reduce advertised capacity or change workload occupancy.

At most `K` full source blocks contribute `K*pages_per_block` live pages per
concurrent batch. Splitting these pages across up to `3*S` data classes and `S`
translation streams requires additional destination-block rounding/headroom.
The `4*S` term conservatively accounts for these destinations and translation
frontier replacement. GC and static WL must share the concurrency limit, and
relocation must remain in the source plane, as the implementation enforces.

The concurrency ceiling is supplemented by per-victim capacity admission.
Before a live victim is registered, U includes its live pages plus unallocated
movement writes from existing victims and live pages of victims waiting on reads.
Already allocated destinations need no additional free blocks. Require
`free_blocks >= ceil(U/P) + 4*S + 1`, allowing rounding across temperature and
translation frontiers and one headroom block. Entirely invalid victims need no
destination and may reclaim space directly. The guard applies to both GC and WL;
it can reduce actual concurrency below the existing maximum without changing
urgent thresholds or scheduler priorities.

A progress guarantee additionally assumes a reclaimable full victim acceptable
to the selected policy, eventual completion of outstanding flash commands, and
enough destination capacity for both relocation and concurrent mapping writes.
Initial/live occupancy and partially filled frontiers must leave that headroom.
RANDOM_PP can legitimately find no victim meeting its configured invalid-page
threshold. When normal writes are blocked at the reserve, no erase is in progress,
and the plane has capacity waits, candidate sampling excludes zero-reclaim blocks
and still respects RANDOM_PP's threshold. This prevents an unlucky zero-reclaim
sample from stranding a useful victim. Normal policy behavior is otherwise
unchanged; no fallback to a different victim policy overrides its threshold.

The full-logical-space check addresses frontier-pinned data occupancy, but these
checks are not a universal proof of progress for unbounded mapping writebacks:
translation allocation still uses its existing shared free-block pool. The
reserve must cover those writes as well. Exhausted data relocation capacity
returns false and retains the transaction in the plane's capacity wait set,
before invalidating its old page. Its erase dependency and barriers remain
active. An erase completion retries retained relocations before normal traffic.
Without an erase that can finish independently, this wait alone cannot guarantee
progress. General mapping-write backpressure and workload-specific reserve
sizing remain separate concerns. Standalone completion reporting now fails runs
that end with known outstanding host work, capacity waits, programs or erases;
an empty event queue alone is not success. Both active schedulers now dispatch
ready mapping writes, including their merge-read dependencies. Pending mapping
programs still fail completion checks rather than being reported as completed.

## Wear leveling and bounded progress diagnosis

Device construction forwards the configured dynamic/static WL flags, static WL
threshold and random seed in their declared order. This also corrects disabled
placement runs: their frontier allocation remains unchanged, but previously
ignored WL settings and random seeds now take effect.

Static WL chooses a safe full victim only if its own erase count is below the
plane maximum and its gap meets the configured threshold. A low-wear block pinned
as a frontier or otherwise unavailable cannot make WL repeatedly erase already
balanced full blocks. With no new GC raising the maximum, a completed WL erase
raises a selected block toward that maximum without exceeding it. Threshold zero
still requires a strictly less-worn victim. WL shares GC's relocation admission
and concurrency limits.

The standalone event-progress guard described in
[reporting](temperature-aware-reporting.md#standalone-completion-status) bounds
callbacks without useful progress while known work is pending. It also interrupts
same-time callbacks that repeatedly append more events. This is an adjustable
resource limit: it does not prove deadlock or interrupt a callback that never
returns. The guard itself does not establish a flushed endpoint; the separate
[measurement protocol](temperature-aware-endpoint.md) flushes data and mapping
caches and checks storage quiescence. New static WL is suppressed only during
that final drain; existing operations and necessary GC continue.
