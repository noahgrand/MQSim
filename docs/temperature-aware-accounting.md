# Runtime accounting for temperature-aware placement

## Access and ownership

Each FTL owns zero-initialized `Runtime_Accounting_Counters` for the whole device
and for each stream. `Get_runtime_accounting()` returns a const reference to the
overall counters; its stream-ID overload returns that stream's counters.
`Get_runtime_gauges()` and its stream-ID overload return read-only snapshots of
current frontiers and classifier occupancy. They do not access LRU entries or
modify classifier history. The counters run for the lifetime of the FTL;
`Clear_temperature_history()` does not reset them.

All new counters, array entries, page/byte volumes, and gauges are 64-bit unsigned
integers. Existing GC/WL execution and movement counters in `Stats` were also
promoted to 64 bits and remain the single source for those legacy totals. The
existing command-issuance counters are not used as physical page-program counts.

The device wires non-owning FTL accounting pointers into the block manager and
NVDDR2 PHY. The PHY also receives the configured `Page_Capacity`, so physical
volume uses full page bytes rather than a transaction's partial-sector payload.
Custom device construction must install these contexts as `SSD_Device` does.

## Events and units

| Metric | Event and meaning |
| --- | --- |
| `Host_write_requests/sectors/bytes` | The common original host-arrival hook, before cache processing; bytes are the original sector count times 512 using 64-bit arithmetic. |
| `Host_page_write_observations` | Distinct LPAs touched in that original request, counted once per request even if multiple transactions name the same page. |
| `User_data_placements` | Successful mapped destination allocation for host/cache data writes. |
| `Relocation_data_placements` | Successful mapped destination allocation for GC/WL user data. |
| `User_data_programs` | Completed NAND data page programs from USERIO/CACHE transactions. |
| `Relocation_data_programs` | Completed NAND data page programs from GC/WL transactions. |
| `Mapping_programs` | All completed mapping page programs, including mapping relocation. |
| `Relocation_mapping_programs` | The GC/WL subset of `Mapping_programs`; never added a second time to physical totals. |
| `Synthesized_read_initializations` | Runtime first-read materialization; separate from write placements and physical programs. |

Host accounting works with placement enabled or disabled. The original arrival
hook identifies a new host write; transaction `Source` is not used to infer host
arrivals. Cache writebacks, translation retries, and relocations do not repeat
the host count or classifier observation. The page-observation count is recorded
even when the classifier is disabled, without retaining a history in that mode.

Placement counts are recorded after the mapping allocation succeeds. Failed
reservations and capacity retries do not count placements. Program counts are
recorded separately in the PHY's NAND program-completion branch, before other
completion callbacks can alter block/mapping state. The flash chip has already
written the page metadata at that point. One completed transaction means one
physical page program, charging the full configured page data capacity. Partial
logical writes are not charged just their updated sectors. Spare/OOB capacity
is not independently added to this data-capacity accounting.

Multiplane commands iterate all participating transactions, charging each page.
Copyback is counted only when its program phase finishes, with its destination
address. Copyback's internal read, command grouping, command transfers,
suspension, and resumption do not count extra programs. In-flight or suspended
programs that have not finished at the endpoint are not yet in these completed
program counters.

## Temperature attribution

Temperature-indexed arrays have four buckets: cold, warm, hot, and unclassified.
The first three use `Temperature_to_index`; `ACCOUNTING_UNCLASSIFIED_TEMPERATURE`
indexes the fourth. Baseline data blocks are unclassified, rather than being
reported as cold. Attribution uses the actual block's immutable-until-erase
temperature label, not a new classifier query at program completion.

User and relocation placements are separated, as are their completed program
pages and bytes by temperature. Mapping programs/victims/frontiers remain
separate from all user-data temperature buckets. Startup-origin blocks are still
counted when they receive real runtime programs; their origin label is not a
blanket measurement exclusion.

## Victims and reclaimed space

GC and static WL have separate data-victim arrays by block temperature, and
separate mapping-victim counters. At selection, record selected blocks and their
valid/invalid pages before relocation invalidates any live source page. These
selection counters include victims deferred behind outstanding reads; they are
not copies of execution or movement counters.

The erase transaction retains the original invalid-page count. On completed
erase, before block metadata is reset, increment completed erases and record:

- `Reclaimed_invalid_pages`: the original invalid pages, representing net space
  recovered without charging live pages invalidated by the relocation itself.
- `Erased_source_pages`: the gross source pages freed at erase, including the
  live pages that were copied and then invalidated.

For a full victim with `V` live and `I` invalid pages, gross recovery is `V+I`
pages, while net recovery is `I`. A fully valid static-WL victim can therefore
complete an erase with zero net reclaimed invalid pages. No second movement
counter is incremented here. Existing `Total_page_movements_for_gc/wl` and
per-stream variants count scheduled live-page movements once in relocation setup,
including deferred/copyback work; allocation retries do not increment them.
Selected victims, scheduled moves, and completed erases/programs can differ at a
finite endpoint.

## Live gauges

Frontier snapshots enumerate baseline and temperature-specific user/GC
frontiers, plus translation frontiers. A non-null frontier with available page
slots counts as open, including a reserved empty frontier. Its unused pages are
`pages_per_block - Current_page_write_index`: allocated but not yet programmed
pages are already committed slots, not unused capacity. Full closed blocks and
null lazy frontiers are excluded.

Overall gauges enumerate every block-manager stream slot. Legacy baseline
construction can reserve spare frontiers for slots with no active mapped stream;
those still consume physical capacity and remain in the overall gauge. A
stream-ID snapshot includes only that stream's frontiers.

Classifier gauges distinguish FIFO observation occupancy (including repeated
LPAs) from the number of distinct tracked `(stream, LPA)` keys. Both are zero
when the classifier is disabled. They are sampled from current structures, not
accumulated or reset by reading them.

## WAF and initialization exclusions

`Data_programmed_bytes()` adds user/cache and GC/WL data programs.
`Total_programmed_bytes()` also adds all mapping programs exactly once.
`Data_write_amplification()` and `Total_write_amplification()` divide those
volumes by `Host_write_bytes`. Both return zero when the denominator is zero;
`Has_write_amplification_denominator()` explicitly indicates whether the ratio
is defined. Reports should preserve that distinction and expose the raw volumes.

Preconditioning installs data and mapping metadata through dedicated direct
initialization APIs. It never reaches the runtime placement or PHY program
hooks. All FTL recorders additionally exclude the explicit preconditioning
phase. The startup cold blocks, CMT warmup, and initial occupancy do not become
host observations or physical programs. Runtime synthesized first reads remain
separate for the same reason: initializing modeled data is not a NAND program.

Host volume is counted at arrival, while physical volume is counted at completed
execution. Buffered, deferred, or in-flight writes can make a finite undrained
run's WAF smaller than a fully drained workload's WAF. The counters do not imply
that all host data has reached NAND. XML output and endpoint limitations are
described in [temperature-aware-reporting.md](temperature-aware-reporting.md).
