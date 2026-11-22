# Flushed measurement endpoint

Standalone runs default to a drained measurement endpoint:

```text
MQSim -i config.xml -w workload.xml
MQSim -i config.xml -w workload.xml --measurement-endpoint drained
MQSim -i config.xml -w workload.xml --measurement-endpoint snapshot
```

`drained` requires a finite request count, stop time or trace. Every flow must
finish its configured generation and receive every generated request's completion
before flushing begins. No new host arrivals are manufactured or replayed.
`snapshot` retains natural-end reporting without flushing; it never claims a
verified drain. Both options work with `--no-progress-event-limit N`, in either
order. Unknown values and duplicate options are rejected.

## Protocol

1. Finish finite host generation and all host acknowledgements.
2. Suppress initiation of new static wear leveling during measurement drain.
   Existing movement and GC needed to supply flush capacity still complete;
   free-block ordering, reserves and urgent thresholds remain unchanged.
3. Wait for outstanding flash work and dependencies, then submit one dirty data
   cache page. Both SIMPLE and ADVANCED use the existing DRAM eviction-read path,
   stream-correct CACHE writeback and ordinary page mapping/allocation. The full
   cached sector bitmap and timestamp are retained. Backpressure and destination
   reservation/defer rules still apply.
4. After dirty data is gone, submit one dirty mapping page using the ordinary
   merge-read/program path. Dirty entries in that virtual mapping page are copied
   to their owner's GMT and written together. Both CMT sharing modes are covered;
   ideal mapping has no dirty CMT to flush.
5. Recheck after event callbacks. GC relocation may create more dirty mapping
   entries, so flushing continues until both caches are clean and all tracked
   storage work is quiescent.

Serial submission bounds endpoint pressure; this is a measurement protocol, not
a model of a hardware parallel flush command or NVMe FLUSH/FUA/power-loss behavior.
The active scope is page-level mapping with either active scheduler and either
supported data-cache implementation/mode. Unsupported mapper snapshots are marked
unavailable and cannot produce `Drain_Verified=true`.

The engine's completion handler stops at verified storage quiescence. A recurring
non-storage timer need not exhaust its future events: `Events_Remain` can be true
at a verified endpoint, with no storage work pending. This completion is distinct
from an explicit stop or progress-guard stop. Reset discards retained events before
the next scenario. Embedded callers can use the same handler, but must establish
finite host completion before calling `FTL::Advance_measurement_drain`.

## Verification and raw state

The result root's `Simulation_Completion` records `Measurement_Endpoint`,
`Drain_Requested`, `Drain_Verified`, host generation/completion, dirty data/CMT
counts, pending reads/programs/erases, scheduler work and stop diagnostics.
For drained mode, exit status 0 requires a verified drain. Status 2 writes partial
XML for incomplete work, including stranded allocation, explicit interruption or
a progress-guard stop. Status 1 reports invalid configuration or exceptions.

`SSDDevice.FTL.Temperature_Placement/Measurement_Endpoint` additionally exports:

- Drain start/end time in simulator nanoseconds; the end time is meaningful only
  when verified. Start is after all host work completes.
- Data and mapping flush pages submitted. Data flushing first submits a DRAM
  transfer; these counts are distinct from destination allocations and completed
  NAND programs.
- Physical programmed bytes at drain start and the completed byte delta during
  drain. Pending programs at start may contribute to that delta.
- `At_Drain_Start` and `At_Report` snapshots: dirty data pages, cache writeback
  pages, DRAM transfers, cache waiting host requests and backpressure sectors;
  dirty/reserved CMT entries, mapping waits/operations/barriers; registered read
  pages, program pages, erases, capacity waits, scheduler transactions and GC
  checks; snapshot availability and PHY idleness.

Verification requires all those pending counts to be zero, data-cache and mapping
snapshots available, PHY channels/chips idle with no suspended commands, and host generation
and completions finished. Counts describe overlapping stages and dependencies;
do not sum them into a total request count. The narrower existing
`Known_Pending_Physical_Work` elements remain available overall and per stream.

## Measurement semantics

Flushes do not call the host observer, clear history or reset counters. Classifier
FIFOs/frequencies and host bytes/sectors/page observations remain unchanged during
drain. Writebacks still query current temperature at actual physical allocation.
Physical completion counters include flush programs, full NAND page capacity for
partial writes, every participating multiplane/copyback page once, and all mapping
programs. Preconditioning stays excluded.

Use the existing raw WAF numerators/denominators after `Drain_Verified=true`:

```text
Total WAF     = (user/cache data bytes + GC/WL data bytes + mapping bytes) / host bytes
Data-only WAF = (user/cache data bytes + GC/WL data bytes) / host bytes
```

Host acknowledgements from DRAM can precede physical programming. Snapshot WAF
can therefore understate a drained result even when all host requests completed.
Ratios with zero denominators remain invalid regardless of drain state. Repeated
writes can be coalesced in cache, so a verified drain can legitimately have fewer
data programs than original host page-write observations.

For comparisons, keep workload, seeds, cache and device settings consistent,
use the drained endpoint for both policy modes, and require successful exit plus
`Drain_Verified=true` in each report. Host response latency is measured at each
acknowledgement; metrics using final simulator time can include the drain interval.
The exported interval and byte delta make that distinction visible. A verified
endpoint certifies modeled quiescence, not integrated payload correctness,
classifier prediction accuracy, or universal liveness for arbitrary configurations.

Suspension, multiplane-copyback execution and paired drained measurements are
covered in [validation and exploratory results](temperature-aware-validation.md).
