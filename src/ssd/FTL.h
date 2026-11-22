#ifndef FTL_H
#define FTL_H

#include <memory>
#include "Data_Temperature_Classifier.h"
#include "../sim/Sim_Reporter.h"
#include "../utils/RandomGenerator.h"
#include "NVM_Firmware.h"
#include "TSU_Base.h"
#include "Address_Mapping_Unit_Base.h"
#include "Flash_Block_Manager_Base.h"
#include "GC_and_WL_Unit_Base.h"
#include "NVM_PHY_ONFI.h"
#include "Stats.h"

namespace SSD_Components
{
	enum class SimulationMode { STANDALONE, FULL_SYSTEM };

	class Flash_Block_Manager_Base;
	class Address_Mapping_Unit_Base;
	class GC_and_WL_Unit_Base;
	class TSU_Base;

	class FTL : public NVM_Firmware
	{
	public:
		FTL(const sim_object_id_type& id, Data_Cache_Manager_Base* data_cache, 
			unsigned int channel_no, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die, 
			unsigned int block_no_per_plane, unsigned int page_no_per_block, unsigned int page_size_in_sectors, 
			sim_time_type avg_flash_read_latency, sim_time_type avg_flash_program_latency, double over_provisioning_ratio, unsigned int max_allowed_block_erase_count, int seed,
			unsigned int stream_count, bool temperature_aware_placement_enabled,
			std::uint64_t temperature_history_window_size, std::uint64_t temperature_warm_threshold,
			std::uint64_t temperature_hot_threshold);
		~FTL() override;
		void Observe_host_write(const User_Request* request) override;
		const Runtime_Accounting_Counters& Get_runtime_accounting() const;
		const Runtime_Accounting_Counters& Get_runtime_accounting(stream_id_type stream_id) const;
		Runtime_Accounting_Gauges Get_runtime_gauges() const;
		Runtime_Accounting_Gauges Get_runtime_gauges(stream_id_type stream_id) const;
		// Event hooks: successful data placement and completed NAND programs
		// are deliberately separate. None of these updates classifier history.
		void Record_data_placement(const NVM_Transaction_Flash_WR* transaction, bool relocation);
		void Record_synthesized_read_initialization(stream_id_type stream_id);
		void Record_physical_program(const NVM_Transaction_Flash* transaction, std::uint64_t page_capacity_bytes);
		void Record_gc_victim(const NVM::FlashMemory::Physical_Page_Address& address, bool wear_leveling,
			std::uint64_t valid_pages, std::uint64_t invalid_pages);
		void Record_gc_reclamation(const NVM::FlashMemory::Physical_Page_Address& address, bool wear_leveling,
			std::uint64_t net_reclaimed_pages, std::uint64_t erased_source_pages);
		// Valid stream IDs return COLD when placement is disabled.
		Data_Temperature Get_temperature(stream_id_type stream_id, LPA_type lpa) const;
		bool Is_temperature_aware_placement_enabled() const;
		// Explicit history reset, independent of statistics initialization/reset.
		void Clear_temperature_history();
		// Runtime measurement hooks can exclude explicit startup initialization.
		bool Is_preconditioning() const;
		Endpoint_Pending_Work Get_endpoint_pending_work() const;
		// Caller must first finish finite host generation and all host completions.
		bool Advance_measurement_drain();
		bool Measurement_drain_requested() const { return measurement_drain_requested; }
		bool Measurement_drain_verified() const { return measurement_drain_verified; }
		sim_time_type Measurement_drain_start_time() const { return measurement_drain_start; }
		sim_time_type Measurement_drain_end_time() const { return measurement_drain_end; }
		void Perform_precondition(std::vector<Utils::Workload_Statistics*> workload_stats);
		void Validate_simulation_config();
		void Start_simulation();
		void Execute_simulator_event(MQSimEngine::Sim_Event*);
		LPA_type Convert_host_logical_address_to_device_address(LHA_type lha);
		page_status_type Find_NVM_subunit_access_bitmap(LHA_type lha);
		Address_Mapping_Unit_Base* Address_Mapping_Unit = nullptr;
		Flash_Block_Manager_Base* BlockManager = nullptr;
		GC_and_WL_Unit_Base* GC_and_WL_Unit = nullptr;
		TSU_Base * TSU = nullptr;
		NVM_PHY_ONFI* PHY = nullptr;
		void Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter);
	private:
		void Report_runtime_accounting_in_XML(const std::string& name_prefix, Utils::XmlWriter& xmlwriter) const;
		void Validate_temperature_stream_id(stream_id_type stream_id) const;
		unsigned int temperature_stream_count;
		std::uint64_t configured_history_window_size, configured_warm_threshold, configured_hot_threshold;
		std::unique_ptr<Data_Temperature_Classifier> temperature_classifier;
		bool preconditioning_in_progress = false;
		bool measurement_drain_requested = false, measurement_drain_verified = false;
		sim_time_type measurement_drain_start = 0, measurement_drain_end = 0;
		std::uint64_t drain_data_flushes = 0, drain_mapping_flushes = 0, drain_initial_programmed_bytes = 0;
		Endpoint_Pending_Work drain_initial_pending;
		Runtime_Accounting_Counters runtime_accounting;
		std::vector<Runtime_Accounting_Counters> runtime_accounting_per_stream;
		unsigned int channel_no, chip_no_per_channel, die_no_per_chip, plane_no_per_die;
		unsigned int block_no_per_plane, page_no_per_block, page_size_in_sectors;
		unsigned int max_allowed_block_erase_count;
		int preconditioning_seed;
		Utils::RandomGenerator random_generator;
		double over_provisioning_ratio;
		sim_time_type avg_flash_read_latency;
		sim_time_type avg_flash_program_latency;
	};
}

#endif // !FTL_H
