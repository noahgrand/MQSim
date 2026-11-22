# Temperature-Aware Data Placement in MQSim

Final project report · 18 November 2026

## Abstract

This project extends MQSim with optional data placement based on recent update
frequency. A per-stream sliding-window classifier labels logical pages as cold,
warm, or hot. Page-level address mapping queries the current label at destination
allocation and routes user writes and garbage-collection relocations to separate
temperature-specific block frontiers. The implementation includes cache and
mapping integration, capacity admission, cold preconditioning, runtime accounting,
XML reporting, and a flushed measurement endpoint.

An exploratory evaluation compares enabled and disabled placement using uniform
and hot/cold synthetic writes, with three workload seeds and verified drained
endpoints. For hot/cold traffic, mean total write amplification falls from 1.4315
to 1.2743, an 11.0% reduction, and GC copying falls by 36.4%. For uniform traffic,
write amplification rises from 1.6649 to 2.0016, a 20.2% increase. The policy is
implemented and validated within the supported scope, but its performance benefit
depends on the workload. It remains disabled by default.

## 1. Problem and objectives

NAND updates require a new physical destination. The previous page becomes
invalid, but its space is recovered only when its block is erased. Before erasing
a victim block, garbage collection (GC) copies its remaining valid pages. These
additional programs increase write amplification and consume device service time.

When frequently updated pages share blocks with infrequently updated pages, a
victim can contain substantial live data even after many updates. Separating
pages by update frequency aims to produce blocks whose pages become invalid at
similar rates, reducing live-page copying. Recent frequency is a heuristic:
workloads can change, and separation also consumes additional open-block space.

The project has four objectives:

1. Classify hot, warm, and cold pages from recent host-write history.
2. Maintain separate physical blocks for these classes.
3. Route allocation and relocation through the appropriate temperature pools.
4. Measure placement decisions, physical write amplification, GC work, and space
   overhead using an explicit measurement endpoint.

The evaluation asks whether this particular fixed-window policy reduces physical
programming and GC copying. It does not assume that separation always helps.

## 2. Design

### 2.1 Exact recent-write classifier

One FTL-owned `Data_Temperature_Classifier` serves each device. Each stream has its
own FIFO of recent logical page addresses (LPAs) and frequency map. The effective
key is `(stream_id, LPA)`, preventing writes from different streams from sharing
history.

The default window retains the last 4096 **host page-write observations per
stream**. It is not a time window or a window of unique pages or host requests.
Each distinct page touched by a newly arrived host write contributes one
observation, in the original transaction-list order. Duplicate LPAs within that
request are counted once; the same page in later requests contributes again.
Reads and elapsed time do not expire history.

Each observation appends its LPA and increments its count. If occupancy exceeds
the window, the oldest observation expires, its count decreases, and a zero-count
entry is removed. Classification uses the retained count after expiration:

| Class | Frequency with defaults | General boundary |
| --- | --- | --- |
| COLD | 0–1 | Missing page or count < warm threshold |
| WARM | 2–3 | Warm threshold <= count < hot threshold |
| HOT | 4 or more | Count >= hot threshold |

For example, four separate writes to page A make it hot if all four observations
remain in its stream's window. A read of A neither refreshes nor ages that entry.
After enough other writes expire A's observations, its class decreases and
eventually returns to cold. Queries use map lookup without inserting entries or
extending their lifetime.

FIFO updates and hash-map operations take expected constant time per observation
or query. Retained observations and distinct frequency entries are each bounded
by N per stream, giving O(streams × N) classifier storage. Original-request
deduplication also uses temporary space proportional to that request's page count.

### 2.2 Host arrival and allocation are separate events

The common `Data_Cache_Manager_Base` arrival handler calls the firmware's
observation hook before `process_new_user_request`. At this point, the original
request has been segmented into page transactions, and the cache has not removed,
merged, buffered, or dispatched them.

Cache writebacks, retries, update reads, GC, and wear leveling do not create new
observations. Transaction source alone cannot identify an original host arrival,
because internal writebacks can reuse `USERIO`.

Page mapping queries temperature immediately before destination allocation.
Consequently, a buffered write can receive a different class from its class at
arrival, and a retry queries history again. Transactions and cache slots do not
carry frozen temperature fields. Already placed data is not migrated merely
because its current classification changes.

### 2.3 Physical block separation

Each plane maintains separate user-data and GC/WL frontiers for every stream and
temperature. Host-originated writes and cache writebacks use user frontiers;
user-data relocation uses GC frontiers. Translation pages retain their existing
translation frontiers and never query user-data temperature.

Blocks are obtained dynamically from the shared free-block pool. A data frontier
opens lazily, closes when full, and receives a replacement only when needed.
Each opened block retains its assigned temperature until erase. This is dynamic
block separation rather than a fixed partition of device capacity.

Temperature routing preserves channel/chip/die/plane selection and adds no
temperature-based scheduler priority. When disabled, allocation follows the
baseline frontier paths and no classifier history is allocated. Both comparison
modes include the shared correctness fixes described below.

### 2.4 Capacity, GC, and initialization

Destination capacity is reserved before invalidating an old data page or updating
its mapping. A failed reservation leaves the old mapping valid and defers the
transaction through the existing plane waiting/resume mechanism. GC/WL admission
accounts for outstanding relocation destinations before accepting another live
victim. All active data, relocation, and translation frontiers are excluded from
victim selection; full closed blocks become eligible under the safety rules.

Normal relocation and copyback both use the temperature-aware data allocator.
Mapping relocation stays on translation allocation. Read/program/erase
dependencies, barriers, and program bookkeeping remain explicit. Enabled GC
checks are deferred to a coalesced event at the current timestamp so they observe
committed mapping state instead of recursively modifying an unfinished update.

Let S be streams, B blocks per plane, P pages per block, and T the GC trigger in
blocks after its concurrency minimum. Enabled admission reserves
`R = T + 4*S + 1` blocks and requires `B >= R + 7*S + 1`. It additionally requires
the conservative full-live data-plus-mapping bound L to satisfy
`L < (B-R-7*S)*P`. Resource assignments and preconditioning plans receive further
capacity checks. Unsupported layouts fail explicitly rather than reducing
advertised occupancy or drawing from an empty pool.

These checks provide headroom, not a universal progress proof. Progress still
requires suitable reclaimable victims and eventual command completion. General
translation-write backpressure is outside this implementation. A progress guard
and incomplete-run reporting expose stalls instead of reporting successful
completion.

Preconditioned user data begins in cold blocks, and classifier history remains
empty. Mapping initialization is separate. Synthesized first-read data is also
cold and creates no host-write observation. Initialization contributes no runtime
host-write or physical-program volume.

## 3. Implementation and configuration

| Area | Main files and responsibility |
| --- | --- |
| Shared type and classifier | `Data_Temperature.h`, `Data_Temperature_Classifier.h/.cpp`: checked three-class indexing and independent per-stream history. |
| Configuration and construction | `Device_Parameter_Set.h/.cpp`, `SSD_Device.cpp`: defaults, strict parsing, serialization, validation, and ownership wiring. |
| Firmware and arrival | `NVM_Firmware.h/.cpp`, `FTL.h/.cpp`, `Data_Cache_Manager_Base.cpp`: observation hook, device-owned classifier, queries, accounting, and drain orchestration. |
| Cache and mapping | `Data_Cache_Flash`, both cache managers, `Address_Mapping_Unit_Page_Level`: stream-correct writebacks, current-temperature allocation, mapping dependencies, and flushing. |
| Allocation and relocation | `Flash_Block_Manager*`, `GC_and_WL_Unit*`: frontiers, labels, reserves, victim safety, and normal/copyback relocation. |
| Execution and completion | `TSU_Base`, both active schedulers, `NVM_PHY_ONFI_NVDDR2`, `Stats`, simulator engine and standalone entry point: readiness, suspension, completed-program accounting, and endpoint verification. |

The four settings appear under `Device_Parameter_Set`:

```xml
<Temperature_Aware_Placement_Enabled>false</Temperature_Aware_Placement_Enabled>
<Temperature_History_Window_Size>4096</Temperature_History_Window_Size>
<Temperature_Warm_Threshold>2</Temperature_Warm_Threshold>
<Temperature_Hot_Threshold>4</Temperature_Hot_Threshold>
```

Missing fields restore these defaults. Booleans accept only case-insensitive
`true` or `false`. Numeric values must contain unsigned decimal digits, fit 64
bits, and satisfy `2 <= warm < hot <= window`, including when disabled. Enabled
construction checks stream, storage, geometry, and capacity limits. Enabled
placement rejects mapping modes other than `PAGE_LEVEL`.

The classifier uses C++11 and has no event-engine dependency. Its source and
headers are registered in the Visual Studio project and filters. The Makefile
already discovers the new source through its wildcard. The verified build used
GNU C++11 across all 62 source files; a Visual Studio build has not been verified.

Correctness work was necessary beyond adding frontiers: shared mapping-cache
ownership, cache eviction stream identity, partial-sector writeback, dirty mapping
dispatch, reservation races, and suspension bookkeeping were corrected. Reads
also wait for a pending destination program to finish. These fixes support a valid
comparison and are not temperature-based scheduling optimizations.

## 4. Measurement method

### 4.1 Counters and formulas

Host sectors and bytes are recorded once at original arrival. Placement counts
are recorded at successful destination allocation. Physical counters are recorded
separately at NAND program completion, before completion callbacks can change
block metadata. All new counters use unsigned 64-bit values.

Every completed program charges the full configured NAND page data capacity,
including partial logical writes. Multiplane operations count every participating
page once. Copyback counts only its program phase; reads, allocation, command
grouping, and suspend/resume do not add programs. Spare/OOB bytes are excluded.

For original host-write bytes H, completed user/cache data bytes U, completed
GC/WL data bytes G, and all completed mapping bytes M:

```text
Total WAF     = (U + G + M) / H
Data-only WAF = (U + G) / H
```

Mapping relocation is a subset of M and is not added again. Reports also expose
GC copied pages per execution and per net reclaimed invalid page. Existing GC
movement counters count scheduled copies, including mapping copies; they are
distinct from completed programs. Victim statistics distinguish valid/invalid
pages at selection, net reclaimed invalid pages, and gross source pages erased.
Ratios include raw numerators and denominators; zero denominators produce
`Valid=false`.

Placement distributions describe the policy's decisions, not classifier accuracy.
Measuring accuracy would require independent future-write labels.

### 4.2 Verified drained endpoint

Host acknowledgement can precede programming because of buffering. Stopping
after host completion alone can understate physical writes. Standalone execution
therefore defaults to this finite-workload endpoint:

1. Finish generation and receive every host completion.
2. Stop initiating new static wear leveling; finish existing movement and GC
   required for capacity.
3. Flush dirty data through normal DRAM/cache-writeback and allocation paths.
4. Flush dirty mapping entries through normal merge-read/program dependencies.
5. Verify clean caches, empty waits/reservations/barriers, no outstanding
   reads/programs/erases or scheduler/GC-check work, and idle PHY state.

Flushing creates no host observations and does not reset learned history. GC can
dirty mapping entries during drain, so verification repeats until storage work
is quiescent. Initial/final pending snapshots and drain byte deltas are exported.
Incomplete runs return a nonzero status and cannot claim `Drain_Verified=true`.
Explicit snapshot mode remains available but does not verify a drain.

This is a measurement protocol, not a model of NVMe FLUSH/FUA or power-loss
durability. Host response time is measured at acknowledgement; metrics based on
the final simulation time can include draining.

## 5. Validation

Validation covered the implementation and interactions with existing firmware:

| Check | Evidence |
| --- | --- |
| Classifier | 100,000 observations checked against an independent FIFO/frequency reference, including expiration, boundaries, stream isolation, missing queries, reset, and invalid inputs. |
| Configuration | 12 default/strict-parsing cases, rejection of unsupported mapping, and nondefault XML round trips including a window above the 32-bit range. |
| Mapping, cache, and capacity | 55 endpoint/mapping/capacity scenarios, including expected rejection and incomplete outcomes; shared/partitioned caches, partial writes, tiny mapping caches, both active schedulers, and all six GC policies. |
| Suspension and copyback | Ten suspension scenarios across both schedulers and four suspension modes, including multidie/multiplane copyback. |
| Deep state inspection | Four inspections compared physical metadata with mappings, checked page counts, empty wait/barrier state, balanced suspension/resumption, and program accounting against chip counters. |

In one multidie inspection, 13,241 suspends matched 13,241 resumes, with 48,605
completed page programs and 319 actual multiplane copyback program commands.
A targeted read trace confirmed that pending destinations were blocked until
their programs completed. Final auditing reran the classifier, configuration, and
endpoint/mapping/capacity checks and independently reconciled the 12 benchmark
reports' WAF arithmetic, stream sums, placement counts, and completed programs.

These checks support correctness in the exercised scope; they do not prove every
possible workload, geometry, or full payload value.

## 6. Experimental setup

The experiment uses paired enabled/disabled runs of the same corrected simulator.
Within each pair, workload XML is identical and configuration differs only in the
placement flag. Closed-loop service changes can still alter arrival timestamps.

| Parameter | Selected value |
| --- | --- |
| Host and scheduler | NVMe; OUT_OF_ORDER |
| Geometry | One channel/chip/die/plane; 256 blocks; 32 pages/block; 4096-byte pages |
| NAND interface and technology | NVDDR2; MLC |
| Overprovisioning | 35% |
| Mapping | Non-ideal PAGE_LEVEL; 65,536-byte CMT, fitting this logical mapping table |
| GC and wear leveling | GREEDY; dynamic WL on; static WL off; ordinary relocation |
| Data cache and suspension | Data caching off; command suspension off |
| Workload size | 131,072 aligned full-page writes; 512 MiB host bytes per run |
| Access pattern | Uniform random, or hot/cold with approximately 90% of writes targeting 10% of addresses; 100% working set |
| Queueing | Closed-loop depth 16; fetch size 16 |
| Initialization | Empty user-data startup; no preconditioning |
| Classifier | N=4096; warm=2; hot=4 |
| Seeds | Workload seeds 11, 29, 53; fixed device seed 432 |
| Endpoint | All 12 runs exited successfully with a verified drain |

Results below are arithmetic means over three seeds. Percentage changes compare
the enabled mean with the disabled mean. Additional mixed-read, cache, small-CMT,
WL, and suspension scenarios are correctness evidence, not performance results
for this benchmark.

## 7. Results

### 7.1 Write amplification and GC work

| Workload | Total WAF disabled | Enabled | Change | Mean GC copied pages disabled | Enabled | Change |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Uniform | 1.6649 | 2.0016 | +20.2% | 87,146 | 131,276 | +50.6% |
| Hot/cold | 1.4315 | 1.2743 | -11.0% | 56,556 | 35,952 | -36.4% |

For hot/cold traffic, separation reduces both physical programming and copying.
Mean GC executions fall from 5,621.7 to 4,999.0. Aggregate copied pages per GC
execution fall from 10.06 to 7.19. For uniform traffic, mean executions rise from
6,577.7 to 7,976.7 and copies per execution rise from 13.25 to 16.46. These copy
ratios divide the summed copies by summed executions across the three runs.

All runs program four runtime mapping pages. Their contribution to total WAF is
`4/131072`, approximately 0.0000305; data-only WAF is lower by that amount.
Thus the observed WAF difference is overwhelmingly data-relocation traffic in
this CMT-fitting experiment. This does not imply mapping traffic is negligible
when the mapping cache is smaller.

The direction of change is consistent across the three tested seeds:

| Workload | Seed | WAF disabled | WAF enabled |
| --- | ---: | ---: | ---: |
| Uniform | 11 | 1.666397 | 1.999649 |
| Uniform | 29 | 1.667000 | 2.003006 |
| Uniform | 53 | 1.661308 | 2.002098 |
| Hot/cold | 11 | 1.441147 | 1.281517 |
| Hot/cold | 29 | 1.423523 | 1.265099 |
| Hot/cold | 53 | 1.429878 | 1.276352 |

### 7.2 Response time and space cost

| Workload | Mean response disabled / enabled (ms) | Final open blocks disabled / enabled | Final unused frontier pages disabled / enabled |
| --- | ---: | ---: | ---: |
| Uniform | 24.343 / 29.572 | 3.00 / 7.00 | 67.33 / 97.67 |
| Hot/cold | 20.724 / 18.296 | 3.00 / 6.67 | 65.67 / 125.33 |

Modeled response times follow the direction of GC work in these runs. The space
gauges include translation frontiers and are final snapshots, not peak overhead
or all reserved capacity. Each unused page represents 4096 bytes. Enabled history
occupancy reaches 4096 observations; disabled occupancy is zero.

In general, six temperature-specific data frontiers replace two baseline data
frontiers per stream per plane, allowing up to four additional open data blocks.
Their unused capacity and the normal-write reserve are costs of separation.
Classifier containers consume host simulator memory; this implementation neither
models extra SSD DRAM access latency nor subtracts their memory from configured
data-cache capacity. Exact container memory consumption is not measured.

## 8. Discussion and limitations

The hot/cold results are consistent with the intended mechanism: grouping data
with different update frequencies can reduce live-page copying. The uniform
regression shows that the fixed-window policy cannot be treated as a general
improvement. Random recent-frequency differences, extra frontiers, reserve costs,
and changed GC timing are possible contributors, but this experiment does not
isolate their individual effects. No thresholds or workloads were retuned after
observing the results.

The evaluation starts empty, uses a small geometry, disables the data cache, and
fits the logical table in CMT. It is a finite-run exploratory comparison rather
than a demonstrated steady-state result. Three seeds do not establish broad
statistical confidence or application representativeness. Small-CMT performance,
larger geometries, phase-changing traces, and threshold/window sensitivity remain
unmeasured here. Debug executable wall time is not SSD performance.

Supported placement is page-level mapping with the two active schedulers and
supported SIMPLE/ADVANCED cache modes. Hybrid mapping, FLIN, predictive accuracy
evaluation, power-loss semantics, and integrated full-payload verification are
outside scope. Capacity admission can reject small or heavily occupied layouts;
it does not silently weaken reserves to run them.

An adaptive bypass for uniform traffic or a sensitivity study would be reasonable
future work, but either extends the accepted policy. Neither is required to
describe the measured outcome of this implementation.

## 9. Conclusion

The four implementation objectives are met: an exact recent-write classifier,
separate temperature-specific blocks, allocation-time routing for user writes
and relocation, and reporting of placement effectiveness and its costs. Cache,
mapping, GC/WL, and completion fixes make drained comparisons possible within the
supported scope.

The performance objective is met for the tested hot/cold workload: total WAF
falls 11.0% and copied pages fall 36.4%. Uniform writes instead increase WAF
20.2%. The project therefore demonstrates a working temperature-aware placement
policy with a measurable workload-dependent tradeoff. Keeping it disabled by
default is consistent with these findings.

## Appendix: evidence and reproduction

Use an enabled and disabled configuration with otherwise identical device and
workload inputs, run each workload seed, and require both successful exit and
`Drain_Verified=true`:

```text
MQSim -i config-disabled.xml -w workload-seed-11.xml --measurement-endpoint drained
MQSim -i config-enabled.xml  -w workload-seed-11.xml --measurement-endpoint drained
```

These filenames are examples; preserve each run's generated results before reuse.
The exact generated inputs, logs, input hashes, and validation helpers are retained
in the external `mqsim-review` artifacts and have not yet been bundled into the
repository. The report and CSV alone are not a complete executable reproduction
package. Submission packaging and Visual Studio verification remain separate
delivery tasks.

The measured source fingerprint covers sorted `src` C++ header/source paths and
contents, rather than a Git commit:

- Source SHA-256: `9a572d01a0caeadc40671432fadc8e36c7eac5544b02b4c77f1beb964cbdd109`
- Evaluated executable SHA-256: `0e12c505666de847f34447189d901f6d6fe41b2357cb3dd7702b0549f26c86ca`

Project evidence and implementation detail:

- [Raw per-run results](temperature-aware-benchmark-results.csv)
- [Validation and experiment record](temperature-aware-validation.md)
- [Configuration, policy, and capacity restrictions](temperature-aware-placement.md)
- [Counter definitions](temperature-aware-accounting.md) and [XML reporting](temperature-aware-reporting.md)
- [Drained endpoint](temperature-aware-endpoint.md)
- [Mapping](temperature-aware-mapping.md), [cache](temperature-aware-cache.md),
  [GC/WL](temperature-aware-gc.md), and [preconditioning](temperature-aware-preconditioning.md)
- [Six-point correction checklist](temperature-aware-corrections.md)

The base simulator is MQSim by Arash Tavakkol, Juan Gomez-Luna, Mohammad
Sadrosadati, Saugata Ghose, and Onur Mutlu, described in *MQSim: A Framework for
Enabling Realistic Studies of Modern Multi-Queue SSD Devices*, FAST 2018. See the
[repository citation](../README.md#citation) for the original publication details.
