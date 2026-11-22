# Temperature placement correction checklist

This tracks the six follow-up items agreed after the implementation review.
Keep fixes separate and revalidate the affected paths before moving on.

1. **Limited mapping-cache runtime GC consistency — fixed and validated.** A CMT miss can evict
   dirty mapping data and synchronously start GC, installing an LPA barrier after
   the caller's initial check. Recheck that barrier after lookup and defer the
   original request through the existing barrier queue before allocation or
   invalidation. Enabled GC checks now run as coalesced same-time events after
   the current callback commits, preventing recursive copyback from evicting
   partially updated CMT entries. Eleven runtime scenarios passed, including
   the original 4096-write failure under both schedulers, disabled comparison,
   copyback, mixed reads/writes, a 64-byte CMT, two streams, cache writebacks,
   ideal mapping and partial writes. Mapping dispatch and tiny-CMT warmup were
   subsequently corrected in item 4; the drain protocol is covered by item 5.
2. **Allocation capacity and incomplete-run detection — implemented and validated.**
   Reject geometry/resource assignments whose full advertised live data and
   mapping bound cannot coexist with reserves and frontiers. Admit live GC/WL
   victims only when outstanding relocation destinations fit the pool; skip
   zero-reclaim random candidates when blocked without an ongoing erase. Expose
   capacity waits and reject known incomplete standalone runs with exit status 2
   and partial XML. Burst validation preserved an old mapping during deferral
   and resumed the same transaction. Selected-policy threshold failures remain
   explicit failures rather than a policy fallback. WL flags, threshold and seed
   now reach the constructor correctly. Static WL requires the selected victim's
   own erase-count gap to warrant movement, so an unavailable least-worn block
   cannot cause repeated relocation of already balanced blocks.
   A configurable callback budget detects lack of useful progress while known
   work remains pending, including same-time event chains; it writes partial XML
   and returns status 2. It is a diagnostic bound, not a universal progress proof.
   Validation covered capacity acceptance/rejection/incomplete scenarios, all six
   GC policies, high-depth deferral/resume, assignment bounds, six final endpoint
   inspections, two 20,000-write runs and normal/copyback 12,000-write runs with
   1,655 WL executions each. Guard checks covered stalled and advancing callbacks,
   idle events, explicit stopping, reset and strict command-line parsing.
   Unsupported small configurations require more capacity headroom even when a
   particular workload has a small working set. Mapping-write dispatch is covered
   by item 4 and flushing/draining remains item 5.
3. **Cache correctness — fixed and validated.** Slots retain stream ownership on
   both read and write insertion. All active eviction paths use that ownership;
   read-triggered evictions use source CACHE. SIMPLE drains accepted waiting
   requests until backpressure requires another completion, instead of stranding
   requests after the last flash write. Cache queues borrow host-owned requests
   and no longer delete them during shutdown. Legacy cache filters are partitioned
   by stream and reset together at their shared milestone; they remain distinct
   from the placement classifier. Read fills preserve clean/writeback state,
   read-cache writes invalidate older entries, and eager destaging carries every
   buffered sector. Cache-absorbed transactions are released without PHY dispatch.
   Validation covers both mechanisms, disabled placement, shared/partitioned
   caches, multiple streams, partial writes, mixed reads/writes, bursts and GC
   with normal/copyback relocation. Runtime traces check eviction ownership,
   exactly-once completion and classifier history against original host arrivals.
   Buffered dirty data is handled by the endpoint protocol in item 5.
4. **Mapping integration — fixed and validated within supported configurations.**
   Both active schedulers dispatch ready mapping writes on idle chips, preserving
   merge-read and erase dependencies. Command selection scans all dies when the
   first has no ready transaction. Translation-page counts round up, including
   the final partial page. SHARED uses one CMT, with explicit destruction
   ownership; dirty evictions update the victim stream's GMT and retain sector
   bitmaps. Completion restores displaced tiny-CMT reservations for waiting I/O.
   Preconditioning warmup samples initialized LPAs without replacement and
   bounds iterator access, including one-entry caches and empty warmup targets.
   Partition capacity zero is rejected; parsing accepts both the legacy and
   serialized equal-partition spelling. Runtime, preconditioning, actual mapping
   relocation under GC/copyback/WL, shared and partitioned caches were exercised.
   Reserve/distribution failures still reject incompatible preconditioning
   layouts explicitly. See temperature-aware-mapping.md for scope and evidence.
   WL parameter forwarding and background-relocation termination were fixed
   under item 2. A flushed measurement endpoint is covered by item 5.
5. **Reliable measurement endpoint — implemented and validated.** Standalone runs
   default to a drained endpoint after finite generation and all host completions.
   Both data caches flush dirty pages through DRAM and the normal mapping path;
   page-level mapping flushes dirty CMT entries through real mapping read/program
   dependencies. Work is submitted serially under existing capacity handling.
   New static WL stops at drain entry; existing movement and necessary GC finish.
   Verification requires clean data/CMT state, empty reservations/waits/barriers,
   scheduler queues, registered reads/programs/erases and GC checks, and idle PHY.
   XML exports initial/final pending state, flush submissions, drain times and
   physical byte deltas. Explicit snapshot mode remains unverified. History and
   original host counters do not change during flushing. Interrupted/stalled
   drains return incomplete status with partial XML, never a verified endpoint.
   See temperature-aware-endpoint.md for invocation, measurement semantics and
   supported scope. Exploratory paired results are covered by item 6.
6. **Repeat validation, then benchmark — complete within supported scope.**
   Corrected TSU suspension argument forwarding and switch fallthroughs, PHY
   suspend/resume bookkeeping and resumed-die counts. Busy-die suspension is
   conservatively limited to one fully transferred active command. Read readiness
   waits for an allocated page's program to finish; GC reuses an outstanding CMT
   reservation and its read response still wakes waiters without replacing a newer
   mapping. Fifty-five endpoint/mapping/capacity regressions, twelve configuration
   cases, the 100,000-observation classifier reference, ten suspension scenarios
   and four deep physical inspections passed. Actual mapping, GC/WL, suspension
   and multiplane copyback were exercised with verified drains and balanced
   program accounting. Twelve paired benchmark runs show workload-dependent
   behavior: hot/cold mean WAF falls 11.0%, while uniform WAF rises 20.2%.
   The feature remains disabled by default. See temperature-aware-validation.md
   and its raw CSV for configurations, seeds, space costs and limitations.

Classifier verification found no correction required. WAF comparisons should use
the item 5 drained protocol and require Drain_Verified=true for every run. Snapshot
or incomplete runs remain unverified even when their ratios have denominators.
