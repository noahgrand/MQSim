# Mapping integration

Both active schedulers (OUT_OF_ORDER and PRIORITY_OUT_OF_ORDER) service their
mapping-write queues. After the existing read service decision, a ready mapping
write can run on an idle chip before normal user/GC write selection. If no mapping
write can run, the existing user/GC policy continues. This adds no temperature
priority; the mapping helper itself does not suspend commands. Suspension fixes
and validation are described separately in temperature-aware-validation.md. FLIN is commented out in this
repository and is outside the supported scheduler scope.

A mapping write's `RelatedRead` blocks programming until its merge read finishes.
The merge read now links back through `RelatedWrite`, allowing completion to
clear that dependency. The common command builder checks readiness, considers all
dies when the first has no ready work, and anchors multiplane grouping to the
first selected page. Existing normal/copyback compatibility and erase movement
dependencies remain in effect. Write service reports actual command submission.

## Directory and cached mapping ownership

The translation directory contains `ceil(logical_pages / entries_per_page)`
entries. The final partial page is initialized too; a logical space smaller than
one mapping page still requires one directory entry. Counts and loops use that
same convention.

SHARED allocates one CMT for the device. Mapping domains borrow it, and the mapper
destroys it once. EQUAL_PARTITIONING allocates one owned partition per stream.
Dirty eviction uses the victim entry's stream, writes its PPA and sector bitmap
to that owner's GMT, then generates that stream's mapping writeback. Cleaning
other dirty entries in the same mapping page also preserves their sector bitmaps
and timestamps. Correct sharing can increase mapping traffic relative to the
previous implementation, which gave every stream a separate full-capacity cache.

A reservation can be evicted while its mapping read is outstanding. Completion
restores a slot for transactions still waiting for that response, then services
them through the existing translation/barrier path. This supports a cache with
one entry without treating missing reservations as completed host work.

Non-ideal mapping requires at least one entry in each configured CMT partition;
construction rejects smaller capacities before host arrivals or preconditioning.
The parser accepts both `EQUAL_PARTITIONING` and the existing serialized spelling
`EQUAL_SIZE_PARTITIONING` for CMT sharing.

## Preconditioning

Warmup targets are capped by initialized LPAs. Uniform sampling is bounded and
without replacement; hot/cold warmup first selects eligible frequent pages, then
fills from remaining initialized pages. Streaming warmup walks backward from the
first-access boundary with explicit wraparound. Empty targets do not advance
iterators or divide by the target size. Initial data remains COLD, classifier
history stays empty, and initialization adds no runtime host/program counters.

This correction changes mapping-cache warmup, not the steady-state physical
distribution or reserve policy. A requested distribution that cannot place every
LPA or retain the required free blocks remains an explicit preconditioning error.
For example, the reviewed 128-block/16-page geometry with 65% overprovisioning
rejects the enabled streaming preconditioning layout that needs 122 cold blocks
while requiring 16 blocks of remaining headroom. Shared-plane multi-stream
preconditioning can likewise exceed its budget. A tested disjoint-plane setup
supports two preconditioned streams sharing one CMT. No occupancy reduction or
reserve bypass silently converts an unsupported layout into an accepted one.

## Verification and endpoint limits

Temporary validation outside the repository covers finite-CMT execution under
both schedulers, disabled placement, shared and equal partitions, both data
caches, partial writes, multiple dies/planes, a one-entry CMT and preconditioning.
It checks actual mapping relocation under normal GC, copyback and wear leveling.
Debugger inspections compare physical page metadata with mappings, check page
counts, locks and waiting lists, and compare chip program totals with accounting.
Command traces verify programs do not bypass outstanding reads, shared CMT
identity/capacity, directory rounding, clean-entry bitmaps, and empty startup
history/counters.

Mapping allocations and completed mapping programs remain different metrics.
Startup translation pages do not count as runtime programs. Zero queued mapping
programs does not mean every dirty CMT entry has been flushed. The
[measurement endpoint](temperature-aware-endpoint.md) flushes data and mapping
caches and verifies quiescence; explicit snapshots remain unverified. Suspension
and multiplane-copyback checks are recorded in
[validation and exploratory results](temperature-aware-validation.md).
