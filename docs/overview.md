# MQSim Temperature Placement Overview

**Start here.** This page explains the feature, the results, and the remaining work.

Status date: **22 November 2026**. Audited code: **`0a97258`**.

The feature puts data with similar write frequencies in separate blocks.
The goal is to reduce extra writes during garbage collection.
Here, **temperature means write frequency**. It does not mean physical heat.

> **Current status**
>
> - The feature is in the committed code. It is disabled by default.
> - Hot/cold test traffic reduced write amplification by **11.0%**.
> - Uniform test traffic increased write amplification by **20.2%**.
> - The later audit found **three unresolved issues**.
> - A tested scheduler fix exists only in an external copy.
>
> The committed version is **not ready for an unconditional correctness claim**.

## Find the information you need

| Your question | Start here |
| --- | --- |
| Understand the design | [Write path](#write-path), [temperature](#temperature-rules), and [blocks](#block-allocation) |
| Interpret the results | [Measurements](#measurement-rules), [effectiveness](#measured-results), and [costs](#space-and-memory-costs) |
| Configure and run | [Settings](#configuration) and [run completion](#run-completion) |
| Review remaining work | [Known issues](#known-issues) |
| Find implementation details | [Code map](#code-map) and [document map](#document-map) |

## Terms

| Term | Meaning in this project |
| --- | --- |
| Host | The program that sends requests to the simulated SSD. |
| Stream | An input flow with separate write history. |
| LPA | Logical page address. It identifies a page within a stream. |
| FTL | Flash Translation Layer. It controls page mapping. |
| CMT | Cached Mapping Table. It keeps mapping entries in simulated memory. |
| Plane | A physical subdivision of a flash die. A plane contains blocks. |
| Frontier | An open block that can receive more pages. |
| Program | A physical NAND page-write operation. |
| GC | Garbage collection. Copy valid pages, then erase the old block. |
| WL | Wear leveling. Move data to distribute block wear. |
| WAF | Write amplification factor. It compares physical program bytes with host write bytes. |
| Drain | Finish buffered and pending storage work before measurement ends. |

## Write path

The system observes a host write **before cache processing**.
The system queries temperature **when it allocates a destination**.
These are different events.

```mermaid
flowchart TD
    Host[New host write] --> Observe[Observe each distinct LPA once]
    Observe --> Cache[Cache buffers or sends the data]
    Observe -. Update history .-> History[Write history for this stream]
    Cache --> Allocate[Mapping reserves a destination]
    History -. Supply current temperature .-> Allocate
    Relocate[GC or WL data copy] --> Allocate
    Allocate -->|Host or cache data| User[User frontier for this temperature]
    Allocate -->|GC or WL data| GC[GC frontier for this temperature]
    User --> NAND[Complete the NAND program]
    GC --> NAND
    Mapping[Mapping page write] --> Translation[Separate translation frontier]
    Translation --> NAND
    NAND --> Count[Count one full physical page]
```

Cache writebacks, retries, GC, and WL add no host observations.
Allocation retries query the current temperature again.

**Read more:** [Placement rules](temperature-aware-placement.md) and
[cache behavior](temperature-aware-cache.md).

## New features

| Feature | What changes | How it is checked or measured |
| --- | --- | --- |
| Classifier and observation hook | Count original host writes by stream and page. | Independent history reference and duplicate-page checks |
| Data allocation and reservation | Separate frontiers. Preserve old mappings during capacity waits. | Placement counts, block labels, and wait/resume checks |
| GC and WL integration | Route data copies by temperature. Keep mapping copies separate. | Normal relocation, copyback, and dependency checks |
| Cold initial data | Initialize user data cold with empty history. | Initial labels, mappings, and counter checks |
| Cache and mapping corrections | Preserve stream ownership, sector state, and mapping dependencies. | Both caches, small CMTs, partial writes, and multiple streams |
| Execution corrections | Preserve suspension state. Block reads of unfinished destinations. | Suspension, command, and physical metadata checks |
| Accounting and XML | Separate arrivals, placements, completed programs, and pending work. | Chip totals, stream sums, formulas, and zero denominators |
| Drained endpoint | Flush dirty data and mappings after host work ends. | Empty tracked storage work and verified drain |
| Build and configuration | Add settings and register files. Keep C++11 support. | Parser checks and complete source builds |

Both placement modes include the shared correctness corrections.
The temperature policy adds no temperature-based scheduling priority.
The [known issues](#known-issues) still apply.

## Temperature rules

Each stream has a FIFO and a frequency map.
The FIFO keeps the last **N page-write observations**.
The map counts each page in that FIFO.

- Default: **4096 observations per stream**.
- Observe each distinct LPA once per host write request.
- Repeated writes in separate requests occupy separate FIFO positions.
- New writes expire old observations in that stream.
- Reads and elapsed time do not expire observations.

```mermaid
flowchart LR
    Count[Retained count for this page] --> Warm{Count below 2?}
    Warm -->|Yes| Cold[COLD]
    Warm -->|No| Hot{Count below 4?}
    Hot -->|Yes| Middle[WARM]
    Hot -->|No| Frequent[HOT]
    classDef cold fill:#dbeafe,stroke:#2563eb,color:#0f172a
    classDef warm fill:#fef3c7,stroke:#b45309,color:#0f172a
    classDef hot fill:#fee2e2,stroke:#dc2626,color:#0f172a
    class Cold cold
    class Middle warm
    class Frequent hot
```

Missing pages are cold. Queries do not change history.
A class change alone does not move an existing page.

### Example of history expiration

This example uses **N = 6** for visibility.
The warm and hot thresholds stay at 2 and 4.
Each letter is one page observation from a separate host write.

| Step | FIFO from oldest to newest | Count for A | Class of A |
| --- | --- | ---: | --- |
| Write A once | `A` | 1 | COLD |
| Write A again | `A A` | 2 | WARM |
| Then write B, A, C, A | `A A B A C A` | 4 | HOT |
| Then write D | `A B A C A D` | 3 | WARM |

The last step expires the oldest A.

**Code:** [Classifier](../src/ssd/Data_Temperature_Classifier.cpp) and
[shared type](../src/ssd/Data_Temperature.h).

## Block allocation

This diagram shows **one stream in one plane**.
The full system repeats these frontiers for each stream and plane.

```mermaid
flowchart TB
    Pool[Shared free-block pool]
    Pool --> UC[User COLD frontier]
    Pool --> UW[User WARM frontier]
    Pool --> UH[User HOT frontier]
    Pool --> RC[GC COLD frontier]
    Pool --> RW[GC WARM frontier]
    Pool --> RH[GC HOT frontier]
    Pool --> T[Translation frontier]
    classDef cold fill:#dbeafe,stroke:#2563eb,color:#0f172a
    classDef warm fill:#fef3c7,stroke:#b45309,color:#0f172a
    classDef hot fill:#fee2e2,stroke:#dc2626,color:#0f172a
    class UC,RC cold
    class UW,RW warm
    class UH,RH hot
```

- A data frontier opens only when a write needs it.
- A full data frontier closes. Its replacement waits until needed.
- An opened block keeps its temperature label until erase.
- Active frontiers cannot become GC or WL victims.
- Full closed blocks must pass the victim safety checks.
- Mapping pages use translation frontiers.

The shared pool supplies blocks on demand.
The policy keeps the existing channel, chip, die, and plane selection.

### Capacity failure

```mermaid
flowchart LR
    Request[Write needs a destination] --> Reserve{Capacity available?}
    Reserve -->|Yes| Commit[Allocate and update the mapping]
    Reserve -->|No| Keep[Keep the old mapping valid]
    Keep --> Wait[Wait for capacity]
    Wait --> Retry[Query temperature again]
    Retry --> Reserve
```

Normal writes leave a relocation reserve.
The configuration must also leave space for open frontiers and mapping pages.
Unsupported layouts are rejected. Reserve checks do not prove progress for every workload.

**Read more:** [Capacity rules](temperature-aware-placement.md#capacity-restrictions-and-open-block-cost),
[GC rules](temperature-aware-gc.md), and
[initial data](temperature-aware-preconditioning.md).

## Configuration

Set these fields inside `Device_Parameter_Set`:

```xml
<Temperature_Aware_Placement_Enabled>false</Temperature_Aware_Placement_Enabled>
<Temperature_History_Window_Size>4096</Temperature_History_Window_Size>
<Temperature_Warm_Threshold>2</Temperature_Warm_Threshold>
<Temperature_Hot_Threshold>4</Temperature_Hot_Threshold>
```

| Rule | Required behavior |
| --- | --- |
| Missing fields | Use the defaults above. |
| Boolean | Accept `true` or `false`, without case sensitivity. |
| Numeric fields | Accept unsigned decimal integers that fit 64 bits. |
| Thresholds | Require `2 <= warm < hot <= window`. |
| Mapping mode | Enabled placement requires `PAGE_LEVEL`. |
| Disabled placement | Use baseline data frontiers. Allocate no classifier history. |
| Initial data | Use cold user-data blocks. Start with empty history. |
| Read of an unwritten page | Initialize the missing data cold. Add no host-write observation. |

The page-size validation gap in [Known issues](#known-issues) remains unresolved.

**Files:** [Sample configuration](../ssdconfig.xml),
[parameter parser](../src/exec/Device_Parameter_Set.cpp), and
[device construction](../src/exec/SSD_Device.cpp).

## Measurement rules

### Three different events

```mermaid
sequenceDiagram
    participant H as Host
    participant C as Cache and observer
    participant A as Page allocator
    participant N as NAND
    H->>C: Original write arrives
    Note over C: Count host bytes and page observations
    C-->>H: A cache acknowledgement can occur here
    C->>A: Send data now or later
    Note over A: Query temperature and reserve capacity
    Note over A: Count the successful placement
    A->>N: Submit the physical write
    N-->>C: Program completes
    Note over N: Count one full physical page
```

The acknowledgement position is an example of a buffered write.
The exact acknowledgement depends on the cache mode.

| Measurement | Event | Unit or meaning |
| --- | --- | --- |
| Host volume and observations | Original arrival, before cache changes | Sectors, bytes, and distinct LPAs in that request |
| Placement distribution | Successful destination allocation | User and relocation counts by temperature |
| Physical write volume | NAND program completion | Full page bytes for every programmed page |
| GC copies and victims | Relocation setup, selection, and erase | Scheduled copies, victim page counts, and reclaimed space |
| Space and history | Report time | Current open blocks, unused pages, and history size |

New counters use 64-bit values. Preconditioning adds no runtime write counts.
Disabled data blocks appear as `UNCLASSIFIED` in the results.

### Write amplification

Let:

- **H** = original host write bytes.
- **U** = completed user/cache data program bytes.
- **G** = completed GC/WL data program bytes.
- **M** = all completed mapping program bytes.

```text
Total WAF     = (U + G + M) / H
Data-only WAF = (U + G) / H
```

For example, a 512-byte host write can require a 4096-byte program.
With no other programs, its WAF is 8.

Multiplane and copyback programs count each programmed page once.
Reads, allocation, suspension, and resume do not add programs.
Mapping relocation is already part of M. Do not add it again.
Spare/OOB bytes are excluded.

Ratios include raw numerators and denominators.
A zero denominator gives `Valid=false`. Ratio validity does not prove a drain.
Temperature counts show policy decisions. They do not show prediction accuracy.

### Find the results in XML

```text
MQSim_Results
|-- Simulation_Completion          Exit and drain status
`-- SSDDevice
    `-- SSDDevice.FTL.Temperature_Placement
        |-- Policy                Selected settings
        |-- Measurement_Endpoint   Start and final pending state
        |-- Overall               Device totals and WAF
        `-- Stream                Repeated per-stream totals
```

**Read more:** [Counter definitions](temperature-aware-accounting.md) and
[XML fields](temperature-aware-reporting.md).

## Run completion

The default endpoint is `drained`.
It requires a finite request count, stop time, or trace.

```mermaid
flowchart TD
    Host[End host generation and receive all acknowledgements] --> Data[Flush dirty data through the normal write path]
    Data --> Mapping[Flush dirty mapping entries]
    Mapping --> Check{Caches clean and storage work finished?}
    Check -->|No| Pending[Finish pending work and repeat]
    Pending --> Data
    Check -->|Yes| Verify[Set Drain_Verified to true]
    Verify --> Report[Write final results]
```

Drain keeps history and host counters unchanged.
Completed drain programs enter WAF.
New static WL stops. Necessary GC and existing movement can finish.

After a successful build, run this command from the project folder:

```powershell
.\MQSim.exe -i .\ssdconfig.xml -w .\workload.xml --measurement-endpoint drained
```

Use `--measurement-endpoint snapshot` only when you want an unflushed endpoint.
Snapshot mode does not verify a drain.

### Interpret the final state

| Output or state | Meaning |
| --- | --- |
| 100% progress | One flow reached its time or request-count limit. Storage work can remain. |
| `Drain_Verified=true` | The modeled storage state passed the drain checks. |
| `Simulation complete; Press any key to exit.` | The program waits for input. Press Enter. |
| Exit status 0 | The requested completion checks passed. |
| Exit status 1 | Configuration or runtime error. |
| Exit status 2 | Known work is incomplete. Inspect the partial report. |

A large cache and repeated mapping-cache scans can make draining slow.
The priority-scheduler deadlock can prevent completion.
Investigate a quiet console after 100%.

For a WAF comparison, require successful exit and `Drain_Verified=true` in both runs.
A verified drain does not prove payload correctness or power-loss durability.
Results use names such as `workload_scenario_1.xml`. A later run can overwrite them.

**Read more:** [Endpoint protocol](temperature-aware-endpoint.md).

## Measured results

These are **earlier finite-run measurements**, recorded before the later audit.
All 12 benchmark runs reached verified drained endpoints.
The audit findings still limit the overall correctness claim.

### Write amplification

![Mean WAF: hot/cold falls from 1.4315 to 1.2743; uniform rises from 1.6649 to 2.0016.](assets/overview/write-amplification.png)

| Workload | Placement disabled | Placement enabled | Change in mean WAF |
| --- | ---: | ---: | ---: |
| Hot/cold writes | 1.4315 | 1.2743 | **11.0% lower** |
| Uniform writes | 1.6649 | 2.0016 | **20.2% higher** |

The policy helps hot/cold traffic but harms uniform traffic in these tests.
These results do not prove a general improvement.

### Garbage collection

![Mean GC copies: hot/cold falls from 56,556 to 35,952; uniform rises from 87,146 to 131,276.](assets/overview/gc-copies.png)

| Workload | Mean copied pages, disabled | Mean copied pages, enabled | Change |
| --- | ---: | ---: | ---: |
| Hot/cold writes | 56,556 | 35,952 | **36.4% fewer** |
| Uniform writes | 87,146 | 131,276 | **50.6% more** |

Hot/cold response time fell from 20.724 to 18.296 ms.
Uniform response time rose from 24.343 to 29.572 ms.
These are mean simulated response times, not executable run times.

### Conditions for these results

| Item | Selected condition |
| --- | --- |
| Runs and seeds | 12 runs; workload seeds 11, 29, 53; device seed 432 |
| Writes per run | 131,072 aligned full-page writes; 512 MiB host data |
| Hot/cold traffic | Approximately 90% of writes target 10% of addresses |
| Geometry | One channel/chip/die/plane; 256 blocks; 32 pages per block |
| Page size and spare space | 4096 bytes; 35% overprovisioning |
| Mapping | Non-ideal PAGE_LEVEL; the 65,536-byte CMT fits the logical table |
| Cache and start state | Data cache off; empty user-data start; no preconditioning |
| Scheduler and GC | OUT_OF_ORDER; GREEDY; ordinary relocation |
| Other controls | Suspension off; dynamic WL on; static WL off |
| Queue and classifier | Queue depth 16; fetch size 16; N=4096; thresholds 2 and 4 |

Pairs differ only in the placement flag. Closed-loop arrival times can still change.
Percentage changes compare means across three seeds.
The cause of the uniform-write regression was not isolated.

**Evidence:** [Raw CSV](temperature-aware-benchmark-results.csv),
[experiment details](temperature-aware-validation.md), and
[project report](temperature-aware-project-report.md).

## Space and memory costs

![Final unused frontier pages: hot/cold increases from 65.67 to 125.33; uniform increases from 67.33 to 97.67.](assets/overview/unused-frontier-pages.png)

| Workload | Mean open blocks, disabled / enabled | Mean unused pages, disabled / enabled |
| --- | ---: | ---: |
| Hot/cold writes | 3.00 / 6.67 | 65.67 / 125.33 |
| Uniform writes | 3.00 / 7.00 | 67.33 / 97.67 |

These final snapshots include translation frontiers.
They are not peak costs or total reserved capacity.
Each page holds 4096 bytes.

Six data frontiers replace two baseline data frontiers per stream and plane.
This permits up to four additional open data blocks.
The relocation reserve also restricts space available to normal writes.

Classifier storage grows with streams multiplied by N.
It uses **host simulator memory**.
The model adds no classifier DRAM latency or reduction in data-cache capacity.
History occupancy is measured. Exact memory use is not measured.

## Known issues

The audit found these issues after the earlier project report.
No correction below has been applied to the committed implementation.

| Issue | Confirmed effect | Required follow-up |
| --- | --- | --- |
| Priority scheduling | A blocked urgent write hides ready work needed by its dependency. Six new scenarios stalled. | Select priority queues with ready transactions. Recheck both read and write queues. |
| Transaction destruction | Strict AddressSanitizer stops on deletion through a base type without a virtual destructor. Upstream has the same defect. | Correct transaction destruction. Repeat strict memory-safety checks. |
| Page-size validation | An accepted 64 KiB page has 128 sectors. Its sector 64 aliases sector 0 in the 64-bit bitmap. | Reject unsupported sizes. Review masks at the 64-sector boundary. |

**Relevant code:** [Priority scheduler](../src/ssd/TSU_Priority_OutOfOrder.cpp),
[transaction deletion](../src/ssd/NVM_PHY_ONFI.cpp),
[transaction base](../src/ssd/NVM_Transaction_Flash.h),
[geometry checks](../src/exec/SSD_Device.cpp), and
[sector bitmap function](../src/ssd/FTL.cpp).

### Read the test evidence correctly

| Evidence | Result | What it establishes |
| --- | --- | --- |
| Classifier reference | 100,000 observations passed | Counts, boundaries, expiration, queries, and stream separation |
| Earlier regression sets | 55 endpoint/mapping/capacity, 12 configuration, and 10 suspension cases | Expected outcomes in those cases |
| Expanded committed matrix | 106 successful; 6 stalled | The committed version still has an integration defect |
| Longer committed GC runs | 24 successful; 1.15 million requests | Broader execution across all six GC policies |
| Isolated scheduler correction | 112 GNU cases and 48 native MSVC cases passed | Evidence for the proposed correction, not the committed version |
| Strict sanitizer matrix | 48 runs stopped on deletion-type errors | No clean memory-safety result |
| Sanitizer diagnostic pass | 48 completed with that error category suppressed | Further diagnosis only; leak checking was disabled |

Debugger checks compared mappings, page counts, sector masks, and physical program totals.
They checked history and host counters across drain.
They do not prove every payload value.

The external bundles are `audit-2026-11-22` and `mqsim-review`.
They contain the detailed logs, exact inputs, and test helpers.
Package them before another contributor needs to repeat the checks.
The [recorded audit summary](assets/overview/audit-summary-2026-11-22.json) preserves the latest counts.
It does not contain runnable test cases.

### Build limits

The full GNU C++11 build passed.
The unmodified local Visual Studio build failed during PDB linking.
A separate v145 build succeeded after PDB output was disabled.
The native results use that build copy and the proposed scheduler correction.
The unchanged Visual Studio configuration remains unverified.

### Scope limits

- Temperature placement supports page-level mapping.
- SIMPLE supports TURNED_OFF and WRITE_CACHE.
- ADVANCED also supports READ_CACHE and WRITE_READ_CACHE.
- FLIN and hybrid placement are outside scope.
- Classifier prediction accuracy is not measured.
- General translation-write backpressure is outside scope.
- The reserve does not guarantee progress for all configurations.
- No host FLUSH/FUA or power-loss model was added.

## Code map

Paths are relative to this page. Adjacent headers define the interfaces.

| Task | Main files | Useful entry point or state |
| --- | --- | --- |
| Classify data | [Type](../src/ssd/Data_Temperature.h), [classifier](../src/ssd/Data_Temperature_Classifier.cpp), [interface](../src/ssd/Data_Temperature_Classifier.h) | `Observe_write`, `Get_temperature`, `Clear` |
| Own history and counters | [FTL](../src/ssd/FTL.cpp), [firmware hook](../src/ssd/NVM_Firmware.h) | `Observe_host_write`, `Get_temperature`, `Advance_measurement_drain` |
| Observe before caching | [Common cache manager](../src/ssd/Data_Cache_Manager_Base.cpp) | `handle_user_request_arrived_signal` |
| Preserve and flush cache data | [Cache slots](../src/ssd/Data_Cache_Flash.cpp), [SIMPLE](../src/ssd/Data_Cache_Manager_Flash_Simple.cpp), [ADVANCED](../src/ssd/Data_Cache_Manager_Flash_Advanced.cpp) | Stream ownership, dirty state, `Flush_one_dirty_page` |
| Read and validate settings | [Parameters](../src/exec/Device_Parameter_Set.cpp), [device](../src/exec/SSD_Device.cpp), [sample XML](../ssdconfig.xml) | Defaults, XML, geometry, ownership wiring |
| Select and commit a destination | [Page mapper](../src/ssd/Address_Mapping_Unit_Page_Level.cpp) | `Allocate_new_page_for_gc`, `allocate_page_in_plane_for_user_write` |
| Manage blocks | [Block manager](../src/ssd/Flash_Block_Manager.cpp), [base manager](../src/ssd/Flash_Block_Manager_Base.cpp) | `Reserve_data_write_frontier`, temperature frontiers, `Is_active_write_frontier` |
| Collect garbage and level wear | [GC/WL base](../src/ssd/GC_and_WL_Unit_Base.cpp), [page GC/WL](../src/ssd/GC_and_WL_Unit_Page_Level.cpp) | Victim safety, movement dependencies, copyback |
| Schedule commands | [TSU base](../src/ssd/TSU_Base.cpp), [OUT_OF_ORDER](../src/ssd/TSU_OutofOrder.cpp), [priority scheduler](../src/ssd/TSU_Priority_OutOfOrder.cpp) | Readiness, mapping dispatch, suspension decisions |
| Count completed programs | [NAND interface](../src/ssd/NVM_PHY_ONFI_NVDDR2.cpp), [FTL accounting](../src/ssd/FTL.cpp), [counter types](../src/ssd/Stats.h) | `Record_physical_program`, `Record_data_placement` |
| End a run and report status | [Entry point](../src/main.cpp), [engine](../src/sim/Engine.cpp), [host flow](../src/host/IO_Flow_Base.cpp) | Endpoint options, completion callback, progress guard |
| Register build files | [Visual Studio project](../MQSim.vcxproj), [filters](../MQSim.vcxproj.filters), [Makefile](../Makefile) | The Makefile already finds new SSD source files |

## Document map

| Document | Use it for |
| --- | --- |
| [Placement](temperature-aware-placement.md) | Exact policy, configuration, capacity formulas, and scope |
| [Cache](temperature-aware-cache.md) | Stream identity, partial writes, buffering, and backpressure |
| [Mapping](temperature-aware-mapping.md) | CMT ownership, barriers, translation pages, and warmup |
| [GC and WL](temperature-aware-gc.md) | Victim rules, relocation, copyback, and reserve assumptions |
| [Preconditioning](temperature-aware-preconditioning.md) | Cold initial data, initial occupancy, and startup checks |
| [Accounting](temperature-aware-accounting.md) | Counter events, units, exclusions, and physical volume |
| [Reporting](temperature-aware-reporting.md) | XML names, ratios, pending work, and exit status |
| [Endpoint](temperature-aware-endpoint.md) | Flush/drain protocol and measurement limits |
| [Validation](temperature-aware-validation.md) | Earlier test evidence and the paired benchmark method |
| [Raw results](temperature-aware-benchmark-results.csv) | Per-run values behind the charts |
| [Project report](temperature-aware-project-report.md) | Longer explanation of the design and earlier results |
| [Correction checklist](temperature-aware-corrections.md) | The earlier six-part correction sequence |
| [Commit plan](temperature-aware-commit-plan.md) | File groups and reasons for the seven implementation commits |

Some earlier documents describe the project as complete.
The later audit found the issues listed on this page.
Use this overview for the current status until those issues are corrected.

### Maintain this overview

1. Update the status date after each audit.
2. Separate committed changes from externally tested corrections.
3. Add new measurements to a clearly identified results set.
4. Recreate the charts when the recorded CSV changes.
5. Check the links before you commit documentation changes.

The [chart generator](assets/overview/generate-charts.ps1) reads the recorded CSV.
Run it with Windows PowerShell 5.1. It does not run the simulator.
The diagrams use Mermaid. A Markdown viewer needs Mermaid support to display them.

This page uses selected ASD-STE100 principles: short sentences, active voice, and one action per instruction.
Technical terms retain the meanings defined above.
See the [official STE guidance](https://asd-ste100.org/STE_faq.html) for the full specification context.
