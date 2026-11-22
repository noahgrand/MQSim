# Validation and exploratory placement results

All six correction items are implemented within the supported standalone page-level scope. The feature remains disabled by default. The paired measurements below show a benefit for the selected hot/cold workload and a regression for uniform writes; they do not establish universal improvement.

## Corrections and execution evidence

- Corrected TSU constructor forwarding and suspension switch fallthroughs in both active schedulers. Program-only and erase-only settings now select the requested behavior.
- PHY bookkeeping marks the sole suspended command, resumes only suspended dies, and restores active-die counts and expected completion time. Suspension is limited to one fully transferred active command; free dies remain eligible.
- Read readiness checks an allocated-program address index, including queued and suspended writes. Reads cannot expose a NAND destination before its program completes. This index is simulator metadata and does not model SSD DRAM latency/capacity.
- A GC relocation can reuse a mapping-cache reservation already waiting on a read. That read completion wakes its waiters while retaining a newer mapping installed by GC.

The full GNU C++11 build of 62 sources passed. Validation included 55 endpoint/mapping/capacity success, rejection and incomplete-run scenarios; 12 strict-configuration/default cases; XML round trips above 32-bit range; and 100,000 classifier observations against an independent FIFO reference. All six GC policies were exercised. Ten suspension cases cover both schedulers, all four suspension modes, and multidie/plane copyback.

Four deep inspections verified page bookkeeping, physical metadata against mappings, empty wait/barrier queues, zero pending program-address records, balanced suspend/resume counts and physical program accounting against chip counters. In the multidie run, 13,241 suspends matched 13,241 resumes, with 48,605 completed page programs and 319 actual multiplane copyback program commands. A targeted trace observed three blocked attempts to read pending destinations and five safely issued reads. Neither suspension nor copyback read phases added extra completed page programs.

## Paired measurement method

- One channel/chip/die/plane; 256 blocks, 32 pages/block, 4096-byte pages; 35% overprovisioning.
- PAGE_LEVEL, non-ideal mapping, 65,536-byte CMT (large enough for this logical mapping table), GREEDY GC, dynamic wear leveling enabled, static wear leveling disabled.
- Data cache off; suspension off for these measurements to isolate placement from suspension timing; ordinary GC relocation.
- 131,072 aligned, full-page host writes per run; closed-loop queue depth 16, fetch size 16; no preconditioning. Each run represents 536,870,912 host write bytes.
- Uniform random and RANDOM_HOTCOLD with a 10% hot address region (approximately 90% of requests target it under this generator); 100% working set. Seeds 11, 29 and 53.
- Temperature defaults N=4096, warm=2, hot=4. Each pair uses identical workload XML and configuration differing only in the placement-enabled flag. Closed-loop arrival times naturally depend on service latency.
- All 12 runs exited successfully with Drain_Verified=true and no remaining dirty cache/CMT state or storage work. Total WAF includes mapping programs and full NAND page bytes; preconditioning is excluded.

## Mean results across three seeds

| Workload | WAF disabled | WAF enabled | WAF change | GC copied pages disabled | Enabled | Mean response disabled / enabled (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Uniform | 1.6649 | 2.0016 | +20.2% | 87,146 | 131,276 | 24.343 / 29.572 |
| Hot/cold | 1.4315 | 1.2743 | -11.0% | 56,556 | 35,952 | 20.724 / 18.296 |

The hot/cold case reduces mean GC copying by 36.4% and WAF by 11.0%. Uniform traffic increases mean GC copying by 50.6% and WAF by 20.2%. This is the measured behavior of the fixed-window policy, including its reserve and frontier costs; the experiment does not isolate the causes of the uniform regression. No thresholds or workloads were retuned after observing these results.

| Workload | Open blocks disabled / enabled | Unused frontier pages disabled / enabled | History observations disabled / enabled |
| --- | ---: | ---: | ---: |
| Uniform | 3.00 / 7.00 | 67.33 / 97.67 | 0 / 4096 |
| Hot/cold | 3.00 / 6.67 | 65.67 / 125.33 | 0 / 4096 |

These space gauges are final snapshots, not peak overhead or a count of all reserved capacity. Multiply unused pages by 4096 for bytes. Temperature placement counts describe policy decisions, not classifier accuracy.

## Per-seed results

| Workload | Seed | WAF disabled | WAF enabled | GC copied pages disabled | Enabled |
| --- | ---: | ---: | ---: | ---: | ---: |
| Uniform | 11 | 1.666397 | 1.999649 | 87,342 | 131,022 |
| Uniform | 29 | 1.667000 | 2.003006 | 87,421 | 131,462 |
| Uniform | 53 | 1.661308 | 2.002098 | 86,675 | 131,343 |
| Hot/cold | 11 | 1.441147 | 1.281517 | 57,818 | 36,895 |
| Hot/cold | 29 | 1.423523 | 1.265099 | 55,508 | 34,743 |
| Hot/cold | 53 | 1.429878 | 1.276352 | 56,341 | 36,218 |

Raw per-run host bytes, physical program bytes/pages, data-only WAF, GC executions/copies, response time and frontier gauges are in [the results CSV](temperature-aware-benchmark-results.csv). Four mapping pages were programmed per run in this CMT-fitting setup. The raw CSV permits independent numerator/denominator checks.

## Limits and next research choices

This is an exploratory finite-run comparison, not a steady-state or production SSD claim. It starts empty, uses a small geometry, a CMT that fits the logical mapping table and no data cache. It does not quantify small-CMT/cache workloads, sensitivity to geometry/window/thresholds, application trace diversity, or confidence beyond three seeds. The simulator does not charge classifier DRAM access latency or subtract classifier memory from data-cache capacity. Host latency is modeled latency; debug executable wall time is not SSD performance.

The six-item correction sequence is complete within this scope. Keep placement disabled by default. A future adaptive bypass or threshold study could address uniform traffic, but would change the accepted policy and is not included here. Independent future-write labels would be required to measure classifier accuracy. Hybrid mapping, power-loss semantics and integrated payload validation remain outside the implementation scope.

## Reproducibility identifiers

Source tree SHA-256 (all src .cpp/.h paths and contents): `9a572d01a0caeadc40671432fadc8e36c7eac5544b02b4c77f1beb964cbdd109`.

Executable SHA-256: `0e12c505666de847f34447189d901f6d6fe41b2357cb3dd7702b0549f26c86ca`.

Input XML hashes and complete generated configs/workloads, logs and machine-readable benchmark records were retained in the external review artifacts; no benchmark workloads or test sources were added to the repository.
