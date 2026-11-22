# Temperature placement: commit plan and progress notes

Prepared 19 November 2026.

This divides the completed implementation into seven reviewable commits. It is a
reconstructed dependency order, not a claim that these commits existed during the
original development. No commit hashes are assigned here until the commits are
actually created. The starting revision is
`51f0f2d` (the repository's existing HEAD when this split was prepared).

Each proposed commit has a subject and explanatory body below. The body can be
used directly as the commit description. Build checks apply to the cumulative
checkpoint; the broader runtime validation applies to the final integrated
implementation, not automatically to each intermediate commit.

All six cumulative source checkpoints passed a full GNU C++11 compile and link
of 62 source files in isolated copies. All seven prepared patches passed Git's
staging checks. These checks created no commits and did not alter the repository's
staging area or implementation files. Visual Studio compilation remains unverified.

## 1. Shared temperature type and standalone classifier

**Subject:** `feat(ssd): add exact per-stream temperature classifier`

Add COLD, WARM, and HOT with checked array indexing. Implement independent FIFO
histories and frequency maps per stream, with validated window/threshold inputs,
64-bit counts, expiration, reset, and read-only queries and occupancy reporting.
Register the classifier in the Visual Studio project and filters; the Makefile
already discovers its source.

This establishes the policy primitive without changing allocation. The classifier
has no simulator-event dependency. Original-request deduplication will be supplied
by firmware integration rather than hidden inside the single-page observer.

**Files:** `Data_Temperature.h`, `Data_Temperature_Classifier.h/.cpp`,
`MQSim.vcxproj`, and `MQSim.vcxproj.filters`.

## 2. Configuration defaults, parsing, and serialization

**Subject:** `feat(config): declare and validate temperature placement settings`

Declare and serialize the enable flag, history window, and warm/hot thresholds.
Preserve false/4096/2/4 when new XML fields are omitted. Reject malformed booleans,
numeric truncation/overflow, invalid thresholds, and enabled unsupported mapping
modes. Add documented, disabled-by-default fields to the sample configuration.
Accept the existing serialized spelling of equal CMT partitioning.

This commit exposes configuration only. Device construction consumes the new
placement settings in part 5.

**Files:** `Device_Parameter_Set.h/.cpp` and `ssdconfig.xml`.

## 3. Cache correctness and observation/flush interfaces

**Subject:** `fix(cache): preserve stream ownership and prepare write observation and flushing`

Retain stream identity through cache insertion and eviction, preserve read-fill
state, and carry all merged dirty sectors through eager destaging. Resume SIMPLE
waiting requests until backpressure requires another completion, and preserve
host ownership of borrowed requests during teardown. Keep legacy cache filters
separate by stream and distinct from the new placement policy.

Add the default no-op firmware observation hook and call it at common original
arrival before cache processing. Add dirty/writeback state and serial flush
interfaces to both caches. Introduce shared accounting/state types and widen the
reused GC/WL movement counters. These interfaces prepare later integration; they
do not enable the complete measurement endpoint or classifier ownership yet.

**Files:** `Stats.h/.cpp`, `NVM_Firmware.h/.cpp`, `Data_Cache_Flash.h/.cpp`, and
the base, SIMPLE, and ADVANCED cache-manager headers/sources.

## 4. Simulator completion and progress infrastructure

**Subject:** `feat(sim): expose finite-work completion and progress monitoring`

Expose finite host generation/completion information and optional engine
completion/progress callbacks. Initialize and reset callback state consistently.
Check completion after callbacks, bound same-time event chains through useful
progress monitoring, and preserve unconsumed events for reporting and reset.

The mechanism is independent of temperature placement. The standalone caller
installs the drain and diagnostic handlers in part 6.

**Files:** `Engine.h/.cpp`, `EventTree.cpp`, `IO_Flow_Base.h/.cpp`, and
`IO_Flow_Trace_Based.h`.

## 5. Integrated firmware placement, GC, and physical accounting

**Subject:** `feat(ftl): integrate temperature placement with mapping GC and physical accounting`

Give the FTL one optional per-device classifier and observe distinct LPAs from
original host writes. Query current temperature during successful data allocation,
route user/cache and GC/WL data to lazy temperature-specific frontiers, retain
separate translation allocation, and initialize user data cold. Reserve before
invalidation, validate live-capacity bounds, and retain deferred requests.

Integrate all active-frontier safety checks and normal/copyback relocation with
mapping barriers and erase dependencies. Correct shared CMT ownership, directory
rounding, mapping-write dispatch, reservation races, and bounded warmup. Correct
suspension forwarding/bookkeeping and prevent reads of unfinished destinations.

Record allocation decisions separately from completed full-page NAND programs,
including mapping and copyback once. Export raw counts, ratios, frontier/history
gauges, and pending state. Implement FTL data/mapping drain orchestration using
the earlier cache and engine interfaces. Wire policy and ownership through device
construction.

These changes share interfaces across construction, mapping, allocation, GC,
scheduling, and NAND completion. Keeping them together avoids intermediate
commits with incompatible declarations or misleading partial integration. It
also makes clear that enabled/disabled performance comparisons use the same
corrected simulator.

**Files:** `SSD_Device.cpp`; `FTL.h/.cpp`; base/page/hybrid mapping interfaces and
implementations; both block-manager layers; base/page GC/WL; ONFI/NVDDR2 PHY;
write/erase transaction headers; TSU base and both active schedulers.

## 6. Standalone drained endpoint and incomplete-run reporting

**Subject:** `feat(cli): verify drained measurement endpoints and report incomplete runs`

Default standalone finite runs to a verified drained endpoint after host work
completes. Install the FTL drain handler and configurable useful-progress guard.
Offer explicit snapshot mode, validate command-line options, and serialize
completion/drain diagnostics. Return status 2 with partial results for known
incomplete work and status 1 for invalid configuration or exceptions.

This makes the previously implemented flush and accounting machinery usable for
reliable WAF comparisons. Host acknowledgements alone do not establish a drained
measurement.

**File:** `src/main.cpp`.

## 7. Documentation, validation evidence, and results

**Subject:** `docs: explain placement policy validation results and project progress`

Document exact history semantics, configuration/capacity restrictions, allocation,
cache/mapping/GC behavior, counters, endpoint verification, and implementation
scope. Include the final project report, raw benchmark CSV, correction checklist,
and this commit plan; link the feature and report from the README.

Report both measured outcomes: hot/cold mean WAF improves 11.0%, while uniform
writes regress 20.2%. Explain open-block costs, unmodeled classifier DRAM cost,
finite-run limits, and the distinction between policy decisions and predictive
accuracy. Keep placement disabled by default. State that exact input packaging
and Visual Studio build verification remain separate delivery work.

**Files:** `README.md` and the temperature-aware documents/results under `docs/`.

## Review and exclusion rules

- Apply or stage parts in numerical order. Parts 1–6 are cumulative source
  checkpoints; part 7 adds documentation only.
- Do not commit `MQSim.vcxproj.user`, generated executables/debug symbols,
  `x64/`, or generated `workload_scenario_*.xml` results as implementation source.
- Preserve existing local changes and do not use a blanket `git add .`.
- Use the prepared commit bodies to explain each change's purpose and dependency.
  They document the code; they do not manufacture a historical development date.
- Refer to [validation evidence](temperature-aware-validation.md) and the
  [final report](temperature-aware-project-report.md) for runtime checks and
  experimental limitations.
