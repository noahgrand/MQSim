# Temperature-aware preconditioning

## Initial state

Enabled preconditioning initializes user data in cold data blocks. Each block
has `Temperature_assigned=true`, `Temperature=COLD`, and
`Initialized_by_preconditioning=true`. This includes blocks represented as fully
invalid by the initial steady-state distribution. A completed initialization
block is closed; its cold frontier becomes null and does not eagerly consume a
replacement. Warm/hot data and all GC frontiers remain unopened.

`Initialized_by_preconditioning` means the block received startup initialization,
not that every subsequently written page belongs to preconditioning. Translation
blocks can contain both startup and later runtime pages. The origin label and
temperature assignment are reset on erase. Runtime measurement must use its
event/phase, rather than exclude an entire block because it has this label.

FTL preconditioning clears classifier history on entry and on scope exit,
including exceptions. It exposes `Is_preconditioning()` independently of
statistics reset and ignores host-write observations while that scope is active.
No initial occupancy or trace-access histogram is interpreted as a host-write
observation. Cache warmup currently performs no request dispatch or flash work.

## Occupancy and mapping preservation

Enabled mode dry-runs the existing per-plane steady-state adjustment, integer
rounding, extra-LPA correction, block-budget clamping, and shrinking-bin order.
The resulting valid-page counts are planned before any data block for that
stream is initialized. The plan consumes no random numbers. It does not reduce
the initial occupancy, change the input distribution, or shrink a block budget
to fit the reserve. The original stream-to-plane assignment, LPA ordering,
sector bitmaps, and zero data timestamps are retained.

For a planned block with `V` valid pages and `P` total pages, initialization
increments valid pages by `V`, invalid pages by `P-V`, and consumes `P` free
pages. It uses the existing free-block ordering and usage history. It does not
register a program operation or notify runtime GC. Disabled mode retains its
existing distribution/allocation loop and eager baseline data-frontier rollover.

Mapping-table initialization remains separate. It uses translation frontiers
and the existing mapping-page enumeration and plane-selection formulas. Before
initializing mapping entries, enabled mode counts every stream's translation
pages per plane and plans the required eager replacement blocks. The direct
startup allocator preserves those translation-frontier rollover addresses and
GTD entries/timestamps, initializes physical metadata, and creates no pending
program count. It replaces the former use of a runtime translation write for
startup in both modes; no unissued programs or startup GC commands remain.

## Measurements

Startup user data and mapping pages are installed through direct initialization
APIs. They do not call the host arrival observer, dispatch flash programs,
increment runtime command/program counters, or start GC. State such as initial
valid/invalid/free pages, mapping-cache occupancy, and block usage history is
still initialized normally. No global statistics reset is used to hide startup
activity or to clear learned history. Physical-program measurement added later
must stay in the real program execution path; placement measurement must
distinguish these dedicated startup APIs from runtime allocations.

## Capacity checks and rejection

Device construction validates enabled geometry before allocating chips or
registering device objects. Dimensions must be positive, pages must fit MQSim's
page counters and signed preconditioning loops, and page capacity must contain
an integral positive number of sectors. The actual GC trigger includes the
device's concurrency minimum of ten blocks. For `S` streams and GC trigger `T`,
`R = T + 4*S + 1`; the existing temperature geometry requirement is
`blocks_per_plane >= R + 7*S + 1`. The block manager repeats this validation when
the GC unit is connected.

Before initialization, device construction also enforces the full advertised
data-plus-mapping live-capacity bound `L < (B-R-7*S)*P` per plane, with conservative
rounding and actual stream assignments. It is independent of requested initial
occupancy and working-set percentage: a sparse startup does not make an otherwise
unsupported geometry safe. No logical address range or initial distribution is
silently reduced to satisfy it.

For each enabled initialization plan, let `F` be the current free-block pool,
`D` its planned cold blocks, and `M` its eager translation replacements. Require
`D + M + R + 1 <= F`. Existing translation frontiers were already removed from
`F` during construction. Translation initialization validates replacements for
all streams before changing entries. Data initialization validates all planes
for each stream against its actual rounded plan before consuming that stream's
blocks. Previously initialized streams remain represented in the current pool.
Per-allocation checks also prevent a direct caller from bypassing the headroom.

The extra block above `R` permits opening the first runtime data frontier.
Invalid probability distributions, impossible LPA budgets, duplicate physical
planes, and plans that cannot retain this headroom raise descriptive errors.
In particular, an older configuration may request a dense steady-state layout
that cannot coexist with temperature frontiers and the reserve. It is rejected
instead of silently changing its distribution or occupancy. These startup
checks do not replace the runtime GC progress assumptions documented in
`temperature-aware-gc.md`.
