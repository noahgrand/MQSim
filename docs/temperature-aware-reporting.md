# Temperature placement XML reporting

The existing SSD results report now appends a sibling
`<device-prefix.FTL.Temperature_Placement>` after the legacy FTL element. Existing
FTL attributes remain available. Their GC/WL movement averages now return zero
with a corresponding `_Valid="false"` attribute when no execution exists.
No configuration file changes are required.

## Policy and scope

`Policy` records all four temperature settings, including the configured window
and thresholds when placement is disabled. `Overall` and repeated `Stream`
elements contain runtime counters and endpoint gauges; `Stream_ID` identifies
each stream. History uses a separate FIFO per stream: repeated writes across
requests count repeatedly, while repeated LPAs inside one request count once.

Programs, victims, frontiers and placement distributions have separate COLD,
WARM, HOT and UNCLASSIFIED buckets. UNCLASSIFIED represents baseline blocks with
no temperature label. Mapping programs, victims and frontiers remain separate.
Temperature distributions describe successful policy placement decisions.
They do not measure classifier accuracy; accuracy requires an independent
reference based on future writes.

## Ratios and raw values

Each ratio element carries `Numerator`, `Denominator`, `Value` and `Valid`
attributes. A zero denominator yields `Value="0"` and `Valid="false"`; consumers
must use `Valid` to distinguish an undefined ratio from a measured zero. Values
use locale-independent decimal formatting with 17 significant digits.

| Ratio | Numerator | Denominator |
| --- | --- | --- |
| Total WAF | Completed user/cache data bytes plus GC/WL data bytes plus all mapping bytes | Original host write arrival bytes |
| Data-only WAF | Completed user/cache data bytes plus GC/WL data bytes | Original host write arrival bytes |
| GC copied pages per execution | Existing scheduled GC live-page movement count, including mapping | Existing GC movement execution count |
| GC copied pages per reclaimed invalid page | The same GC movement count | Original invalid pages recovered by completed GC erases, including mapping |
| User placement distribution | Successful user/cache data allocations in this temperature bucket | Successful user/cache data allocations across all buckets |
| Relocation placement distribution | Successful GC/WL data allocations in this temperature bucket | Successful GC/WL data allocations across all buckets |

`Relocation_Mapping_Programs_Subset` is already included in `All_Mapping_Programs`:
do not add it again. Full configured NAND data-page capacity is charged for each
completed page program, including partial logical writes and every participating
multiplane/copyback page. OOB capacity is excluded. Placements count allocations;
programs count completed physical execution. Preconditioning contributes neither.
Synthesized first-read initializations have a separate count.

GC/WL victim records expose selected blocks, valid and invalid pages at selection,
completed erases, net reclaimed invalid pages, and gross erased source pages.
The net metric excludes live pages invalidated as a consequence of relocation.
GC copies count scheduled movements and executions count movement setup, while
reclaimed pages count completed erases. Finite endpoints can therefore contain
different populations in these ratios. A ratio is mathematically defined when
its denominator is positive; `Valid` does not certify a drained endpoint.
WL movement/execution totals are also exported separately and never enter the
GC-only ratios. Per-stream legacy movement counters have an explicit availability
field; unsupported legacy array indices produce invalid ratios rather than an
out-of-bounds access.

## Space cost and endpoint state

Frontier snapshots expose open block counts and unused pages overall, by stream,
by data temperature and user/relocation path, and for translation frontiers.
Unused capacity bytes multiply all unused frontier pages by configured page data
capacity. Empty reserved blocks count as open; committed slots awaiting a program
do not count as unused. Overall snapshots include any legacy spare stream slots
actually reserved by the block manager, even when no active stream report uses
them. These are current gauges, not cumulative allocations or exact overhead
relative to a hypothetical baseline run.

Classifier occupancy distinguishes FIFO observations from distinct tracked page
keys. Both are zero when disabled. They expose history size, not an estimate of
implementation memory bytes.

`Known_Pending_Physical_Work` is a read-only block-manager snapshot. It reports
allocated data and mapping program pages not yet completed, including queued or
in-flight allocated work, registered GC/WL erase blocks not yet completed, and
`Deferred_Data_Allocation_Transactions` sampled from the page mapper's capacity
wait sets (overall and per stream).
Program and erase counts can describe related operations and must not be summed
into a single request count. This snapshot does not cover dirty data remaining
in the cache, other mapping/barrier waits, host submissions/DMA, or
all outstanding reads and dependencies. `Snapshot_Available` distinguishes a
missing block manager from an observed zero.

`Measurement_Semantics/Drain_Verified` reflects the standalone endpoint protocol.
The default `--measurement-endpoint drained` flushes data and mapping caches after
finite host work completes, then verifies storage quiescence. Explicit `snapshot`
mode does not flush and remains unverified. Host volume is still measured at
original arrival and physical volume at NAND program completion. Buffered or
in-flight writes can understate snapshot WAF. Zero values in the narrow physical
snapshot alone do not certify a drain. The richer `Measurement_Endpoint` element
exposes initial/final cache, mapping, scheduler and physical state, flush
submissions, drain times and completed bytes during drain. See
[endpoint protocol and measurement method](temperature-aware-endpoint.md).

## Standalone completion status

The results root now includes `Simulation_Completion`. `Known_Work_Completed`
requires finished host generation, equal generated/serviced request counts for
every flow, zero deferred data allocations, zero allocated pending programs and
registered erases, no pending reads/scheduler/cache transfers/mapping waits,
no explicit or progress-guard stop, and verified flushing when drained mode is
selected. Remaining non-storage timer events are allowed only when the engine
stopped at a verified endpoint. The record
exports each condition and the raw outstanding counts. Request-count generators
must reach their configured count; time-based generators must reach their stop
condition. Trace generators use their loaded request target.

Standalone exit status 0 means those known completion checks passed. Status 2
means known incomplete work: a partial XML report is written with
`Known_Work_Completed=false`, and the console identifies outstanding work. Status
1 reports configuration or runtime exceptions. Cache waiting queues borrow
host-owned requests, so incomplete-run teardown does not delete them twice.

In snapshot mode, `Known_Work_Completed=true` can coexist with dirty data/CMT
entries; require `Drain_Verified=true` for a drained comparison. Verification
describes modeled storage quiescence, not power-loss behavior or payload checking.

The standalone executable also supports a callback budget:

```text
MQSim -i config.xml -w workload.xml --no-progress-event-limit N
```

`N` is a strictly parsed unsigned 64-bit decimal integer; zero disables the guard.
Drained mode or enabled temperature placement defaults to
`max(10000000, physical_pages*1024)`; disabled placement in snapshot mode defaults
to zero. An explicit argument overrides either default. The guard samples after
each non-ignored event callback. Its progress
token sums serviced host requests, completed user/cache data programs, and net
invalid pages reclaimed by completed GC erases (data and mapping). Relocation
programs, WL erases and arbitrary events do not themselves reset the budget.
During drain, completed non-relocation mapping programs also count as progress
so real mapping flush work is recognized. Mapping relocation programs remain
excluded: repeated background movement must not conceal stalled useful work.

The budget advances only while at least one generated host request, allocated
program, registered GC/WL erase or deferred data allocation remains outstanding.
Idle timer callbacks without this known work reset it. A token change also resets
it. Reaching the limit stops execution, including same-time event chains, retains
unconsumed events for reporting, emits partial XML and returns status 2.
`Simulation_Completion` exports `No_Progress_Detected`, `No_Progress_Event_Limit`
and `Events_Without_Progress`; `Explicitly_Stopped` excludes guard stops and
verified endpoint completion.

This is a configurable resource bound, not proof of deadlock: unusually long
legitimate work may require a higher limit. It cannot interrupt a callback that
never returns, diagnose idle loops without tracked outstanding work, or detect
unallocated dirty cache data by itself. The endpoint's richer snapshot and flush
protocol address dirty state separately; interrupted or stranded drains remain
unverified. Embedded engine callers can
install their own progress sampler through `Set_progress_watchdog`; the default
policy above belongs to the standalone executable.
