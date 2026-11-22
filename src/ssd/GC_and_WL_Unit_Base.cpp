#include "GC_and_WL_Unit_Base.h"
#include <stdexcept>

namespace SSD_Components
{
	GC_and_WL_Unit_Base* GC_and_WL_Unit_Base::_my_instance;
	
	GC_and_WL_Unit_Base::GC_and_WL_Unit_Base(const sim_object_id_type& id,
		Address_Mapping_Unit_Base* address_mapping_unit, Flash_Block_Manager_Base* block_manager, TSU_Base* tsu, NVM_PHY_ONFI* flash_controller,
		GC_Block_Selection_Policy_Type block_selection_policy, double gc_threshold, bool preemptible_gc_enabled, double gc_hard_threshold,
		unsigned int channel_count, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int page_no_per_block, unsigned int sector_no_per_page, 
		bool use_copyback, double rho, unsigned int max_ongoing_gc_reqs_per_plane, bool dynamic_wearleveling_enabled, bool static_wearleveling_enabled, unsigned int static_wearleveling_threshold, int seed) :
		Sim_Object(id), address_mapping_unit(address_mapping_unit), block_manager(block_manager), tsu(tsu), flash_controller(flash_controller), force_gc(false),
		block_selection_policy(block_selection_policy), gc_threshold(gc_threshold),	use_copyback(use_copyback), 
		preemptible_gc_enabled(preemptible_gc_enabled), gc_hard_threshold(gc_hard_threshold),
		random_generator(seed), max_ongoing_gc_reqs_per_plane(max_ongoing_gc_reqs_per_plane),
		channel_count(channel_count), chip_no_per_channel(chip_no_per_channel), die_no_per_chip(die_no_per_chip), plane_no_per_die(plane_no_per_die),
		block_no_per_plane(block_no_per_plane), pages_no_per_block(page_no_per_block), sector_no_per_page(sector_no_per_page),
		dynamic_wearleveling_enabled(dynamic_wearleveling_enabled), static_wearleveling_enabled(static_wearleveling_enabled), static_wearleveling_threshold(static_wearleveling_threshold)
	{
		_my_instance = this;
		block_pool_gc_threshold = (unsigned int)(gc_threshold * (double)block_no_per_plane);
		if (block_pool_gc_threshold < 1) {
			block_pool_gc_threshold = 1;
		}
		block_pool_gc_hard_threshold = (unsigned int)(gc_hard_threshold * (double)block_no_per_plane);
		if (block_pool_gc_hard_threshold < 1) {
			block_pool_gc_hard_threshold = 1;
		}
		random_pp_threshold = (unsigned int)(rho * pages_no_per_block);
		if (block_pool_gc_threshold < max_ongoing_gc_reqs_per_plane) {
			block_pool_gc_threshold = max_ongoing_gc_reqs_per_plane;
		}
	}

	void GC_and_WL_Unit_Base::Setup_triggers()
	{
		Sim_Object::Setup_triggers();
		flash_controller->ConnectToTransactionServicedSignal(handle_transaction_serviced_signal_from_PHY);
	}

	void GC_and_WL_Unit_Base::handle_transaction_serviced_signal_from_PHY(NVM_Transaction_Flash* transaction)
	{
		PlaneBookKeepingType* pbke = &(_my_instance->block_manager->plane_manager[transaction->Address.ChannelID][transaction->Address.ChipID][transaction->Address.DieID][transaction->Address.PlaneID]);

		switch (transaction->Source) {
			case Transaction_Source_Type::USERIO:
			case Transaction_Source_Type::MAPPING:
			case Transaction_Source_Type::CACHE:
				switch (transaction->Type)
				{
					case Transaction_Type::READ:
						_my_instance->block_manager->Read_transaction_serviced(transaction->Address);
						break;
					case Transaction_Type::WRITE:
						_my_instance->block_manager->Program_transaction_serviced(transaction->Address);
						break;
					default:
						PRINT_ERROR("Unexpected situation in the GC_and_WL_Unit_Base function!")
				}
				if (_my_instance->block_manager->Block_has_ongoing_gc_wl(transaction->Address)
					&& _my_instance->block_manager->Can_execute_gc_wl(transaction->Address)) {
					_my_instance->Submit_page_movements(pbke->Blocks[transaction->Address.BlockID].Erase_transaction);
				}

				// A closed temperature frontier becomes collectible only after
				// its last program completes. Retry GC if admission previously
				// found only busy blocks, so deferred writes can make progress.
				if (transaction->Type == Transaction_Type::WRITE
					&& _my_instance->block_manager->Is_temperature_aware_placement_enabled()) {
					_my_instance->Check_gc_required(pbke->Get_free_block_pool_size(), transaction->Address);
				}
				return;
		}

		switch (transaction->Type) {
			case Transaction_Type::READ:
			{
				PPA_type ppa;
				MPPN_type mppa;
				page_status_type page_status_bitmap;
				if (pbke->Blocks[transaction->Address.BlockID].Holds_mapping_data) {
					_my_instance->address_mapping_unit->Get_translation_mapping_info_for_gc(transaction->Stream_id, (MVPN_type)transaction->LPA, mppa, page_status_bitmap);
					//There has been no write on the page since GC start, and it is still valid
					if (mppa == transaction->PPA) {
						_my_instance->tsu->Prepare_for_transaction_submit();
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->write_sectors_bitmap = FULL_PROGRAMMED_PAGE;
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->LPA = transaction->LPA;
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->RelatedRead = NULL;
						if (_my_instance->address_mapping_unit->Allocate_new_page_for_gc(((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite, pbke->Blocks[transaction->Address.BlockID].Holds_mapping_data)) {
							_my_instance->tsu->Submit_transaction(((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite);
						}
						_my_instance->tsu->Schedule();
					} else {
						PRINT_ERROR("Inconsistency found when moving a page for GC/WL!")
					}
				} else {
					_my_instance->address_mapping_unit->Get_data_mapping_info_for_gc(transaction->Stream_id, transaction->LPA, ppa, page_status_bitmap);
					
					//There has been no write on the page since GC start, and it is still valid
					if (ppa == transaction->PPA) {
						_my_instance->tsu->Prepare_for_transaction_submit();
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->write_sectors_bitmap = page_status_bitmap;
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->LPA = transaction->LPA;
						((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite->RelatedRead = NULL;
						if (_my_instance->address_mapping_unit->Allocate_new_page_for_gc(((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite, pbke->Blocks[transaction->Address.BlockID].Holds_mapping_data)) {
							_my_instance->tsu->Submit_transaction(((NVM_Transaction_Flash_RD*)transaction)->RelatedWrite);
						}
						_my_instance->tsu->Schedule();
					} else {
						PRINT_ERROR("Inconsistency found when moving a page for GC/WL!")
					}
				}
				break;
			}
			case Transaction_Type::WRITE:
				_my_instance->block_manager->Program_transaction_serviced(transaction->Address);
				if (pbke->Blocks[((NVM_Transaction_Flash_WR*)transaction)->RelatedErase->Address.BlockID].Holds_mapping_data) {
					_my_instance->address_mapping_unit->Remove_barrier_for_accessing_mvpn(transaction->Stream_id, (MVPN_type)transaction->LPA);
					DEBUG(Simulator->Time() << ": MVPN=" << (MVPN_type)transaction->LPA << " unlocked!!");
				} else {
					_my_instance->address_mapping_unit->Remove_barrier_for_accessing_lpa(transaction->Stream_id, transaction->LPA);
					DEBUG(Simulator->Time() << ": LPA=" << (MVPN_type)transaction->LPA << " unlocked!!");
				}
				pbke->Blocks[((NVM_Transaction_Flash_WR*)transaction)->RelatedErase->Address.BlockID].Erase_transaction->Page_movement_activities.remove((NVM_Transaction_Flash_WR*)transaction);
				if (_my_instance->block_manager->Is_temperature_aware_placement_enabled()) {
					_my_instance->Check_gc_required(pbke->Get_free_block_pool_size(), transaction->Address);
				}
				break;
			case Transaction_Type::ERASE:
				pbke->Ongoing_erase_operations.erase(pbke->Ongoing_erase_operations.find(transaction->Address.BlockID));
				_my_instance->block_manager->Add_erased_block_to_pool(transaction->Address);
				_my_instance->block_manager->GC_WL_finished(transaction->Address);
				if (_my_instance->check_static_wl_required(transaction->Address)) {
					_my_instance->run_static_wearleveling(transaction->Address);
				}
				_my_instance->address_mapping_unit->Start_servicing_writes_for_overfull_plane(transaction->Address);//Must be inovked after above statements since it may lead to flash page consumption for waiting program transactions

				if (_my_instance->Stop_servicing_writes(transaction->Address)) {
					_my_instance->Check_gc_required(pbke->Get_free_block_pool_size(), transaction->Address);
				}
				break;
			} //switch (transaction->Type)
	}

	void GC_and_WL_Unit_Base::Start_simulation()
	{
	}

	void GC_and_WL_Unit_Base::Validate_simulation_config()
	{
	}

	void GC_and_WL_Unit_Base::Execute_simulator_event(MQSimEngine::Sim_Event* ev)
	{
	}

	GC_Block_Selection_Policy_Type GC_and_WL_Unit_Base::Get_gc_policy()
	{
		return block_selection_policy;
	}

	unsigned int GC_and_WL_Unit_Base::Get_GC_policy_specific_parameter()
	{
		switch (block_selection_policy) {
			case GC_Block_Selection_Policy_Type::RGA:
				return rga_set_size;
			case GC_Block_Selection_Policy_Type::RANDOM_PP:
				return random_pp_threshold;
		}

		return 0;
	}

	unsigned int GC_and_WL_Unit_Base::Get_minimum_number_of_free_pages_before_GC()
	{
		return block_pool_gc_threshold;
		/*if (preemptible_gc_enabled)
			return block_pool_gc_hard_threshold;
		else return block_pool_gc_threshold;*/
	}

	bool GC_and_WL_Unit_Base::Use_dynamic_wearleveling()
	{
		return dynamic_wearleveling_enabled;
	}

	inline bool GC_and_WL_Unit_Base::Use_static_wearleveling()
	{
		return static_wearleveling_enabled;
	}
	
	bool GC_and_WL_Unit_Base::Stop_servicing_writes(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		if (block_manager->Is_temperature_aware_placement_enabled()) {
			return !block_manager->User_write_capacity_available(plane_address);
		}
		PlaneBookKeepingType* pbke = &(_my_instance->block_manager->plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID]);
		return block_manager->Get_pool_size(plane_address) < max_ongoing_gc_reqs_per_plane;
	}

	bool GC_and_WL_Unit_Base::is_safe_gc_wl_candidate(const PlaneBookKeepingType* plane_record, const flash_block_ID_type gc_wl_candidate_block_id)
	{
		if (gc_wl_candidate_block_id >= block_no_per_plane
			|| plane_record->Blocks[gc_wl_candidate_block_id].Current_page_write_index == 0
			|| plane_record->Ongoing_erase_operations.count(gc_wl_candidate_block_id) != 0) return false;
		if (block_manager->Is_temperature_aware_placement_enabled()
			&& plane_record->Blocks[gc_wl_candidate_block_id].Current_page_write_index != pages_no_per_block) return false;
		//The block shouldn't be a current write frontier
		if (plane_record->Is_active_write_frontier(gc_wl_candidate_block_id, block_manager->total_concurrent_streams_no)) {
			return false;
		}

		//The block shouldn't have an ongoing program request (all pages must already be written)
		if (plane_record->Blocks[gc_wl_candidate_block_id].Ongoing_user_program_count > 0) {
			return false;
		}

		if (plane_record->Blocks[gc_wl_candidate_block_id].Has_ongoing_gc_wl) {
			return false;
		}

		return true;
	}

	inline bool GC_and_WL_Unit_Base::check_static_wl_required(const NVM::FlashMemory::Physical_Page_Address plane_address)
	{
		return !measurement_draining && static_wearleveling_enabled && (block_manager->Get_min_max_erase_difference(plane_address) >= static_wearleveling_threshold);
	}

	void GC_and_WL_Unit_Base::run_static_wearleveling(const NVM::FlashMemory::Physical_Page_Address plane_address)
	{
		PlaneBookKeepingType* plane = block_manager->Get_plane_bookkeeping_entry(plane_address);
		// WL shares the relocation budget and concurrency limit with GC.
		if (plane->Ongoing_erase_operations.size() >= max_ongoing_gc_reqs_per_plane
			|| (block_manager->Is_temperature_aware_placement_enabled()
				&& !block_manager->User_write_capacity_available(plane_address))) return;
		bool found = false;
		flash_block_ID_type candidate = 0;
		unsigned int maximum_erase_count = 0;
		for (flash_block_ID_type id = 0; id < block_no_per_plane; ++id)
			if (plane->Blocks[id].Erase_count > maximum_erase_count) maximum_erase_count = plane->Blocks[id].Erase_count;
		for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
			if (plane->Blocks[id].Current_page_write_index == pages_no_per_block
				&& plane->Blocks[id].Erase_count < maximum_erase_count
				&& maximum_erase_count - plane->Blocks[id].Erase_count >= static_wearleveling_threshold
				&& is_safe_gc_wl_candidate(plane, id)
				&& (!found || plane->Blocks[id].Erase_count < plane->Blocks[candidate].Erase_count)) {
				candidate = id;
				found = true;
			}
		}
		if (!found) return;
		// A pinned/free least-erased block may keep the plane-wide gap large.
		// Only move a victim whose own gap warrants WL; otherwise a background
		// chain can repeatedly erase already balanced data blocks indefinitely.
		NVM::FlashMemory::Physical_Page_Address address(plane_address);
		address.BlockID = candidate;
		Start_gc_wl(address, true);
	}

	void GC_and_WL_Unit_Base::Start_gc_wl(const NVM::FlashMemory::Physical_Page_Address& address, bool is_wear_leveling)
	{
		PlaneBookKeepingType* plane = block_manager->Get_plane_bookkeeping_entry(address);
		if (plane->Ongoing_erase_operations.size() >= max_ongoing_gc_reqs_per_plane
			|| !is_safe_gc_wl_candidate(plane, address.BlockID)) return;
		Block_Pool_Slot_Type* block = &plane->Blocks[address.BlockID];
		if (block_manager->Is_temperature_aware_placement_enabled()
			&& block->Current_page_write_index > block->Invalid_page_count) {
			// Already allocated relocation writes need no additional slots. Reads
			// and deferred victims still need destinations; include them before
			// admitting another victim. Free-pool space may have fallen since the
			// previous batch, so the concurrency ceiling alone is insufficient.
			std::uint64_t pending_pages = block->Current_page_write_index - block->Invalid_page_count;
			for (const auto id : plane->Ongoing_erase_operations) {
				const auto& source = plane->Blocks[id];
				const auto erase = source.Erase_transaction;
				if (erase == NULL || !erase->Movement_started) {
					pending_pages += source.Current_page_write_index - source.Invalid_page_count;
				} else {
					for (const auto movement : erase->Page_movement_activities)
						if (!movement->Physical_address_determined) ++pending_pages;
				}
			}
			const std::uint64_t required_blocks = pending_pages / pages_no_per_block
				+ (pending_pages % pages_no_per_block != 0)
				+ (DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(block_manager->total_concurrent_streams_no) + 1;
			if (plane->Free_block_pool.size() < required_blocks) return;
		}
		// Install the erase dependency before barriers can defer any work.
		NVM_Transaction_Flash_ER* erase = new NVM_Transaction_Flash_ER(Transaction_Source_Type::GC_WL, block->Stream_id, address);
		erase->Is_wear_leveling = is_wear_leveling;
		erase->Invalid_pages_at_selection = block->Invalid_page_count;
		block->Erase_transaction = erase;
		block_manager->GC_WL_started(address);
		plane->Ongoing_erase_operations.insert(address.BlockID);
		address_mapping_unit->Set_barrier_for_accessing_physical_block(address);
		if (block_manager->Can_execute_gc_wl(address)) Submit_page_movements(erase);
	}

	void GC_and_WL_Unit_Base::Submit_page_movements(NVM_Transaction_Flash_ER* erase)
	{
		if (erase == NULL || erase->Movement_started) return;
		erase->Movement_started = true;
		PlaneBookKeepingType* plane = block_manager->Get_plane_bookkeeping_entry(erase->Address);
		Block_Pool_Slot_Type* block = &plane->Blocks[erase->Address.BlockID];
		if (erase->Is_wear_leveling) {
			Stats::Total_wl_executions++;
			Stats::Total_wl_executions_per_stream[block->Stream_id]++;
		} else {
			Stats::Total_gc_executions++;
			Stats::Total_gc_executions_per_stream[block->Stream_id]++;
		}
		tsu->Prepare_for_transaction_submit();
		for (flash_page_ID_type page = 0; page < block->Current_page_write_index; page++) {
			if (!block_manager->Is_page_valid(block, page)) continue;
			NVM::FlashMemory::Physical_Page_Address source(erase->Address);
			source.PageID = page;
			const PPA_type old_ppa = address_mapping_unit->Convert_address_to_ppa(source);
			NVM_Transaction_Flash_WR* write = new NVM_Transaction_Flash_WR(
				Transaction_Source_Type::GC_WL, block->Stream_id, sector_no_per_page * SECTOR_SIZE_IN_BYTE,
				NO_LPA, old_ppa, source, NULL, 0, NULL, 0, INVALID_TIME_STAMP);
			write->RelatedErase = erase;
			// Register every movement before submission; erase cannot overtake it.
			erase->Page_movement_activities.push_back(write);
			if (erase->Is_wear_leveling) {
				Stats::Total_page_movements_for_wl++;
				Stats::Total_wl_page_movements_per_stream[block->Stream_id]++;
			} else {
				Stats::Total_page_movements_for_gc++;
				Stats::Total_gc_page_movements_per_stream[block->Stream_id]++;
			}
			if (use_copyback) {
				// MQSim already permits metadata lookup without a flash transfer
				// when installing barriers. Use the same abstraction for copyback.
				write->LPA = flash_controller->Get_metadata(source.ChannelID, source.ChipID,
					source.DieID, source.PlaneID, source.BlockID, source.PageID);
				PPA_type mapped_ppa;
				if (block->Holds_mapping_data) {
					MPPN_type mapped_translation;
					sim_time_type timestamp;
					address_mapping_unit->Get_translation_mapping_info_for_gc(block->Stream_id, write->LPA, mapped_translation, timestamp);
					mapped_ppa = mapped_translation;
					write->write_sectors_bitmap = FULL_PROGRAMMED_PAGE;
				} else {
					address_mapping_unit->Get_data_mapping_info_for_gc(block->Stream_id, write->LPA, mapped_ppa, write->write_sectors_bitmap);
				}
				if (mapped_ppa != old_ppa) throw std::logic_error("Copyback source does not match its locked mapping");
				write->ExecutionMode = WriteExecutionModeType::COPYBACK;
				write->Has_copyback_source = true;
				write->Copyback_source_address = source;
				if (address_mapping_unit->Allocate_new_page_for_gc(write, block->Holds_mapping_data)) {
					tsu->Submit_transaction(write);
				}
			} else {
				NVM_Transaction_Flash_RD* read = new NVM_Transaction_Flash_RD(Transaction_Source_Type::GC_WL,
					block->Stream_id, sector_no_per_page * SECTOR_SIZE_IN_BYTE, NO_LPA, old_ppa,
					source, NULL, 0, write, 0, INVALID_TIME_STAMP);
				write->RelatedRead = read;
				tsu->Submit_transaction(read);
			}
		}
		tsu->Submit_transaction(erase);
		tsu->Schedule();
	}
}
