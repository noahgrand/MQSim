# Traces for the placement evaluation

Synthetic write traces for evaluating temperature-aware placement. Unzip before use (`gunzip -k *.gz`). MQSim reads the plain text files.

Format is the normal MQSim ASCII one: `arrival_ns device start_sector size_sectors type` (type 0 = write, 1 = read). All requests are 4 KiB aligned and one request arrives every 50 us.

The footprint is 222,822 pages of 4 KiB (~870 MiB), which is the logical capacity of an 8-plane device with 512 blocks/plane, 64 pages/block, 4 KiB pages and 15% OP. Each trace writes 3x the footprint. If you use a different geometry, MQSim wraps addresses beyond the logical space, so either keep the footprint below capacity or ask us for a regenerated set.

- `uniform`: uniform random writes
- `hotcold-20-80`, `hotcold-10-90`, `hotcold-5-95`: 80% of writes to 20% of the pages, 90/10 and 95/5
- `threeband-5-80`: 5% of pages get 80% of the writes, the next 10% get 10%, the rest 10% (hot, warm, cold)
- `zipf-0p6`, `zipf-0p8`, `zipf-0p99`, `zipf-1p2`: Zipf with these skews, hot pages scattered over the address space
- `phase-10-90-x4`: 90/10 hot/cold where the hot region moves 4 times during the trace
- `seqmix-50-0p99`: half the writes are a sequential sweep over the whole space, half are Zipf 0.99 updates
- `zipf-0p99-r30`: Zipf 0.99 writes plus 30% uniform random reads
- `zipf-0p99-multi8`: Zipf 0.99 with requests of 1 to 8 pages
- `tenantA-zipf-0p99` + `tenantB-seq`: two flows, each over half the space. A is skewed random, B is one sequential pass. Run them as two flows in one scenario to get two streams.

Note: trace-based preconditioning is broken in upstream MQSim. In `FTL::Perform_precondition`, `decision_dist_type` is copied before the trace statistics set `stat->Address_distribution_type`, so it ends in "Unhandled address distribution type". Adding `decision_dist_type = stat->Address_distribution_type;` at the end of the trace branch (just before `}//else of if (stat->Type == Utils::Workload_Type::SYNTHETIC)`) fixes it.
