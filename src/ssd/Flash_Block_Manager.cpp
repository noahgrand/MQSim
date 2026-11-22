
#include "../nvm_chip/flash_memory/Physical_Page_Address.h"
#include "Flash_Block_Manager.h"
#include "Stats.h"
#include "FTL.h"
#include <stdexcept>

namespace SSD_Components
{
	Flash_Block_Manager::Flash_Block_Manager(GC_and_WL_Unit_Base* gc_and_wl_unit, unsigned int max_allowed_block_erase_count, unsigned int total_concurrent_streams_no,
		unsigned int channel_count, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int page_no_per_block, bool temperature_aware_placement_enabled)
		: Flash_Block_Manager_Base(gc_and_wl_unit, max_allowed_block_erase_count, total_concurrent_streams_no, channel_count, chip_no_per_channel, die_no_per_chip,
			plane_no_per_die, block_no_per_plane, page_no_per_block, temperature_aware_placement_enabled)
	{
	}

	Flash_Block_Manager::~Flash_Block_Manager()
	{
	}

	bool Flash_Block_Manager::Reserve_data_write_frontier(stream_id_type stream_id,
		const NVM::FlashMemory::Physical_Page_Address& address, Data_Temperature temperature, bool is_for_gc)
	{
		if (stream_id >= total_concurrent_streams_no) throw std::out_of_range("Invalid data frontier stream ID");
		const std::size_t index = Temperature_to_index(temperature);
		if (!temperature_aware_placement_enabled) return true;
		PlaneBookKeepingType* plane = Get_plane_bookkeeping_entry(address);
		Block_Pool_Slot_Type*& frontier = is_for_gc
			? plane->Temperature_gc_wf[stream_id][index] : plane->Temperature_data_wf[stream_id][index];
		if (frontier != NULL) {
			if (frontier->Current_page_write_index >= pages_no_per_block
				|| !frontier->Temperature_assigned || frontier->Temperature != temperature) {
				throw std::logic_error("Invalid temperature frontier state");
			}
			return true;
		}
		// Existing frontiers can keep accepting pages without spending a free
		// block. Opening a normal frontier must leave the relocation reserve.
		if (!is_for_gc && !User_write_capacity_available(address)) return false;
		if (plane->Free_block_pool.empty()) return false;
		frontier = plane->Get_a_free_block(stream_id, false);
		frontier->Temperature = temperature;
		frontier->Temperature_assigned = true;
		plane->Temperature_gc_check_pending = true;
		return true;
	}

	void Flash_Block_Manager::Allocate_temperature_page(stream_id_type stream_id,
		NVM::FlashMemory::Physical_Page_Address& address, Data_Temperature temperature, bool is_for_gc)
	{
		if (stream_id >= total_concurrent_streams_no) throw std::out_of_range("Invalid data frontier stream ID");
		const std::size_t index = Temperature_to_index(temperature);
		PlaneBookKeepingType* plane = Get_plane_bookkeeping_entry(address);
		Block_Pool_Slot_Type*& frontier = is_for_gc
			? plane->Temperature_gc_wf[stream_id][index] : plane->Temperature_data_wf[stream_id][index];
		// Commit only a previously reserved frontier. Never fail for capacity
		// after the mapping unit has invalidated the old page.
		if (frontier == NULL || frontier->Current_page_write_index >= pages_no_per_block
			|| !frontier->Temperature_assigned || frontier->Temperature != temperature) {
			throw std::logic_error("Data page allocation requires a reserved matching frontier");
		}
		address.BlockID = frontier->BlockID;
		address.PageID = frontier->Current_page_write_index++;
		plane->Valid_pages_count++;
		plane->Free_pages_count--;
		program_transaction_issued(address);
		const bool closed = frontier->Current_page_write_index == pages_no_per_block;
		if (closed) {
			frontier = NULL;
		}
		// Enabled GC checks run in a same-time event after the current mapping
		// operation commits, so copyback cannot recursively evict its CMT slot.
		if (closed || plane->Temperature_gc_check_pending) {
			plane->Temperature_gc_check_pending = false;
			gc_and_wl_unit->Check_gc_required(plane->Get_free_block_pool_size(), address);
		}
		plane->Check_bookkeeping_correctness(address);
	}

	void Flash_Block_Manager::Allocate_block_and_page_in_plane_for_user_write(stream_id_type stream_id,
		NVM::FlashMemory::Physical_Page_Address& address, Data_Temperature temperature)
	{
		if (!temperature_aware_placement_enabled) {
			Allocate_block_and_page_in_plane_for_user_write(stream_id, address);
			return;
		}
		Allocate_temperature_page(stream_id, address, temperature, false);
	}

	void Flash_Block_Manager::Allocate_block_and_page_in_plane_for_gc_write(stream_id_type stream_id,
		NVM::FlashMemory::Physical_Page_Address& address, Data_Temperature temperature)
	{
		if (!temperature_aware_placement_enabled) {
			Allocate_block_and_page_in_plane_for_gc_write(stream_id, address);
			return;
		}
		Allocate_temperature_page(stream_id, address, temperature, true);
	}

	void Flash_Block_Manager::Allocate_block_and_page_in_plane_for_user_write(const stream_id_type stream_id, NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		if (temperature_aware_placement_enabled) {
			if (!Reserve_data_write_frontier(stream_id, page_address, Data_Temperature::COLD, false)) {
				throw std::runtime_error("Cold data allocation requires free capacity; defer the request before allocation");
			}
			Allocate_temperature_page(stream_id, page_address, Data_Temperature::COLD, false);
			return;
		}
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Valid_pages_count++;
		plane_record->Free_pages_count--;		
		page_address.BlockID = plane_record->Data_wf[stream_id]->BlockID;
		page_address.PageID = plane_record->Data_wf[stream_id]->Current_page_write_index++;
		program_transaction_issued(page_address);

		//The current write frontier block is written to the end
		if(plane_record->Data_wf[stream_id]->Current_page_write_index == pages_no_per_block) {
			//Assign a new write frontier block
			plane_record->Data_wf[stream_id] = plane_record->Get_a_free_block(stream_id, false);
			gc_and_wl_unit->Check_gc_required(plane_record->Get_free_block_pool_size(), page_address);
		}

		plane_record->Check_bookkeeping_correctness(page_address);
	}

	void Flash_Block_Manager::Allocate_block_and_page_in_plane_for_gc_write(const stream_id_type stream_id, NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		if (temperature_aware_placement_enabled) {
			if (!Reserve_data_write_frontier(stream_id, page_address, Data_Temperature::COLD, true)) {
				throw std::runtime_error("No GC destination capacity in the relocation reserve");
			}
			Allocate_temperature_page(stream_id, page_address, Data_Temperature::COLD, true);
			return;
		}
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Valid_pages_count++;
		plane_record->Free_pages_count--;		
		page_address.BlockID = plane_record->GC_wf[stream_id]->BlockID;
		page_address.PageID = plane_record->GC_wf[stream_id]->Current_page_write_index++;
		program_transaction_issued(page_address);
		
		//The current write frontier block is written to the end
		if (plane_record->GC_wf[stream_id]->Current_page_write_index == pages_no_per_block) {
			//Assign a new write frontier block
			plane_record->GC_wf[stream_id] = plane_record->Get_a_free_block(stream_id, false);
			gc_and_wl_unit->Check_gc_required(plane_record->Get_free_block_pool_size(), page_address);
		}
		plane_record->Check_bookkeeping_correctness(page_address);
	}
	
	void Flash_Block_Manager::Allocate_Pages_in_block_and_invalidate_remaining_for_preconditioning(const stream_id_type stream_id, const NVM::FlashMemory::Physical_Page_Address& plane_address, std::vector<NVM::FlashMemory::Physical_Page_Address>& page_addresses)
	{
		if(page_addresses.size() > pages_no_per_block) {
			PRINT_ERROR("Error while precondition a physical block: the size of the address list is larger than the pages_no_per_block!")
		}
			
		PlaneBookKeepingType *plane_record = &plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID];
		if (temperature_aware_placement_enabled) {
			if (stream_id >= total_concurrent_streams_no) throw std::out_of_range("Invalid preconditioning stream ID");
			Validate_preconditioning_capacity(plane_address, 1, 0);
			Block_Pool_Slot_Type*& cold = plane_record->Temperature_data_wf[stream_id][Temperature_to_index(Data_Temperature::COLD)];
			if (cold != NULL) throw std::logic_error("Preconditioning requires an unopened cold frontier");
			// Direct startup initialization: no runtime reservation/GC notification.
			cold = plane_record->Get_a_free_block(stream_id, false);
			cold->Temperature = Data_Temperature::COLD;
			cold->Temperature_assigned = true;
		}
		Block_Pool_Slot_Type*& frontier = temperature_aware_placement_enabled
			? plane_record->Temperature_data_wf[stream_id][Temperature_to_index(Data_Temperature::COLD)]
			: plane_record->Data_wf[stream_id];
		if (frontier->Current_page_write_index > 0) {
			PRINT_ERROR("Illegal operation: the Allocate_Pages_in_block_and_invalidate_remaining_for_preconditioning function should be executed for an erased block!")
		}
		frontier->Initialized_by_preconditioning = true;

		//Assign physical addresses
		for (int i = 0; i < page_addresses.size(); i++) {
			plane_record->Valid_pages_count++;
			plane_record->Free_pages_count--;
			page_addresses[i].BlockID = frontier->BlockID;
			page_addresses[i].PageID = frontier->Current_page_write_index++;
			plane_record->Check_bookkeeping_correctness(page_addresses[i]);
		}

		//Invalidate the remaining pages in the block
		NVM::FlashMemory::Physical_Page_Address target_address(plane_address);
		while (frontier->Current_page_write_index < pages_no_per_block) {
			plane_record->Free_pages_count--;
			target_address.BlockID = frontier->BlockID;
			target_address.PageID = frontier->Current_page_write_index++;
			Invalidate_page_in_block_for_preconditioning(stream_id, target_address);
			plane_record->Check_bookkeeping_correctness(plane_address);
		}

		//Update the write frontier
		frontier = temperature_aware_placement_enabled ? NULL : plane_record->Get_a_free_block(stream_id, false);
	}

	void Flash_Block_Manager::Allocate_translation_page_for_preconditioning(stream_id_type stream_id,
		NVM::FlashMemory::Physical_Page_Address& address)
	{
		if (stream_id >= total_concurrent_streams_no) throw std::out_of_range("Invalid translation initialization stream ID");
		PlaneBookKeepingType* plane = Get_plane_bookkeeping_entry(address);
		Block_Pool_Slot_Type*& frontier = plane->Translation_wf[stream_id];
		if (frontier == NULL || frontier->Current_page_write_index >= pages_no_per_block) {
			throw std::logic_error("Invalid translation frontier during initialization");
		}
		const bool fills_block = frontier->Current_page_write_index + 1 == pages_no_per_block;
		if (fills_block) {
			if (plane->Free_block_pool.empty()) throw std::invalid_argument("No translation replacement block for preconditioning");
			Validate_preconditioning_capacity(address, 0, 1);
		}
		address.BlockID = frontier->BlockID;
		address.PageID = frontier->Current_page_write_index++;
		frontier->Initialized_by_preconditioning = true;
		plane->Valid_pages_count++;
		plane->Free_pages_count--;
		// Preserve translation frontier rollover and allocation order, but no
		// program is submitted and there must be no runtime program/GC accounting.
		if (fills_block) frontier = plane->Get_a_free_block(stream_id, true);
		plane->Check_bookkeeping_correctness(address);
	}

	void Flash_Block_Manager::Allocate_block_and_page_in_plane_for_translation_write(const stream_id_type streamID, NVM::FlashMemory::Physical_Page_Address& page_address, bool is_for_gc)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Valid_pages_count++;
		plane_record->Free_pages_count--;
		page_address.BlockID = plane_record->Translation_wf[streamID]->BlockID;
		page_address.PageID = plane_record->Translation_wf[streamID]->Current_page_write_index++;
		program_transaction_issued(page_address);

		//The current write frontier block for translation pages is written to the end
		if (plane_record->Translation_wf[streamID]->Current_page_write_index == pages_no_per_block) {
			//Assign a new write frontier block
			plane_record->Translation_wf[streamID] = plane_record->Get_a_free_block(streamID, true);
			if (!is_for_gc) {
				gc_and_wl_unit->Check_gc_required(plane_record->Get_free_block_pool_size(), page_address);
			}
		}
		plane_record->Check_bookkeeping_correctness(page_address);
	}

	inline void Flash_Block_Manager::Invalidate_page_in_block(const stream_id_type stream_id, const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType* plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Invalid_pages_count++;
		plane_record->Valid_pages_count--;
		if (plane_record->Blocks[page_address.BlockID].Stream_id != stream_id) {
			PRINT_ERROR("Inconsistent status in the Invalidate_page_in_block function! The accessed block is not allocated to stream " << stream_id)
		}
		plane_record->Blocks[page_address.BlockID].Invalid_page_count++;
		plane_record->Blocks[page_address.BlockID].Invalid_page_bitmap[page_address.PageID / 64] |= ((uint64_t)0x1) << (page_address.PageID % 64);
	}

	inline void Flash_Block_Manager::Invalidate_page_in_block_for_preconditioning(const stream_id_type stream_id, const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType* plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Invalid_pages_count++;
		if (plane_record->Blocks[page_address.BlockID].Stream_id != stream_id) {
			PRINT_ERROR("Inconsistent status in the Invalidate_page_in_block function! The accessed block is not allocated to stream " << stream_id)
		}
		plane_record->Blocks[page_address.BlockID].Invalid_page_count++;
		plane_record->Blocks[page_address.BlockID].Invalid_page_bitmap[page_address.PageID / 64] |= ((uint64_t)0x1) << (page_address.PageID % 64);
	}

	void Flash_Block_Manager::Add_erased_block_to_pool(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		Block_Pool_Slot_Type* block = &(plane_record->Blocks[block_address.BlockID]);
		if (accounting_firmware != NULL && block->Erase_transaction != NULL) {
			accounting_firmware->Record_gc_reclamation(block_address, block->Erase_transaction->Is_wear_leveling,
				block->Erase_transaction->Invalid_pages_at_selection, block->Invalid_page_count);
		}
		plane_record->Free_pages_count += block->Invalid_page_count;
		plane_record->Invalid_pages_count -= block->Invalid_page_count;

		Stats::Block_erase_histogram[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID][block->Erase_count]--;
		block->Erase();
		Stats::Block_erase_histogram[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID][block->Erase_count]++;
		plane_record->Add_to_free_block_pool(block, gc_and_wl_unit->Use_dynamic_wearleveling());
		plane_record->Check_bookkeeping_correctness(block_address);
	}

	inline unsigned int Flash_Block_Manager::Get_pool_size(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		return (unsigned int) plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID].Free_block_pool.size();
	}
}
