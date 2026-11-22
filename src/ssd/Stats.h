#ifndef STATS_H
#define STATS_H

#include "SSD_Defs.h"
#include "Data_Temperature.h"
#include <array>
#include <cstdint>

namespace SSD_Components
{
	struct Cache_Drain_State
	{
		bool Available = false;
		std::uint64_t Dirty_pages = 0, Writeback_pages = 0, DRAM_transfers = 0, Waiting_requests = 0, Backpressure_sectors = 0;
		bool Pending() const { return Dirty_pages || Writeback_pages || DRAM_transfers || Waiting_requests || Backpressure_sectors; }
	};
	struct Mapping_Drain_State
	{
		bool Available = false;
		std::uint64_t Dirty_entries = 0, Reserved_entries = 0, Waiting_transactions = 0, Mapping_operations = 0, Barriers = 0;
		bool Pending() const { return Dirty_entries || Reserved_entries || Waiting_transactions || Mapping_operations || Barriers; }
	};
	struct Endpoint_Pending_Work
	{
		Cache_Drain_State Cache;
		Mapping_Drain_State Mapping;
		std::uint64_t Reads = 0, Programs = 0, Erases = 0, Capacity_waits = 0, Scheduler_transactions = 0, GC_checks = 0;
		bool PHY_idle = false;
		bool Empty() const { return Cache.Available && Mapping.Available && PHY_idle && !Cache.Pending() && !Mapping.Pending()
			&& !Reads && !Programs && !Erases && !Capacity_waits && !Scheduler_transactions && !GC_checks; }
	};
	// Baseline blocks have no temperature label; never report them as cold.
	constexpr std::size_t ACCOUNTING_UNCLASSIFIED_TEMPERATURE = DATA_TEMPERATURE_COUNT;
	constexpr std::size_t ACCOUNTING_TEMPERATURE_BUCKETS = DATA_TEMPERATURE_COUNT + 1;
	inline std::size_t Accounting_temperature_bucket(bool assigned, Data_Temperature temperature)
	{
		return assigned ? Temperature_to_index(temperature) : ACCOUNTING_UNCLASSIFIED_TEMPERATURE;
	}

	struct Program_Accounting
	{
		std::uint64_t Pages = 0;
		std::uint64_t Bytes = 0;
	};

	struct Victim_Accounting
	{
		std::uint64_t Selected_blocks = 0;
		std::uint64_t Valid_pages_at_selection = 0;
		std::uint64_t Invalid_pages_at_selection = 0;
		std::uint64_t Completed_erases = 0;
		// Net space recovered: invalid pages present before relocation began.
		std::uint64_t Reclaimed_invalid_pages = 0;
		// Gross source pages freed, including pages invalidated by relocation.
		std::uint64_t Erased_source_pages = 0;
	};

	struct Runtime_Accounting_Counters
	{
		std::uint64_t Host_write_requests = 0;
		std::uint64_t Host_write_sectors = 0;
		std::uint64_t Host_write_bytes = 0;
		std::uint64_t Host_page_write_observations = 0;
		Program_Accounting User_data_programs;
		Program_Accounting Relocation_data_programs;
		Program_Accounting Mapping_programs;
		Program_Accounting Relocation_mapping_programs; // Subset of Mapping_programs.
		std::array<Program_Accounting, ACCOUNTING_TEMPERATURE_BUCKETS> User_programs_by_temperature{};
		std::array<Program_Accounting, ACCOUNTING_TEMPERATURE_BUCKETS> Relocation_programs_by_temperature{};
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> User_data_placements{};
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> Relocation_data_placements{};
		std::uint64_t Synthesized_read_initializations = 0; // Not write placement/programs.
		std::array<Victim_Accounting, ACCOUNTING_TEMPERATURE_BUCKETS> GC_data_victims{};
		std::array<Victim_Accounting, ACCOUNTING_TEMPERATURE_BUCKETS> WL_data_victims{};
		Victim_Accounting GC_mapping_victims;
		Victim_Accounting WL_mapping_victims;

		std::uint64_t Data_programmed_bytes() const { return User_data_programs.Bytes + Relocation_data_programs.Bytes; }
		std::uint64_t Total_programmed_bytes() const { return Data_programmed_bytes() + Mapping_programs.Bytes; }
		bool Has_write_amplification_denominator() const { return Host_write_bytes != 0; }
		double Total_write_amplification() const { return Host_write_bytes ? double(Total_programmed_bytes()) / double(Host_write_bytes) : 0.0; }
		double Data_write_amplification() const { return Host_write_bytes ? double(Data_programmed_bytes()) / double(Host_write_bytes) : 0.0; }
	};

	struct Frontier_Accounting
	{
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> User_open_blocks{};
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> User_unused_pages{};
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> Relocation_open_blocks{};
		std::array<std::uint64_t, ACCOUNTING_TEMPERATURE_BUCKETS> Relocation_unused_pages{};
		std::uint64_t Translation_open_blocks = 0;
		std::uint64_t Translation_unused_pages = 0;
		std::uint64_t Open_blocks() const
		{
			std::uint64_t total = Translation_open_blocks;
			for (std::size_t i = 0; i < ACCOUNTING_TEMPERATURE_BUCKETS; i++) total += User_open_blocks[i] + Relocation_open_blocks[i];
			return total;
		}
		std::uint64_t Unused_pages() const
		{
			std::uint64_t total = Translation_unused_pages;
			for (std::size_t i = 0; i < ACCOUNTING_TEMPERATURE_BUCKETS; i++) total += User_unused_pages[i] + Relocation_unused_pages[i];
			return total;
		}
	};

	struct Pending_Physical_Work
	{
		std::uint64_t Data_program_pages = 0;
		std::uint64_t Mapping_program_pages = 0;
		std::uint64_t Erase_blocks = 0;
	};

	struct Runtime_Accounting_Gauges
	{
		Frontier_Accounting Frontiers;
		std::uint64_t Classifier_history_observations = 0;
		std::uint64_t Classifier_tracked_pages = 0;
	};

	class Stats
	{
	public:
		static void Init_stats(unsigned int channel_no, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die, unsigned int block_no_per_plane, unsigned int page_no_per_block, unsigned int max_allowed_block_erase_count);
		static void Clear_stats(unsigned int channel_no, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die, unsigned int block_no_per_plane, unsigned int page_no_per_block, unsigned int max_allowed_block_erase_count);
		static unsigned long IssuedReadCMD, IssuedCopybackReadCMD, IssuedInterleaveReadCMD, IssuedMultiplaneReadCMD, IssuedMultiplaneCopybackReadCMD;
		static unsigned long IssuedProgramCMD, IssuedInterleaveProgramCMD, IssuedMultiplaneProgramCMD, IssuedInterleaveMultiplaneProgramCMD, IssuedCopybackProgramCMD, IssuedMultiplaneCopybackProgramCMD;
		static unsigned long IssuedEraseCMD, IssuedInterleaveEraseCMD, IssuedMultiplaneEraseCMD, IssuedInterleaveMultiplaneEraseCMD;

		static unsigned long IssuedSuspendProgramCMD, IssuedSuspendEraseCMD;

		static unsigned long Total_flash_reads_for_mapping, Total_flash_writes_for_mapping;
		static unsigned long Total_flash_reads_for_mapping_per_stream[MAX_SUPPORT_STREAMS], Total_flash_writes_for_mapping_per_stream[MAX_SUPPORT_STREAMS];

		static unsigned int CMT_hits, readTR_CMT_hits, writeTR_CMT_hits;
		static unsigned int CMT_miss, readTR_CMT_miss, writeTR_CMT_miss;
		static unsigned int total_CMT_queries, total_readTR_CMT_queries, total_writeTR_CMT_queries;
		
		static unsigned int CMT_hits_per_stream[MAX_SUPPORT_STREAMS], readTR_CMT_hits_per_stream[MAX_SUPPORT_STREAMS], writeTR_CMT_hits_per_stream[MAX_SUPPORT_STREAMS];
		static unsigned int CMT_miss_per_stream[MAX_SUPPORT_STREAMS], readTR_CMT_miss_per_stream[MAX_SUPPORT_STREAMS], writeTR_CMT_miss_per_stream[MAX_SUPPORT_STREAMS];
		static unsigned int total_CMT_queries_per_stream[MAX_SUPPORT_STREAMS], total_readTR_CMT_queries_per_stream[MAX_SUPPORT_STREAMS], total_writeTR_CMT_queries_per_stream[MAX_SUPPORT_STREAMS];
		

		static std::uint64_t Total_gc_executions, Total_gc_executions_per_stream[MAX_SUPPORT_STREAMS];
		static std::uint64_t Total_page_movements_for_gc, Total_gc_page_movements_per_stream[MAX_SUPPORT_STREAMS];

		static std::uint64_t Total_wl_executions, Total_wl_executions_per_stream[MAX_SUPPORT_STREAMS];
		static std::uint64_t Total_page_movements_for_wl, Total_wl_page_movements_per_stream[MAX_SUPPORT_STREAMS];

		static unsigned int***** Block_erase_histogram;
	};
}

#endif // !STATS_H
