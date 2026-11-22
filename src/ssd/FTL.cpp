#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <locale>
#include <cmath>
#include <vector>
#include <random>
#include <map>
#include <functional>
#include <iterator>
#include <limits>
#include <unordered_set>
#include "../sim/Sim_Defs.h"
#include "../utils/DistributionTypes.h"
#include "../utils/Helper_Functions.h"
#include "FTL.h"
#include "Stats.h"
#include "NVM_Transaction_Flash.h"
#include "User_Request.h"

namespace SSD_Components
{
	FTL::FTL(const sim_object_id_type& id, Data_Cache_Manager_Base* data_cache_manager,
		unsigned int channel_no, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int page_no_per_block, unsigned int page_size_in_sectors, 
		sim_time_type avg_flash_read_latency, sim_time_type avg_flash_program_latency, 
		double over_provisioning_ratio, unsigned int max_allowed_block_erase_count, int seed,
		unsigned int stream_count, bool temperature_aware_placement_enabled,
		std::uint64_t temperature_history_window_size, std::uint64_t temperature_warm_threshold,
		std::uint64_t temperature_hot_threshold) :
		NVM_Firmware(id, data_cache_manager), temperature_stream_count(stream_count),
		configured_history_window_size(temperature_history_window_size),
		configured_warm_threshold(temperature_warm_threshold), configured_hot_threshold(temperature_hot_threshold), random_generator(seed),
		channel_no(channel_no), chip_no_per_channel(chip_no_per_channel), die_no_per_chip(die_no_per_chip), plane_no_per_die(plane_no_per_die),
		block_no_per_plane(block_no_per_plane), page_no_per_block(page_no_per_block), page_size_in_sectors(page_size_in_sectors), 
		avg_flash_read_latency(avg_flash_read_latency), avg_flash_program_latency(avg_flash_program_latency),
		over_provisioning_ratio(over_provisioning_ratio), max_allowed_block_erase_count(max_allowed_block_erase_count)
	{
		if (stream_count == 0 || static_cast<std::uint64_t>(stream_count)
			> static_cast<std::uint64_t>(std::numeric_limits<stream_id_type>::max()) + 1) {
			throw std::invalid_argument("FTL stream count must be positive and fit the stream ID range");
		}
		if (temperature_aware_placement_enabled) {
			temperature_classifier.reset(new Data_Temperature_Classifier(stream_count,
				temperature_history_window_size, temperature_warm_threshold, temperature_hot_threshold));
		}
		runtime_accounting_per_stream.resize(stream_count);
		Stats::Init_stats(channel_no, chip_no_per_channel, die_no_per_chip, plane_no_per_die, block_no_per_plane, page_no_per_block, max_allowed_block_erase_count);
	}

	FTL::~FTL()
	{
		Stats::Clear_stats(channel_no, chip_no_per_channel, die_no_per_chip, plane_no_per_die, block_no_per_plane, page_no_per_block, max_allowed_block_erase_count);
	}

	void FTL::Validate_temperature_stream_id(stream_id_type stream_id) const
	{
		if (stream_id >= temperature_stream_count) {
			throw std::out_of_range("Invalid FTL temperature stream ID");
		}
	}

	void FTL::Observe_host_write(const User_Request* request)
	{
		if (preconditioning_in_progress) {
			return;
		}
		if (request == NULL) {
			throw std::invalid_argument("Cannot observe a null host request");
		}
		if (request->Type != UserRequestType::WRITE) {
			return;
		}
		Validate_temperature_stream_id(request->Stream_id);
		std::unordered_set<LPA_type> observed_pages;
		std::vector<LPA_type> ordered_pages;
		// Traverse in request order so duplicate removal does not reorder history.
		for (const auto transaction : request->Transaction_list) {
			if (transaction == NULL || transaction->Type != Transaction_Type::WRITE
				|| transaction->Stream_id != request->Stream_id) {
				throw std::invalid_argument("Host write contains an invalid page transaction");
			}
			const LPA_type lpa = static_cast<const NVM_Transaction_Flash*>(transaction)->LPA;
			if (observed_pages.insert(lpa).second) {
				ordered_pages.push_back(lpa);
			}
		}
		for (auto counters : {&runtime_accounting, &runtime_accounting_per_stream[request->Stream_id]}) {
			++counters->Host_write_requests;
			counters->Host_write_sectors += request->SizeInSectors;
			counters->Host_write_bytes += static_cast<std::uint64_t>(request->SizeInSectors) * SECTOR_SIZE_IN_BYTE;
			counters->Host_page_write_observations += ordered_pages.size();
		}
		if (temperature_classifier) {
			for (const auto lpa : ordered_pages) temperature_classifier->Observe_write(request->Stream_id, lpa);
		}
	}

	const Runtime_Accounting_Counters& FTL::Get_runtime_accounting() const
	{
		return runtime_accounting;
	}

	Endpoint_Pending_Work FTL::Get_endpoint_pending_work() const
	{
		Endpoint_Pending_Work state;
		if (Data_cache_manager) state.Cache = Data_cache_manager->Get_drain_state();
		if (Address_Mapping_Unit) {
			state.Mapping = Address_Mapping_Unit->Get_drain_state();
			state.Capacity_waits = Address_Mapping_Unit->Get_pending_capacity_transaction_count();
		}
		if (BlockManager) {
			state.Reads = BlockManager->Get_pending_read_page_count();
			state.Programs = BlockManager->Get_pending_program_page_count();
			state.Erases = BlockManager->Get_pending_erase_block_count();
		}
		if (TSU) state.Scheduler_transactions = TSU->Get_pending_transaction_count();
		if (GC_and_WL_Unit) state.GC_checks = GC_and_WL_Unit->Get_pending_check_count();
		if (PHY) state.PHY_idle = PHY->Is_idle();
		return state;
	}

	bool FTL::Advance_measurement_drain()
	{
		if (!measurement_drain_requested) {
			measurement_drain_requested = true;
			measurement_drain_start = Simulator->Time();
			drain_initial_programmed_bytes = runtime_accounting.Total_programmed_bytes();
			drain_initial_pending = Get_endpoint_pending_work();
			GC_and_WL_Unit->Begin_measurement_drain();
		}
		// Avoid scanning cache/mapping metadata during outstanding NAND work.
		if (BlockManager->Get_pending_read_page_count() || BlockManager->Get_pending_program_page_count()
			|| BlockManager->Has_ongoing_gc_operations() || GC_and_WL_Unit->Get_pending_check_count()
			|| TSU->Get_pending_transaction_count() || !PHY->Is_idle()) return false;
		const auto state = Get_endpoint_pending_work();
		if (!state.Cache.Available || !state.Mapping.Available || !state.PHY_idle || state.Reads || state.Programs
			|| state.Erases || state.Capacity_waits || state.Scheduler_transactions || state.GC_checks
			|| state.Cache.Writeback_pages || state.Cache.DRAM_transfers || state.Cache.Waiting_requests || state.Cache.Backpressure_sectors
			|| state.Mapping.Reserved_entries || state.Mapping.Waiting_transactions || state.Mapping.Mapping_operations || state.Mapping.Barriers) return false;
		if (state.Cache.Dirty_pages) {
			if (Data_cache_manager->Flush_one_dirty_page()) ++drain_data_flushes;
			return false;
		}
		if (state.Mapping.Dirty_entries) {
			if (Address_Mapping_Unit->Flush_one_dirty_mapping_page()) ++drain_mapping_flushes;
			return false;
		}
		measurement_drain_verified = state.Empty();
		if (measurement_drain_verified) measurement_drain_end = Simulator->Time();
		return measurement_drain_verified;
	}

	const Runtime_Accounting_Counters& FTL::Get_runtime_accounting(stream_id_type stream_id) const
	{
		Validate_temperature_stream_id(stream_id);
		return runtime_accounting_per_stream[stream_id];
	}

	Runtime_Accounting_Gauges FTL::Get_runtime_gauges() const
	{
		Runtime_Accounting_Gauges gauges;
		if (BlockManager != NULL) gauges.Frontiers = BlockManager->Get_frontier_accounting();
		if (temperature_classifier) {
			gauges.Classifier_history_observations = temperature_classifier->Get_total_history_occupancy();
			for (unsigned int stream = 0; stream < temperature_stream_count; stream++) {
				gauges.Classifier_tracked_pages += temperature_classifier->Get_tracked_page_count(stream);
			}
		}
		return gauges;
	}

	Runtime_Accounting_Gauges FTL::Get_runtime_gauges(stream_id_type stream_id) const
	{
		Validate_temperature_stream_id(stream_id);
		Runtime_Accounting_Gauges gauges;
		if (BlockManager != NULL) gauges.Frontiers = BlockManager->Get_frontier_accounting(stream_id);
		if (temperature_classifier) {
			gauges.Classifier_history_observations = temperature_classifier->Get_history_occupancy(stream_id);
			gauges.Classifier_tracked_pages = temperature_classifier->Get_tracked_page_count(stream_id);
		}
		return gauges;
	}

	void FTL::Record_data_placement(const NVM_Transaction_Flash_WR* transaction, bool relocation)
	{
		if (preconditioning_in_progress) return;
		Validate_temperature_stream_id(transaction->Stream_id);
		const auto& block = BlockManager->Get_plane_bookkeeping_entry(transaction->Address)->Blocks[transaction->Address.BlockID];
		const std::size_t bucket = Accounting_temperature_bucket(block.Temperature_assigned, block.Temperature);
		for (auto counters : {&runtime_accounting, &runtime_accounting_per_stream[transaction->Stream_id]}) {
			if (relocation) ++counters->Relocation_data_placements[bucket];
			else ++counters->User_data_placements[bucket];
		}
	}

	void FTL::Record_synthesized_read_initialization(stream_id_type stream_id)
	{
		if (preconditioning_in_progress) return;
		Validate_temperature_stream_id(stream_id);
		++runtime_accounting.Synthesized_read_initializations;
		++runtime_accounting_per_stream[stream_id].Synthesized_read_initializations;
	}

	void FTL::Record_physical_program(const NVM_Transaction_Flash* transaction, std::uint64_t page_capacity_bytes)
	{
		if (preconditioning_in_progress || transaction->Type != Transaction_Type::WRITE) return;
		Validate_temperature_stream_id(transaction->Stream_id);
		if (page_capacity_bytes == 0) throw std::logic_error("Program accounting requires the full NAND page capacity");
		const auto& block = BlockManager->Get_plane_bookkeeping_entry(transaction->Address)->Blocks[transaction->Address.BlockID];
		const bool mapping = block.Holds_mapping_data || transaction->Source == Transaction_Source_Type::MAPPING;
		const bool relocation = transaction->Source == Transaction_Source_Type::GC_WL;
		const std::size_t bucket = Accounting_temperature_bucket(block.Temperature_assigned, block.Temperature);
		for (auto counters : {&runtime_accounting, &runtime_accounting_per_stream[transaction->Stream_id]}) {
			auto& programs = mapping ? counters->Mapping_programs
				: (relocation ? counters->Relocation_data_programs : counters->User_data_programs);
			++programs.Pages;
			programs.Bytes += page_capacity_bytes;
			if (mapping) {
				if (relocation) {
					++counters->Relocation_mapping_programs.Pages;
					counters->Relocation_mapping_programs.Bytes += page_capacity_bytes;
				}
			} else {
				auto& thermal_programs = relocation ? counters->Relocation_programs_by_temperature[bucket]
					: counters->User_programs_by_temperature[bucket];
				++thermal_programs.Pages;
				thermal_programs.Bytes += page_capacity_bytes;
			}
		}
	}

	namespace
	{
		Victim_Accounting& Victim_counters(Runtime_Accounting_Counters& counters, bool mapping, bool wear_leveling, std::size_t bucket)
		{
			if (mapping) return wear_leveling ? counters.WL_mapping_victims : counters.GC_mapping_victims;
			return wear_leveling ? counters.WL_data_victims[bucket] : counters.GC_data_victims[bucket];
		}
	}

	void FTL::Record_gc_victim(const NVM::FlashMemory::Physical_Page_Address& address, bool wear_leveling,
		std::uint64_t valid_pages, std::uint64_t invalid_pages)
	{
		if (preconditioning_in_progress) return;
		const auto& block = BlockManager->Get_plane_bookkeeping_entry(address)->Blocks[address.BlockID];
		Validate_temperature_stream_id(block.Stream_id);
		const std::size_t bucket = Accounting_temperature_bucket(block.Temperature_assigned, block.Temperature);
		for (auto counters : {&runtime_accounting, &runtime_accounting_per_stream[block.Stream_id]}) {
			auto& victims = Victim_counters(*counters, block.Holds_mapping_data, wear_leveling, bucket);
			++victims.Selected_blocks;
			victims.Valid_pages_at_selection += valid_pages;
			victims.Invalid_pages_at_selection += invalid_pages;
		}
	}

	void FTL::Record_gc_reclamation(const NVM::FlashMemory::Physical_Page_Address& address, bool wear_leveling,
		std::uint64_t net_reclaimed_pages, std::uint64_t erased_source_pages)
	{
		if (preconditioning_in_progress) return;
		const auto& block = BlockManager->Get_plane_bookkeeping_entry(address)->Blocks[address.BlockID];
		Validate_temperature_stream_id(block.Stream_id);
		const std::size_t bucket = Accounting_temperature_bucket(block.Temperature_assigned, block.Temperature);
		for (auto counters : {&runtime_accounting, &runtime_accounting_per_stream[block.Stream_id]}) {
			auto& victims = Victim_counters(*counters, block.Holds_mapping_data, wear_leveling, bucket);
			++victims.Completed_erases;
			victims.Reclaimed_invalid_pages += net_reclaimed_pages;
			victims.Erased_source_pages += erased_source_pages;
		}
	}

	Data_Temperature FTL::Get_temperature(stream_id_type stream_id, LPA_type lpa) const
	{
		Validate_temperature_stream_id(stream_id);
		return temperature_classifier
			? temperature_classifier->Get_temperature(stream_id, lpa) : Data_Temperature::COLD;
	}

	bool FTL::Is_temperature_aware_placement_enabled() const
	{
		return static_cast<bool>(temperature_classifier);
	}

	void FTL::Clear_temperature_history()
	{
		if (temperature_classifier) {
			temperature_classifier->Clear();
		}
	}

	bool FTL::Is_preconditioning() const
	{
		return preconditioning_in_progress;
	}

	void FTL::Validate_simulation_config()
	{
		NVM_Firmware::Validate_simulation_config();
		if (this->Data_cache_manager == NULL)
			throw std::logic_error("The cache manager is not set for FTL!");
		if (this->Address_Mapping_Unit == NULL)
			throw std::logic_error("The mapping module is not set for FTL!");
		if (this->BlockManager == NULL)
			throw std::logic_error("The block manager is not set for FTL!");
		if (this->GC_and_WL_Unit == NULL)
			throw std::logic_error("The garbage collector is not set for FTL!");
	}
	void FTL::Perform_precondition(std::vector<Utils::Workload_Statistics*> workload_stats)
	{
		if (preconditioning_in_progress) throw std::logic_error("Preconditioning is already in progress");
		// This scope is independent of statistics reset. Even an initialization
		// failure must not leave temperature history or the phase flag behind.
		struct Preconditioning_scope
		{
			FTL& firmware;
			bool& active;
			Preconditioning_scope(FTL& firmware, bool& active) : firmware(firmware), active(active)
			{
				active = true;
				firmware.Clear_temperature_history();
			}
			~Preconditioning_scope()
			{
				firmware.Clear_temperature_history();
				active = false;
			}
		} preconditioning_scope(*this, preconditioning_in_progress);
		if (Is_temperature_aware_placement_enabled()) {
			for (const auto stat : workload_stats) {
				if (stat == NULL || !std::isfinite(stat->Initial_occupancy_ratio)
					|| stat->Initial_occupancy_ratio < 0 || stat->Initial_occupancy_ratio > 1) {
					throw std::invalid_argument("Preconditioning requires a finite initial occupancy ratio in [0, 1]");
				}
				Validate_temperature_stream_id(stat->Stream_id);
			}
		}
		Address_Mapping_Unit->Store_mapping_table_on_flash_at_start();

		double overall_rate = 0;
		for (auto const &stat : workload_stats)
		{
			if (stat->Type == Utils::Workload_Type::SYNTHETIC)
			{
				switch (stat->generator_type)
				{
				case Utils::Request_Generator_Type::BANDWIDTH:
					overall_rate += 1.0 / double(stat->Average_inter_arrival_time_nano_sec) * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
					break;
				case Utils::Request_Generator_Type::QUEUE_DEPTH:
				{
					sim_time_type max_arrival_time = sim_time_type(stat->Read_ratio * double(avg_flash_read_latency) + (1 - stat->Read_ratio) * double(avg_flash_program_latency));
					double avg_arrival_time = double(max_arrival_time) / double(stat->Request_queue_depth);
					overall_rate += 1.0 / avg_arrival_time * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
					break;
				}
				default:
					PRINT_ERROR("Unknown request type generator in the FTL preconditioning function.")
				}
			}
			else
			{
				overall_rate += 1.0 / double(stat->Average_inter_arrival_time_nano_sec) * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
			}
		}

		unsigned int total_accessed_cmt_entries = 0;

		for (auto &stat : workload_stats)
		{
			LPA_type no_of_logical_pages_in_steadystate = (LPA_type)(stat->Initial_occupancy_ratio * Address_Mapping_Unit->Get_logical_pages_count(stat->Stream_id));

			//Step 1: generate LPAs that are accessed in the steady-state
			Utils::Address_Distribution_Type decision_dist_type = stat->Address_distribution_type;
			std::map<LPA_type, page_status_type> lpa_set_for_preconditioning;//Stores the accessed LPAs
			std::multimap<int, LPA_type, std::greater<int>> trace_lpas_sorted_histogram;//only used for trace workloads
			unsigned int hot_region_last_index_in_histogram = 0;//only used for trace workloads to detect hot addresses
			LHA_type min_lha = stat->Min_LHA;
			LHA_type max_lha = stat->Max_LHA - 1;
			LPA_type min_lpa = Convert_host_logical_address_to_device_address(min_lha);
			if (stat->generate_aligned_addresses)
			{
				if (min_lha % stat->alignment_value != 0)
					min_lha += stat->alignment_value - (min_lha % stat->alignment_value);
				if (max_lha % stat->alignment_value != 0)
					max_lha -= min_lha % stat->alignment_value;
			}

			LPA_type max_lpa = Convert_host_logical_address_to_device_address(max_lha) - 1;
			total_accessed_cmt_entries += (unsigned int)(Convert_host_logical_address_to_device_address(max_lha) / page_size_in_sectors - Convert_host_logical_address_to_device_address(min_lha) / page_size_in_sectors) + 1;
			bool hot_range_finished = false;//Used for fast address generation in hot/cold traffic mode
			LHA_type hot_region_end_lsa = 0, hot_lha_used_for_generation = 0;//Used for fast address generation in hot/cold traffic mode
			LPA_type last_hot_lpa = 0;


			if (stat->Type == Utils::Workload_Type::SYNTHETIC)
			{
				bool is_read = false;
				unsigned int size = 0;
				LHA_type start_LBA = 0, streaming_next_address = 0;
				Utils::RandomGenerator* random_request_type_generator = new Utils::RandomGenerator(stat->random_request_type_generator_seed);
				Utils::RandomGenerator* random_address_generator = new Utils::RandomGenerator(stat->random_address_generator_seed);
				Utils::RandomGenerator* random_hot_address_generator = NULL;
				Utils::RandomGenerator* random_hot_cold_generator = NULL;
				Utils::RandomGenerator* random_request_size_generator = NULL;
				bool fully_include_hot_addresses = false;

				if (stat->Address_distribution_type == Utils::Address_Distribution_Type::RANDOM_HOTCOLD)//treat a workload with very low hot/cold values as a uniform random workload
					if (stat->Ratio_of_hot_addresses_to_whole_working_set > 0.3)
						decision_dist_type = Utils::Address_Distribution_Type::RANDOM_UNIFORM;


				//Preparing address generation parameters
				switch (decision_dist_type)
				{
				case Utils::Address_Distribution_Type::RANDOM_HOTCOLD:
				{
					random_hot_address_generator = new Utils::RandomGenerator(stat->random_hot_address_generator_seed);
					random_hot_cold_generator = new Utils::RandomGenerator(stat->random_hot_cold_generator_seed);
					hot_region_end_lsa = min_lha + (LHA_type)((double)(max_lha - min_lha) * stat->Ratio_of_hot_addresses_to_whole_working_set);
					last_hot_lpa = Convert_host_logical_address_to_device_address(hot_region_end_lsa) - 1;//Be conservative and not include the last_hot_address itself
					hot_lha_used_for_generation = min_lha;
					//Check if enough LPAs could be generated within the working set of the flow
					if ((last_hot_lpa - min_lpa) < no_of_logical_pages_in_steadystate)
						fully_include_hot_addresses = true;
					if ((max_lpa - last_hot_lpa) < 1.1 * (no_of_logical_pages_in_steadystate - (last_hot_lpa - min_lpa)))
					{
						PRINT_MESSAGE("The specified initial occupancy value could not be satisfied as the working set of workload #" << stat->Stream_id << " is small. MQSim made some adjustments!");
						max_lha = min_lha + LHA_type(double(max_lha - min_lha) / stat->Working_set_ratio);
						if (stat->generate_aligned_addresses)
							if (max_lha % stat->alignment_value != 0)
								max_lha -= min_lha % stat->alignment_value;
						
						max_lpa = Convert_host_logical_address_to_device_address(max_lha);
					}
					break;
				}
				case Utils::Address_Distribution_Type::STREAMING:
				{
					streaming_next_address = random_address_generator->Uniform_ulong(min_lha, max_lha);
					stat->First_Accessed_Address = streaming_next_address;
					//Check if enough LPAs could be generated within the working set of the flow
					if ((max_lpa - min_lpa) < no_of_logical_pages_in_steadystate)
					{
						PRINT_MESSAGE("The specified initial occupancy value could not be satisfied as the working set of workload #" << stat->Stream_id << " is small. MQSim made some adjustments!");
						max_lha = min_lha + LHA_type(double(max_lha - min_lha) / stat->Working_set_ratio);
						if (stat->generate_aligned_addresses)
							if (max_lha % stat->alignment_value != 0)
								max_lha -= min_lha % stat->alignment_value;
						max_lpa = Convert_host_logical_address_to_device_address(max_lha);

						if ((max_lpa - min_lpa) < no_of_logical_pages_in_steadystate)
							no_of_logical_pages_in_steadystate = max_lpa - min_lpa + 1;
					}
					break;
				}
				case Utils::Address_Distribution_Type::RANDOM_UNIFORM:
				{
					//Check if enough LPAs could be generated within the working set of the flow
					if ((max_lpa - min_lpa) < 1.1 * no_of_logical_pages_in_steadystate)
					{
						PRINT_MESSAGE("The specified initial occupancy value could not be satisfied as the working set of workload #" << stat->Stream_id << " is small. MQSim made some adjustments!");
						max_lha = min_lha + LHA_type(double(max_lha - min_lha) / stat->Working_set_ratio);
						if (stat->generate_aligned_addresses)
							if (max_lha % stat->alignment_value != 0)
								max_lha -= min_lha % stat->alignment_value;
						max_lpa = Convert_host_logical_address_to_device_address(max_lha);

						if ((max_lpa - min_lpa) < 1.1 * no_of_logical_pages_in_steadystate)
						{
							no_of_logical_pages_in_steadystate = (unsigned int)(double(max_lpa - min_lpa) * 0.9);
						}
					}
					break;
				}
				}

				if (stat->Request_size_distribution_type == Utils::Request_Size_Distribution_Type::NORMAL)
				{
					random_request_size_generator = new Utils::RandomGenerator(stat->random_request_size_generator_seed);
				}

				while (lpa_set_for_preconditioning.size() < no_of_logical_pages_in_steadystate)
				{
					if (random_request_type_generator->Uniform(0, 1) <= stat->Read_ratio)
						is_read = true;

					switch (stat->Request_size_distribution_type)
					{
					case Utils::Request_Size_Distribution_Type::FIXED:
						size = stat->Average_request_size_sector;
						break;
					case Utils::Request_Size_Distribution_Type::NORMAL:
					{
						double temp_request_size = random_request_size_generator->Normal(stat->Average_request_size_sector, stat->STDEV_reuqest_size);
						size = (unsigned int)(std::ceil(temp_request_size));
						if (size <= 0)
							size = 1;
						break;
					}
					}

					bool is_hot_address = false;

					switch (decision_dist_type)
					{
					case Utils::Address_Distribution_Type::STREAMING:
						start_LBA = streaming_next_address;
						if (start_LBA + size > max_lha)
							start_LBA = min_lha;
						streaming_next_address += size;
						if (streaming_next_address > max_lha)
							streaming_next_address = min_lha;
						if (stat->generate_aligned_addresses)
							if (streaming_next_address % stat->alignment_value != 0)
								streaming_next_address += stat->alignment_value - (streaming_next_address % stat->alignment_value);
						break;
					case Utils::Address_Distribution_Type::RANDOM_HOTCOLD:
					{
						if (fully_include_hot_addresses)//just to speedup address generation
						{
							if (!hot_range_finished)
							{
								start_LBA = hot_lha_used_for_generation;
								hot_lha_used_for_generation += size;
								if (start_LBA > hot_region_end_lsa)
									hot_range_finished = true;
								is_hot_address = true;
							}
							else
							{
								start_LBA = random_hot_address_generator->Uniform_ulong(hot_region_end_lsa + 1, max_lha);
								if (start_LBA < hot_region_end_lsa + 1 || start_LBA > max_lha)
									PRINT_ERROR("Out of range address is generated in IO_Flow_Synthetic!\n")
									if (start_LBA + size > max_lha)
										start_LBA = hot_region_end_lsa + 1;
								is_hot_address = false;
							}
						}							
						else
						{
							if (random_hot_cold_generator->Uniform(0, 1) < stat->Ratio_of_hot_addresses_to_whole_working_set)// (100-hot)% of requests going to hot% of the address space
							{
								start_LBA = random_hot_address_generator->Uniform_ulong(hot_region_end_lsa + 1, max_lha);
								if (start_LBA < hot_region_end_lsa + 1 || start_LBA > max_lha)
									PRINT_ERROR("Out of range address is generated in IO_Flow_Synthetic!\n")
									if (start_LBA + size > max_lha)
										start_LBA = hot_region_end_lsa + 1;
								is_hot_address = false;
							}
							else
							{
								start_LBA = random_hot_address_generator->Uniform_ulong(min_lha, hot_region_end_lsa);
								if (start_LBA < min_lha || start_LBA > hot_region_end_lsa)
									PRINT_ERROR("Out of range address is generated in IO_Flow_Synthetic!\n")
								is_hot_address = true;
							}
						}
					}
						break;
					case Utils::Address_Distribution_Type::RANDOM_UNIFORM:
						start_LBA = random_address_generator->Uniform_ulong(min_lha, max_lha);
						if (start_LBA < min_lha || max_lha < start_LBA)
							PRINT_ERROR("Out of range address is generated in IO_Flow_Synthetic!\n")
						if (start_LBA + size > max_lha)
							start_LBA = min_lha;
						break;
					}

					if (stat->generate_aligned_addresses)
						start_LBA -= start_LBA % stat->alignment_value;


					unsigned int handled_sectors_count = 0;
					LHA_type lsa = start_LBA - min_lha;
					unsigned int transaction_size = 0;
					page_status_type access_status_bitmap = 0;
					LPA_type max_lpa_within_device = Convert_host_logical_address_to_device_address(stat->Max_LHA) - Convert_host_logical_address_to_device_address(stat->Min_LHA);
					while (handled_sectors_count < size)
					{
						transaction_size = page_size_in_sectors - (unsigned int)(lsa % page_size_in_sectors);
						if (handled_sectors_count + transaction_size >= size)
						{
							transaction_size = size - handled_sectors_count;
						}
						LPA_type lpa = Convert_host_logical_address_to_device_address(lsa);
						page_status_type access_status_bitmap = Find_NVM_subunit_access_bitmap(lsa);

						lsa = lsa + transaction_size;
						handled_sectors_count += transaction_size;

						if (lpa_set_for_preconditioning.find(lpa) == lpa_set_for_preconditioning.end()) {
							lpa_set_for_preconditioning[lpa] = access_status_bitmap;
							//The lpas in trace_lpas_sorted_histogram are those that are actually accessed by the application
							if (lpa <= max_lpa_within_device) {
								if (!is_hot_address && hot_region_last_index_in_histogram == 0) {
									hot_region_last_index_in_histogram = (unsigned int)(trace_lpas_sorted_histogram.size());
								}
								std::pair<int, LPA_type> entry((is_hot_address ? 1000 : 1), lpa);
								trace_lpas_sorted_histogram.insert(entry);
							}
						} else {
							lpa_set_for_preconditioning[lpa] = access_status_bitmap | lpa_set_for_preconditioning[lpa];
						}
					}
				}
			} else {
				//Step 1-1: Read LPAs are preferred for steady-state since each read should be written before the actual access
				for (auto itr = stat->Write_read_shared_addresses.begin(); itr != stat->Write_read_shared_addresses.end(); itr++) {
					LPA_type lpa = (*itr);
					if (lpa_set_for_preconditioning.size() < no_of_logical_pages_in_steadystate) {
						lpa_set_for_preconditioning[lpa] = stat->Write_address_access_pattern[lpa].Accessed_sub_units | stat->Read_address_access_pattern[lpa].Accessed_sub_units;
					} else {
						break;
					}
				}

				for (auto itr = stat->Read_address_access_pattern.begin(); itr != stat->Read_address_access_pattern.end(); itr++) {
					LPA_type lpa = (*itr).first;
					if (lpa_set_for_preconditioning.size() < no_of_logical_pages_in_steadystate) {
						if (lpa_set_for_preconditioning.find(lpa) == lpa_set_for_preconditioning.end()) {
							lpa_set_for_preconditioning[lpa] = stat->Read_address_access_pattern[lpa].Accessed_sub_units;
						}
					}
					else {
						break;
					}
				}

				//Step 1-2: if the read LPAs are not enough for steady-state, then fill the lpa_set_for_preconditioning using write LPAs
				for (auto itr = stat->Write_address_access_pattern.begin(); itr != stat->Write_address_access_pattern.end(); itr++) {
					LPA_type lpa = (*itr).first;
					if (lpa_set_for_preconditioning.size() < no_of_logical_pages_in_steadystate) {
						if (lpa_set_for_preconditioning.find(lpa) == lpa_set_for_preconditioning.end()) {
							lpa_set_for_preconditioning[lpa] = stat->Write_address_access_pattern[lpa].Accessed_sub_units;
						}
					}
					std::pair<int, LPA_type> entry((*itr).second.Access_count, lpa);
					trace_lpas_sorted_histogram.insert(entry);
				}

				//Step 1-3: Determine the address distribution type of the input trace
				stat->Address_distribution_type = Utils::Address_Distribution_Type::RANDOM_HOTCOLD;//Initially assume that the trace has hot/cold access pattern
				
				//First check if there are enough number of write requests in the workload to make a statistically correct decision, if not, MQSim assumes the workload has a uniform access pattern
				if (stat->Write_address_access_pattern.size() > STATISTICALLY_SUFFICIENT_WRITES_FOR_PRECONDITIONING) {
					int hot_region_write_count = 0;
					int prev_value = (*trace_lpas_sorted_histogram.begin()).first;
					double f_temp = 0;
					double r_temp = 0;
					double step = 0.01;
					double next_milestone = 0.01;
					double prev_r = 0.0;
					for (auto itr = trace_lpas_sorted_histogram.begin(); itr != trace_lpas_sorted_histogram.end(); itr++) {
						hot_region_last_index_in_histogram++;
						hot_region_write_count += (*itr).first;

						f_temp = double(hot_region_last_index_in_histogram) / double(trace_lpas_sorted_histogram.size());
						r_temp = double(hot_region_write_count) / double(stat->Total_accessed_lbas);

						if (f_temp >= next_milestone) {
							if ((r_temp - prev_r) < step) {
								r_temp = prev_r;
								f_temp = next_milestone - step;
								break;
							}
							prev_r = r_temp;
							next_milestone += step;
						}
							
						prev_value = (*itr).first;
					}

					if ((r_temp > MIN_HOT_REGION_TRAFFIC_RATIO) && ((r_temp / f_temp) > HOT_REGION_METRIC)) {
						stat->Ratio_of_hot_addresses_to_whole_working_set = f_temp;
						stat->Ratio_of_traffic_accessing_hot_region = r_temp;
					} else {
						stat->Address_distribution_type = Utils::Address_Distribution_Type::RANDOM_UNIFORM;
					}
				} else {
					stat->Address_distribution_type = Utils::Address_Distribution_Type::RANDOM_UNIFORM;
				}

				Utils::RandomGenerator* random_address_generator = new Utils::RandomGenerator(preconditioning_seed++);
				unsigned int size = stat->Average_request_size_sector;
				LHA_type start_LHA = 0;
				
				//Step 1-4: If both read and write LPAs are not enough for preconditioning flash storage space, then fill the remaining space
				while (lpa_set_for_preconditioning.size() < no_of_logical_pages_in_steadystate) {
					start_LHA = random_address_generator->Uniform_ulong(min_lha, max_lha);
					unsigned int handled_sectors_count = 0;
					LHA_type lsa = start_LHA;
					unsigned int transaction_size = 0;
					while (handled_sectors_count < size) {
						if (lsa < min_lha || lsa > max_lha) {
							lsa = min_lha + (lsa % (max_lha - min_lha + 1));
						}
						LHA_type internal_lsa = lsa - min_lha;

						transaction_size = page_size_in_sectors - (unsigned int)(internal_lsa % page_size_in_sectors);
						if (handled_sectors_count + transaction_size >= size) {
							transaction_size = size - handled_sectors_count;
						}

						LPA_type lpa = Convert_host_logical_address_to_device_address(internal_lsa);
						page_status_type access_status_bitmap = Find_NVM_subunit_access_bitmap(internal_lsa);

						if (lpa_set_for_preconditioning.find(lpa) != lpa_set_for_preconditioning.end()) {
							lpa_set_for_preconditioning[lpa] = access_status_bitmap;
						} else {
							lpa_set_for_preconditioning[lpa] = access_status_bitmap | lpa_set_for_preconditioning[lpa];
						}

						lsa = lsa + transaction_size;
						handled_sectors_count += transaction_size;
					}
				}
			}//else of if (stat->Type == Utils::Workload_Type::SYNTHETIC)
			
			//Step 2: Determine the probability distribution function of valid pages in blocks, in the steady-state.
			//Note: if hot/cold separation is required, then the following estimations should be changed according to Van Houtd's paper in Performance Evaluation 2014.
			std::vector<double> steadystate_block_status_probability;//The probability distribution function of the number of valid pages in a block in the steadystate
			double rho = stat->Initial_occupancy_ratio * (1 - over_provisioning_ratio) / (1 - double(GC_and_WL_Unit->Get_minimum_number_of_free_pages_before_GC()) / block_no_per_plane);
			switch (decision_dist_type) {
			case Utils::Address_Distribution_Type::RANDOM_HOTCOLD://Estimate the steady-state of the hot/cold traffic based on the steady-state of the uniform traffic
			{
				double r_to_f_ratio = std::sqrt(double(stat->Ratio_of_traffic_accessing_hot_region) / double(stat->Ratio_of_hot_addresses_to_whole_working_set));
				switch (GC_and_WL_Unit->Get_gc_policy()) {
					case GC_Block_Selection_Policy_Type::GREEDY://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					case GC_Block_Selection_Policy_Type::FIFO://Could be estimated with greedy for large page_no_per_block values, as mentioned in //Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(Utils::Combination_count(page_no_per_block, i) * std::pow(rho, i) * std::pow(1 - rho, page_no_per_block - i));
						}
						Utils::Euler_estimation(steadystate_block_status_probability, page_no_per_block, rho, 30, 0.001, 0.0000000001, 10000);//As specified in the SIGMETRICS 2013 paper, a larger value for d-choices (the name of RGA in Van Houdt's paper) will lead to results close to greedy. We use d=30 to estimate steady-state of the greedy policy with that of d-chioces.
						break;
					}
					case GC_Block_Selection_Policy_Type::RGA://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(Utils::Combination_count(page_no_per_block, i) * std::pow(rho, i) * std::pow(1 - rho, page_no_per_block - i));
						}
						Utils::Euler_estimation(steadystate_block_status_probability, page_no_per_block, rho, GC_and_WL_Unit->Get_GC_policy_specific_parameter(), 0.001, 0.0000000001, 10000);
						break;
					}
					case GC_Block_Selection_Policy_Type::RANDOM:
					case GC_Block_Selection_Policy_Type::RANDOM_P://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(rho / (rho + std::pow(1 - rho, i)));
							for (unsigned int j = i + 1; j <= page_no_per_block; j++) {
								steadystate_block_status_probability[i] *= ((1 - rho) * j) / (rho + (1 - rho) * j);
							}
						}
						for (int i = page_no_per_block; i > 0; i--) {
							steadystate_block_status_probability[i] = steadystate_block_status_probability[i] - steadystate_block_status_probability[i - 1];
						}
						break;
					}
					case GC_Block_Selection_Policy_Type::RANDOM_PP://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						//initialize the pdf values 
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(0);
						}

						double rho = stat->Initial_occupancy_ratio * (1 - over_provisioning_ratio);
						double S_rho_b = 0;
						for (unsigned int j = GC_and_WL_Unit->Get_GC_policy_specific_parameter() + 1; j <= page_no_per_block; j++) {
							S_rho_b += 1.0 / double(j);
						}
						double a_r = page_no_per_block - GC_and_WL_Unit->Get_GC_policy_specific_parameter() - page_no_per_block * S_rho_b;
						double b_r = rho * S_rho_b + 1 - rho;
						double c_r = -1 * rho / page_no_per_block;
						double mu_b = (-1 * b_r + std::sqrt(b_r * b_r - 4 * a_r * c_r)) / (2 * a_r);//assume always rho < 1 - 1/b
						for (int i = page_no_per_block; i >= 0; i--) {
							if (i <= int(GC_and_WL_Unit->Get_GC_policy_specific_parameter())) {
								steadystate_block_status_probability[i] = ((i + 1) * steadystate_block_status_probability[i + 1])
									/ (i + (rho / (1 - rho - mu_b * (page_no_per_block * S_rho_b - page_no_per_block + GC_and_WL_Unit->Get_GC_policy_specific_parameter()))));
							}
							else if (i < int(page_no_per_block)) {
								steadystate_block_status_probability[i] = double(page_no_per_block * mu_b) / double(i);
							} else {
								steadystate_block_status_probability[i] = mu_b;
							}
						}
						break;
					}
				}

				double average_page_no_per_block = 0;

				std::vector<double> steadystate_block_status_probability_temp;
				for (int i = 0; i < int(page_no_per_block) + 1; i++) {
					steadystate_block_status_probability_temp.push_back(steadystate_block_status_probability[i]);
					average_page_no_per_block += steadystate_block_status_probability[i] * i;
				}

				for (int i = 0; i < int(page_no_per_block) + 1; i++) {
					int phi_index = int((double(i) - average_page_no_per_block) * r_to_f_ratio);
					if (phi_index < 0 || phi_index >= int(page_no_per_block)) {
						steadystate_block_status_probability[i] = 0;
					}
					else {
						steadystate_block_status_probability[i] = r_to_f_ratio * steadystate_block_status_probability_temp[phi_index];
					}
				}
				double sum = 0;
				for (unsigned int i = 0; i <= page_no_per_block; i++) {
					sum += steadystate_block_status_probability[i];
				}
				for (unsigned int i = 0; i <= page_no_per_block; i++) {
					steadystate_block_status_probability[i] /= sum;
				}

				break;
			}
			case Utils::Address_Distribution_Type::STREAMING://A simple estimation based on: "Stochastic Modeling of Large-Scale Solid-State Storage Systems: Analysis, Design Tradeoffs and Optimization", SIGMETRICS 2013
				for (unsigned int i = 0; i <= page_no_per_block; i++) {
					if( i == 0) {
						steadystate_block_status_probability.push_back(1 - rho);
					} else if(i == page_no_per_block) {
						steadystate_block_status_probability.push_back(rho);
					} else {
						steadystate_block_status_probability.push_back(0);
					}
				}

				//None of the GC policies change the the status of blocks in the steady state assuming over-provisioning ratio is always greater than 0
				switch (GC_and_WL_Unit->Get_gc_policy()) {
					case GC_Block_Selection_Policy_Type::GREEDY:
					case GC_Block_Selection_Policy_Type::RANDOM_PP:
					case GC_Block_Selection_Policy_Type::RGA:
					case GC_Block_Selection_Policy_Type::FIFO:
					case GC_Block_Selection_Policy_Type::RANDOM:
					case GC_Block_Selection_Policy_Type::RANDOM_P:
						break;
				}
				break;
			case Utils::Address_Distribution_Type::RANDOM_UNIFORM:
			{
				switch (GC_and_WL_Unit->Get_gc_policy()) {
					case GC_Block_Selection_Policy_Type::GREEDY://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					case GC_Block_Selection_Policy_Type::FIFO://Could be estimated with greedy for large page_no_per_block values, as mentioned in //Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(Utils::Combination_count(page_no_per_block, i) * std::pow(rho, i) * std::pow(1 - rho, page_no_per_block - i));
						}
						Utils::Euler_estimation(steadystate_block_status_probability, page_no_per_block, rho, 30, 0.001, 0.0000000001, 10000);//As specified in the SIGMETRICS 2013 paper, a larger value for d-choices (the name of RGA in Van Houdt's paper) will lead to results close to greedy. We use d=30 to estimate steady-state of the greedy policy with that of d-chioces.
						break;
					}
					case GC_Block_Selection_Policy_Type::RGA://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(Utils::Combination_count(page_no_per_block, i) * std::pow(rho, i) * std::pow(1 - rho, page_no_per_block - i));
						}
						Utils::Euler_estimation(steadystate_block_status_probability, page_no_per_block, rho, GC_and_WL_Unit->Get_GC_policy_specific_parameter(), 0.001, 0.0000000001, 10000);
						break;
					}
					case GC_Block_Selection_Policy_Type::RANDOM:
					case GC_Block_Selection_Policy_Type::RANDOM_P://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(rho / (rho + std::pow(1 - rho, i)));
							for (unsigned int j = i + 1; j <= page_no_per_block; j++) {
								steadystate_block_status_probability[i] *= ((1 - rho) * j) / (rho + (1 - rho) * j);
							}
						}
						for (int i = page_no_per_block; i > 0; i--) {
							steadystate_block_status_probability[i] = steadystate_block_status_probability[i] - steadystate_block_status_probability[i - 1];
						}
						break;
					}
					case GC_Block_Selection_Policy_Type::RANDOM_PP://Based on: B. Van Houdt, "A mean field model for a class of garbage collection algorithms in flash-based solid state drives", SIGMETRICS 2013.
					{
						//initialize the pdf values 
						for (unsigned int i = 0; i <= page_no_per_block; i++) {
							steadystate_block_status_probability.push_back(0);
						}
						
						double rho = stat->Initial_occupancy_ratio * (1 - over_provisioning_ratio);
						double S_rho_b = 0;
						for (unsigned int j = GC_and_WL_Unit->Get_GC_policy_specific_parameter() + 1; j <= page_no_per_block; j++) {
							S_rho_b += 1.0 / double(j);
						}
						double a_r = page_no_per_block - GC_and_WL_Unit->Get_GC_policy_specific_parameter() - page_no_per_block * S_rho_b;
						double b_r = rho * S_rho_b + 1 - rho;
						double c_r = -1 * rho / page_no_per_block;
						double mu_b = (-1 * b_r + std::sqrt(b_r * b_r - 4 * a_r * c_r)) / (2 * a_r);//assume always rho < 1 - 1/b
						for (int i = page_no_per_block; i >= 0 ; i--) {
							if (i <= int(GC_and_WL_Unit->Get_GC_policy_specific_parameter())) {
								steadystate_block_status_probability[i] = ((i + 1) * steadystate_block_status_probability[i + 1])
									/ (i + (rho / (1 - rho - mu_b * (page_no_per_block * S_rho_b - page_no_per_block + GC_and_WL_Unit->Get_GC_policy_specific_parameter()))));
							}
							else if (i < int(page_no_per_block)) {
								steadystate_block_status_probability[i] = double(page_no_per_block * mu_b) / double(i);
							} else {
								steadystate_block_status_probability[i] = mu_b;
							}
						}
						break;
					}
				}
				break;
			}
			default:
				PRINT_ERROR("Unhandled address distribution type in FTL's preconditioning function.")
			}

			//Step 3: Distribute LPAs over the entire flash space
			//MQSim assigns PPAs to LPAs based on the estimated steadystate status of blocks, assuming that there is no hot/cold data separation.
			double sum = 0;

			//Check if probability distribution is correct
			for (unsigned int i = 0; i <= page_no_per_block; i++) {
				sum += steadystate_block_status_probability[i];
			}

			//Due to some precision errors the sum may not be exactly equal to 1
			if (sum > 1.001 || sum < 0.99) {
				PRINT_ERROR("Wrong probability distribution function for the number of valid pages in flash blocks in the steady-state! It is not safe to continue preconditioning!")
			}
			Address_Mapping_Unit->Allocate_address_for_preconditioning(stat->Stream_id, lpa_set_for_preconditioning, steadystate_block_status_probability);

			//Step 4: Touch the LPAs and bring them to CMT to warmup address mapping unit
			if (!Address_Mapping_Unit->Is_ideal_mapping_table()) {
				//Step 4-1: Determine how much share of the entire CMT should be filled based on the flow arrival rate and access pattern
				unsigned int no_of_entries_in_cmt = 0;
				LPA_type min_LPA = Convert_host_logical_address_to_device_address(stat->Min_LHA);
				LPA_type max_LPA = Convert_host_logical_address_to_device_address(stat->Max_LHA);

				switch (Address_Mapping_Unit->Get_CMT_sharing_mode()) {
					case CMT_Sharing_Mode::SHARED: {
						double flow_rate = 0;
						if (stat->Type == Utils::Workload_Type::SYNTHETIC) {
							switch (stat->generator_type) {
								case Utils::Request_Generator_Type::BANDWIDTH:
									flow_rate = 1.0 / double(stat->Average_inter_arrival_time_nano_sec) * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
									break;
								case Utils::Request_Generator_Type::QUEUE_DEPTH:
								{
									sim_time_type max_arrival_time = sim_time_type(stat->Read_ratio * double(avg_flash_read_latency) + (1 - stat->Read_ratio) * double(avg_flash_program_latency));
									double avg_arrival_time = double(max_arrival_time) / double(stat->Request_queue_depth);
									flow_rate = 1.0 / avg_arrival_time * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
									break;
								}
								default:
									PRINT_ERROR("Unknown request type generator in the FTL preconditioning function.")
							}
						} else {
							flow_rate = 1.0 / double(stat->Average_inter_arrival_time_nano_sec) * SIM_TIME_TO_SECONDS_COEFF * stat->Average_request_size_sector;
						}

						no_of_entries_in_cmt = overall_rate > 0 ? (unsigned int)(double(flow_rate) / double(overall_rate) * Address_Mapping_Unit->Get_cmt_capacity()) : 0;
						break;
					}
					case CMT_Sharing_Mode::EQUAL_SIZE_PARTITIONING:
						no_of_entries_in_cmt = (unsigned int)(1.0 / double(workload_stats.size()) * Address_Mapping_Unit->Get_cmt_capacity());
						if (max_LPA - min_LPA + 1 < LPA_type(no_of_entries_in_cmt)) {
							no_of_entries_in_cmt = (unsigned int)(max_LPA - min_LPA + 1);
						}
						break;
					default:
						PRINT_ERROR("Unknown mapping table sharing mode in the FTL preconditioning function.")
				}

				// Only initialized LPAs can warm the CMT. Bound the target before
				// sampling; tiny/empty caches must never divide by zero or step past end.
				no_of_entries_in_cmt = static_cast<unsigned int>(std::min<std::size_t>(
					no_of_entries_in_cmt, lpa_set_for_preconditioning.size()));
				std::vector<LPA_type> candidates;
				std::unordered_set<LPA_type> selected;
				const auto bring = [&](LPA_type lpa) {
					if (selected.size() < no_of_entries_in_cmt && selected.insert(lpa).second)
						Address_Mapping_Unit->Bring_to_CMT_for_preconditioning(stat->Stream_id, lpa);
				};
				if (decision_dist_type == Utils::Address_Distribution_Type::STREAMING) {
					if (no_of_entries_in_cmt != 0) {
						const LPA_type first = Convert_host_logical_address_to_device_address(stat->First_Accessed_Address);
						auto it = lpa_set_for_preconditioning.lower_bound(first);
						while (selected.size() < no_of_entries_in_cmt) {
							if (it == lpa_set_for_preconditioning.begin()) it = lpa_set_for_preconditioning.end();
							--it;
							bring(it->first);
						}
					}
				} else {
					if (decision_dist_type == Utils::Address_Distribution_Type::RANDOM_HOTCOLD) {
						const unsigned int hot_target = std::min(no_of_entries_in_cmt,
							static_cast<unsigned int>(stat->Ratio_of_hot_addresses_to_whole_working_set * no_of_entries_in_cmt));
						unsigned int index = 0;
						for (const auto& entry : trace_lpas_sorted_histogram) {
							if (index++ >= hot_region_last_index_in_histogram || selected.size() >= hot_target) break;
							if (lpa_set_for_preconditioning.count(entry.second)) bring(entry.second);
						}
					}
					for (const auto& entry : lpa_set_for_preconditioning)
						if (!selected.count(entry.first)) candidates.push_back(entry.first);
					// Partial Fisher-Yates sampling without replacement. Every index
					// is bounded by the remaining initialized candidates.
					for (std::size_t i = 0; i < candidates.size() && selected.size() < no_of_entries_in_cmt; ++i) {
						const std::size_t next = random_generator.Uniform_uint(static_cast<unsigned int>(i),
							static_cast<unsigned int>(candidates.size() - 1));
						std::swap(candidates[i], candidates[next]);
						bring(candidates[i]);
					}
				}
			}
		}
	}
	
	void FTL::Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter)
	{
		std::string tmp = name_prefix + ".FTL";
		xmlwriter.Write_start_element_tag(tmp);

		std::string attr = "Issued_Flash_Read_CMD";
		std::string val = std::to_string(Stats::IssuedReadCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Interleaved_Read_CMD";
		val = std::to_string(Stats::IssuedInterleaveReadCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Multiplane_Read_CMD";
		val = std::to_string(Stats::IssuedMultiplaneReadCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Copyback_Read_CMD";
		val = std::to_string(Stats::IssuedCopybackReadCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Multiplane_Copyback_Read_CMD";
		val = std::to_string(Stats::IssuedMultiplaneCopybackReadCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Program_CMD";
		val = std::to_string(Stats::IssuedProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Interleaved_Program_CMD";
		val = std::to_string(Stats::IssuedInterleaveProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Multiplane_Program_CMD";
		val = std::to_string(Stats::IssuedMultiplaneProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Interleaved_Multiplane_Program_CMD";
		val = std::to_string(Stats::IssuedInterleaveMultiplaneProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Copyback_Program_CMD";
		val = std::to_string(Stats::IssuedCopybackProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Multiplane_Copyback_Program_CMD";
		val = std::to_string(Stats::IssuedMultiplaneCopybackProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Erase_CMD";
		val = std::to_string(Stats::IssuedEraseCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Interleaved_Erase_CMD";
		val = std::to_string(Stats::IssuedInterleaveEraseCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Multiplane_Erase_CMD";
		val = std::to_string(Stats::IssuedMultiplaneEraseCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Interleaved_Multiplane_Erase_CMD";
		val = std::to_string(Stats::IssuedInterleaveMultiplaneEraseCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Suspend_Program_CMD";
		val = std::to_string(Stats::IssuedSuspendProgramCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Suspend_Erase_CMD";
		val = std::to_string(Stats::IssuedSuspendEraseCMD);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Read_CMD_For_Mapping";
		val = std::to_string(Stats::Total_flash_reads_for_mapping);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Issued_Flash_Program_CMD_For_Mapping";
		val = std::to_string(Stats::Total_flash_writes_for_mapping);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Hits";
		val = std::to_string(Stats::CMT_hits);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Hits_For_Read";
		val = std::to_string(Stats::readTR_CMT_hits);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Hits_For_Write";
		val = std::to_string(Stats::writeTR_CMT_hits);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Misses";
		val = std::to_string(Stats::CMT_miss);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Misses_For_Read";
		val = std::to_string(Stats::readTR_CMT_miss);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "CMT_Misses_For_Write";
		val = std::to_string(Stats::writeTR_CMT_miss);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Total_CMT_Queries";
		val = std::to_string(Stats::total_CMT_queries);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Total_CMT_Queries_For_Reads";
		val = std::to_string(Stats::total_readTR_CMT_queries);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Total_CMT_Queries_For_Writes";
		val = std::to_string(Stats::total_writeTR_CMT_queries);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Total_GC_Executions";
		val = std::to_string(Stats::Total_gc_executions);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Average_Page_Movement_For_GC";
		val = std::to_string(Stats::Total_gc_executions ? double(Stats::Total_page_movements_for_gc) / double(Stats::Total_gc_executions) : 0.0);
		xmlwriter.Write_attribute_string_inline(attr, val);
		xmlwriter.Write_attribute_string_inline("Average_Page_Movement_For_GC_Valid", Stats::Total_gc_executions ? "true" : "false");

		attr = "Total_WL_Executions";
		val = std::to_string(Stats::Total_wl_executions);
		xmlwriter.Write_attribute_string_inline(attr, val);

		attr = "Average_Page_Movement_For_WL";
		val = std::to_string(Stats::Total_wl_executions ? double(Stats::Total_page_movements_for_wl) / double(Stats::Total_wl_executions) : 0.0);
		xmlwriter.Write_attribute_string_inline(attr, val);
		xmlwriter.Write_attribute_string_inline("Average_Page_Movement_For_WL_Valid", Stats::Total_wl_executions ? "true" : "false");

		xmlwriter.Write_end_element_tag();
		Report_runtime_accounting_in_XML(name_prefix, xmlwriter);
	}

	namespace
	{
		void Write_count(Utils::XmlWriter& xml, const std::string& name, std::uint64_t value)
		{
			xml.Write_attribute_string(name, std::to_string(value));
		}

		void Write_ratio(Utils::XmlWriter& xml, const std::string& name,
			std::uint64_t numerator, std::uint64_t denominator, bool available = true)
		{
			xml.Write_start_element_tag(name);
			xml.Write_attribute_string_inline("Numerator", std::to_string(numerator));
			xml.Write_attribute_string_inline("Denominator", std::to_string(denominator));
			const bool valid = available && denominator != 0;
			xml.Write_attribute_string_inline("Valid", valid ? "true" : "false");
			std::ostringstream value;
			value.imbue(std::locale::classic());
			value << std::setprecision(17) << (valid ? double(numerator) / double(denominator) : 0.0);
			xml.Write_attribute_string_inline("Value", value.str());
			xml.Write_end_element_tag();
		}

		void Write_programs(Utils::XmlWriter& xml, const std::string& name, const Program_Accounting& programs)
		{
			xml.Write_start_element_tag(name);
			xml.Write_attribute_string_inline("Completed_Page_Programs", std::to_string(programs.Pages));
			xml.Write_attribute_string_inline("Completed_Full_Page_Bytes", std::to_string(programs.Bytes));
			xml.Write_end_element_tag();
		}

		void Write_victims(Utils::XmlWriter& xml, const std::string& name, const Victim_Accounting& victims)
		{
			xml.Write_open_tag(name);
			Write_count(xml, "Selected_Blocks", victims.Selected_blocks);
			Write_count(xml, "Valid_Pages_At_Selection", victims.Valid_pages_at_selection);
			Write_count(xml, "Invalid_Pages_At_Selection", victims.Invalid_pages_at_selection);
			Write_count(xml, "Completed_Erases", victims.Completed_erases);
			Write_count(xml, "Net_Reclaimed_Invalid_Pages_After_Erase", victims.Reclaimed_invalid_pages);
			Write_count(xml, "Gross_Erased_Source_Pages", victims.Erased_source_pages);
			xml.Write_close_tag();
		}
	}

	void FTL::Report_runtime_accounting_in_XML(const std::string& name_prefix, Utils::XmlWriter& xml) const
	{
		xml.Write_open_tag(name_prefix + ".FTL.Temperature_Placement");
		xml.Write_open_tag("Policy");
		xml.Write_attribute_string("Temperature_Aware_Placement_Enabled", Is_temperature_aware_placement_enabled() ? "true" : "false");
		Write_count(xml, "Temperature_History_Window_Size", configured_history_window_size);
		Write_count(xml, "Temperature_Warm_Threshold", configured_warm_threshold);
		Write_count(xml, "Temperature_Hot_Threshold", configured_hot_threshold);
		Write_count(xml, "Streams", temperature_stream_count);
		xml.Write_attribute_string("History_Unit", "last_N_host_page_write_observations_per_stream_deduplicated_within_each_request");
		xml.Write_close_tag();
		xml.Write_open_tag("Measurement_Semantics");
		xml.Write_attribute_string("Host_Volume_Event", "original_host_write_arrival_before_cache_processing");
		xml.Write_attribute_string("Placement_Event", "successful_physical_data_destination_allocation");
		xml.Write_attribute_string("Physical_Volume_Event", "completed_NAND_program_full_data_page_bytes_excluding_OOB");
		xml.Write_attribute_string("Preconditioning", "excluded_from_runtime_counters");
		xml.Write_attribute_string("Temperature_Counts", "policy_decisions_not_classifier_accuracy");
		xml.Write_attribute_string("Drain_Verified", measurement_drain_verified ? "true" : "false");
		xml.Write_attribute_string("Endpoint_Caveat", "buffered_or_in_flight_writes_can_understate_WAF_at_an_undrained_endpoint");
		xml.Write_attribute_string("Pending_Work_Coverage", "cache_dirty_and_writeback_pages_DRAM_and_host_cache_waits_CMT_dirty_and_reserved_entries_mapping_waits_barriers_scheduler_reads_programs_erases_GC_checks_PHY_idle");
		xml.Write_attribute_string("GC_Copied_Pages_Event", "existing_GC_page_movements_scheduled_not_necessarily_completed_at_endpoint_includes_mapping");
		xml.Write_attribute_string("GC_Execution_Event", "existing_GC_movement_execution_started_not_completed_erase");
		xml.Write_close_tag();

		const char* temperatures[] = {"COLD", "WARM", "HOT", "UNCLASSIFIED"};
		xml.Write_open_tag("Measurement_Endpoint");
		xml.Write_attribute_string("Drain_Requested", measurement_drain_requested ? "true" : "false");
		xml.Write_attribute_string("Drain_Verified", measurement_drain_verified ? "true" : "false");
		xml.Write_attribute_string("Protocol", "finite_host_completion_serial_data_flush_mapping_flush_and_storage_quiescence");
		Write_count(xml, "Drain_Start_Time_Nanoseconds", measurement_drain_start);
		Write_count(xml, "Drain_End_Time_Nanoseconds", measurement_drain_end);
		Write_count(xml, "Data_Flush_Pages_Submitted", drain_data_flushes);
		Write_count(xml, "Mapping_Flush_Pages_Submitted", drain_mapping_flushes);
		Write_count(xml, "Physical_Programmed_Bytes_At_Drain_Start", drain_initial_programmed_bytes);
		Write_count(xml, "Physical_Programmed_Bytes_During_Drain", measurement_drain_requested
			? runtime_accounting.Total_programmed_bytes() - drain_initial_programmed_bytes : 0);
		const auto write_pending = [&xml](const char* name, const Endpoint_Pending_Work& state) {
			xml.Write_open_tag(name);
			xml.Write_attribute_string("Cache_Snapshot_Available", state.Cache.Available ? "true" : "false");
			xml.Write_attribute_string("Mapping_Snapshot_Available", state.Mapping.Available ? "true" : "false");
			xml.Write_attribute_string("PHY_Idle", state.PHY_idle ? "true" : "false");
			Write_count(xml, "Dirty_Data_Cache_Pages", state.Cache.Dirty_pages);
			Write_count(xml, "Cache_Writeback_Pages", state.Cache.Writeback_pages);
			Write_count(xml, "Cache_DRAM_Transfers", state.Cache.DRAM_transfers);
			Write_count(xml, "Cache_Waiting_Host_Requests", state.Cache.Waiting_requests);
			Write_count(xml, "Cache_Backpressure_Sectors", state.Cache.Backpressure_sectors);
			Write_count(xml, "Dirty_CMT_Entries", state.Mapping.Dirty_entries);
			Write_count(xml, "Reserved_CMT_Entries", state.Mapping.Reserved_entries);
			Write_count(xml, "Mapping_Waiting_Transactions", state.Mapping.Waiting_transactions);
			Write_count(xml, "Mapping_Operations", state.Mapping.Mapping_operations);
			Write_count(xml, "Mapping_Barriers", state.Mapping.Barriers);
			Write_count(xml, "Pending_Read_Pages", state.Reads);
			Write_count(xml, "Pending_Program_Pages", state.Programs);
			Write_count(xml, "Pending_Erase_Blocks", state.Erases);
			Write_count(xml, "Capacity_Waiting_Transactions", state.Capacity_waits);
			Write_count(xml, "Scheduler_Transactions", state.Scheduler_transactions);
			Write_count(xml, "Pending_GC_Checks", state.GC_checks);
			xml.Write_close_tag();
		};
		write_pending("At_Drain_Start", drain_initial_pending);
		write_pending("At_Report", Get_endpoint_pending_work());
		xml.Write_close_tag();
		for (unsigned int scope = 0; scope <= temperature_stream_count; ++scope) {
			const bool overall = scope == 0;
			const stream_id_type stream = static_cast<stream_id_type>(overall ? 0 : scope - 1);
			const auto& counters = overall ? Get_runtime_accounting() : Get_runtime_accounting(stream);
			const auto gauges = overall ? Get_runtime_gauges() : Get_runtime_gauges(stream);
			const auto& frontiers = gauges.Frontiers;
			xml.Write_open_tag(overall ? "Overall" : "Stream");
			if (!overall) Write_count(xml, "Stream_ID", stream);
			Write_count(xml, "Host_Write_Arrival_Requests", counters.Host_write_requests);
			Write_count(xml, "Host_Write_Arrival_Sectors", counters.Host_write_sectors);
			Write_count(xml, "Host_Write_Arrival_Bytes", counters.Host_write_bytes);
			Write_count(xml, "Host_Page_Write_Observations", counters.Host_page_write_observations);
			Write_programs(xml, "User_And_Cache_Data_Programs", counters.User_data_programs);
			Write_programs(xml, "GC_And_WL_Data_Programs", counters.Relocation_data_programs);
			Write_programs(xml, "All_Mapping_Programs", counters.Mapping_programs);
			Write_programs(xml, "Relocation_Mapping_Programs_Subset", counters.Relocation_mapping_programs);
			Write_ratio(xml, "Total_WAF_Completed_Physical_Bytes_Per_Host_Arrival_Byte", counters.Total_programmed_bytes(), counters.Host_write_bytes);
			Write_ratio(xml, "Data_Only_WAF_Completed_Data_Bytes_Per_Host_Arrival_Byte", counters.Data_programmed_bytes(), counters.Host_write_bytes);
			Write_count(xml, "Synthesized_First_Read_Initializations", counters.Synthesized_read_initializations);
			Write_count(xml, "Classifier_History_Observations_Current", gauges.Classifier_history_observations);
			Write_count(xml, "Classifier_Tracked_Pages_Current", gauges.Classifier_tracked_pages);
			Write_count(xml, "Open_Frontier_Blocks_Current", frontiers.Open_blocks());
			Write_count(xml, "Open_Frontier_Unused_Pages_Current", frontiers.Unused_pages());
			Write_count(xml, "Open_Frontier_Unused_Data_Capacity_Bytes_Current", frontiers.Unused_pages() * static_cast<std::uint64_t>(page_size_in_sectors) * SECTOR_SIZE_IN_BYTE);
			Write_count(xml, "Translation_Open_Frontier_Blocks_Current", frontiers.Translation_open_blocks);
			Write_count(xml, "Translation_Frontier_Unused_Pages_Current", frontiers.Translation_unused_pages);
			const bool movement_available = overall || stream < MAX_SUPPORT_STREAMS;
			const std::uint64_t executions = overall ? Stats::Total_gc_executions : (movement_available ? Stats::Total_gc_executions_per_stream[stream] : 0);
			const std::uint64_t copies = overall ? Stats::Total_page_movements_for_gc : (movement_available ? Stats::Total_gc_page_movements_per_stream[stream] : 0);
			std::uint64_t reclaimed = counters.GC_mapping_victims.Reclaimed_invalid_pages;
			std::uint64_t user_placements = 0, relocation_placements = 0;
			for (std::size_t bucket = 0; bucket < ACCOUNTING_TEMPERATURE_BUCKETS; ++bucket) {
				reclaimed += counters.GC_data_victims[bucket].Reclaimed_invalid_pages;
				user_placements += counters.User_data_placements[bucket];
				relocation_placements += counters.Relocation_data_placements[bucket];
			}
			xml.Write_attribute_string("Legacy_GC_Movement_Counters_Available", movement_available ? "true" : "false");
			Write_ratio(xml, "GC_Copied_Pages_Per_GC_Execution", copies, executions, movement_available);
			Write_ratio(xml, "GC_Copied_Pages_Per_Reclaimed_Invalid_Page", copies, reclaimed, movement_available);
			Write_count(xml, "WL_Executions", overall ? Stats::Total_wl_executions : (movement_available ? Stats::Total_wl_executions_per_stream[stream] : 0));
			Write_count(xml, "WL_Copied_Pages", overall ? Stats::Total_page_movements_for_wl : (movement_available ? Stats::Total_wl_page_movements_per_stream[stream] : 0));
			Write_victims(xml, "GC_Mapping_Victims", counters.GC_mapping_victims);
			Write_victims(xml, "WL_Mapping_Victims", counters.WL_mapping_victims);
			for (std::size_t bucket = 0; bucket < ACCOUNTING_TEMPERATURE_BUCKETS; ++bucket) {
				xml.Write_open_tag(temperatures[bucket]);
				Write_ratio(xml, "User_Placement_Distribution", counters.User_data_placements[bucket], user_placements);
				Write_ratio(xml, "Relocation_Placement_Distribution", counters.Relocation_data_placements[bucket], relocation_placements);
				Write_programs(xml, "User_Data_Programs", counters.User_programs_by_temperature[bucket]);
				Write_programs(xml, "Relocation_Data_Programs", counters.Relocation_programs_by_temperature[bucket]);
				Write_count(xml, "User_Open_Frontier_Blocks_Current", frontiers.User_open_blocks[bucket]);
				Write_count(xml, "User_Frontier_Unused_Pages_Current", frontiers.User_unused_pages[bucket]);
				Write_count(xml, "Relocation_Open_Frontier_Blocks_Current", frontiers.Relocation_open_blocks[bucket]);
				Write_count(xml, "Relocation_Frontier_Unused_Pages_Current", frontiers.Relocation_unused_pages[bucket]);
				Write_victims(xml, "GC_Data_Victims", counters.GC_data_victims[bucket]);
				Write_victims(xml, "WL_Data_Victims", counters.WL_data_victims[bucket]);
				xml.Write_close_tag();
			}
			xml.Write_open_tag("Known_Pending_Physical_Work");
			xml.Write_attribute_string("Snapshot_Available", BlockManager ? "true" : "false");
			Write_count(xml, "Deferred_Data_Allocation_Transactions", Address_Mapping_Unit
				? Address_Mapping_Unit->Get_pending_capacity_transaction_count(overall ? -1 : static_cast<int>(stream)) : 0);
			const auto pending = BlockManager ? BlockManager->Get_pending_physical_work(overall ? -1 : static_cast<int>(stream)) : Pending_Physical_Work();
			Write_count(xml, "Allocated_Data_Programs_Awaiting_Completion", pending.Data_program_pages);
			Write_count(xml, "Allocated_Mapping_Programs_Awaiting_Completion", pending.Mapping_program_pages);
			Write_count(xml, "Registered_GC_WL_Erases_Awaiting_Completion", pending.Erase_blocks);
			xml.Write_close_tag();
			xml.Write_close_tag();
		}
		xml.Write_close_tag();
	}

	void FTL::Start_simulation()
	{
	}

	void FTL::Execute_simulator_event(MQSimEngine::Sim_Event*)
	{
	}

	LPA_type FTL::Convert_host_logical_address_to_device_address(LHA_type lha)
	{
		return lha / page_size_in_sectors;
	}

	page_status_type FTL::Find_NVM_subunit_access_bitmap(LHA_type lha)
	{
		return ((page_status_type)~(0xffffffffffffffff << (int)1)) << (int)(lha % page_size_in_sectors);
	}
}
