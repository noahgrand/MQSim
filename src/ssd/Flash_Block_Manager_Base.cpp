#include "Flash_Block_Manager.h"
#include "SSD_Defs.h"
#include "FTL.h"
#include <limits>
#include <stdexcept>


namespace SSD_Components
{
	unsigned int Block_Pool_Slot_Type::Page_vector_size = 0;
	Flash_Block_Manager_Base::Flash_Block_Manager_Base(GC_and_WL_Unit_Base* gc_and_wl_unit, unsigned int max_allowed_block_erase_count, unsigned int total_concurrent_streams_no,
		unsigned int channel_count, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int page_no_per_block, bool temperature_aware_placement_enabled)
		: gc_and_wl_unit(gc_and_wl_unit), max_allowed_block_erase_count(max_allowed_block_erase_count), total_concurrent_streams_no(total_concurrent_streams_no),
		channel_count(channel_count), chip_no_per_channel(chip_no_per_channel), die_no_per_chip(die_no_per_chip), plane_no_per_die(plane_no_per_die),
		block_no_per_plane(block_no_per_plane), pages_no_per_block(page_no_per_block),
		temperature_aware_placement_enabled(temperature_aware_placement_enabled)
	{
		if (temperature_aware_placement_enabled) {
			Validate_temperature_geometry(total_concurrent_streams_no, block_no_per_plane, page_no_per_block,
				gc_and_wl_unit == NULL ? 0 : gc_and_wl_unit->Get_minimum_number_of_free_pages_before_GC());
			if (channel_count == 0 || chip_no_per_channel == 0 || die_no_per_chip == 0 || plane_no_per_die == 0) {
				throw std::invalid_argument("Temperature placement requires nonempty flash geometry dimensions");
			}
		}
		plane_manager = new PlaneBookKeepingType***[channel_count];
		for (unsigned int channelID = 0; channelID < channel_count; channelID++) {
			plane_manager[channelID] = new PlaneBookKeepingType**[chip_no_per_channel];
			for (unsigned int chipID = 0; chipID < chip_no_per_channel; chipID++) {
				plane_manager[channelID][chipID] = new PlaneBookKeepingType*[die_no_per_chip];
				for (unsigned int dieID = 0; dieID < die_no_per_chip; dieID++) {
					plane_manager[channelID][chipID][dieID] = new PlaneBookKeepingType[plane_no_per_die];

					//Initialize plane book keeping data structure
					for (unsigned int planeID = 0; planeID < plane_no_per_die; planeID++) {
						plane_manager[channelID][chipID][dieID][planeID].Total_pages_count = block_no_per_plane * pages_no_per_block;
						plane_manager[channelID][chipID][dieID][planeID].Free_pages_count = block_no_per_plane * pages_no_per_block;
						plane_manager[channelID][chipID][dieID][planeID].Valid_pages_count = 0;
						plane_manager[channelID][chipID][dieID][planeID].Invalid_pages_count = 0;
						plane_manager[channelID][chipID][dieID][planeID].Ongoing_erase_operations.clear();
						plane_manager[channelID][chipID][dieID][planeID].Blocks = new Block_Pool_Slot_Type[block_no_per_plane];
						
						//Initialize block pool for plane
						for (unsigned int blockID = 0; blockID < block_no_per_plane; blockID++) {
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].BlockID = blockID;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Current_page_write_index = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Current_status = Block_Service_Status::IDLE;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Erase_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Holds_mapping_data = false;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Has_ongoing_gc_wl = false;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Erase_transaction = NULL;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Ongoing_user_program_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Ongoing_user_read_count = 0;
							Block_Pool_Slot_Type::Page_vector_size = pages_no_per_block / (sizeof(uint64_t) * 8) + (pages_no_per_block % (sizeof(uint64_t) * 8) == 0 ? 0 : 1);
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_bitmap = new uint64_t[Block_Pool_Slot_Type::Page_vector_size];
							for (unsigned int i = 0; i < Block_Pool_Slot_Type::Page_vector_size; i++) {
								plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_bitmap[i] = All_VALID_PAGE;
							}
							plane_manager[channelID][chipID][dieID][planeID].Add_to_free_block_pool(&plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID], false);
						}
						plane_manager[channelID][chipID][dieID][planeID].Data_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no]();
						plane_manager[channelID][chipID][dieID][planeID].Translation_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no];
						plane_manager[channelID][chipID][dieID][planeID].GC_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no]();
						if (temperature_aware_placement_enabled) {
							PlaneBookKeepingType& plane = plane_manager[channelID][chipID][dieID][planeID];
							PlaneBookKeepingType::Temperature_Frontiers empty_frontiers;
							empty_frontiers.fill(NULL);
							plane.Temperature_data_wf.assign(total_concurrent_streams_no, empty_frontiers);
							plane.Temperature_gc_wf.assign(total_concurrent_streams_no, empty_frontiers);
						}
						for (unsigned int stream_cntr = 0; stream_cntr < total_concurrent_streams_no; stream_cntr++) {
							if (!temperature_aware_placement_enabled) {
								plane_manager[channelID][chipID][dieID][planeID].Data_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, false);
							}
							plane_manager[channelID][chipID][dieID][planeID].Translation_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, true);
							if (!temperature_aware_placement_enabled) {
								plane_manager[channelID][chipID][dieID][planeID].GC_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, false);
							}
						}
					}
				}
			}
		}
	}

	Flash_Block_Manager_Base::~Flash_Block_Manager_Base() 
	{
		for (unsigned int channel_id = 0; channel_id < channel_count; channel_id++) {
			for (unsigned int chip_id = 0; chip_id < chip_no_per_channel; chip_id++) {
				for (unsigned int die_id = 0; die_id < die_no_per_chip; die_id++) {
					for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
						for (unsigned int blockID = 0; blockID < block_no_per_plane; blockID++) {
							delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Blocks[blockID].Invalid_page_bitmap;
						}
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Blocks;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].GC_wf;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Data_wf;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Translation_wf;
					}
					delete[] plane_manager[channel_id][chip_id][die_id];
				}
				delete[] plane_manager[channel_id][chip_id];
			}
			delete[] plane_manager[channel_id];
		}
		delete[] plane_manager;
	}

	void Flash_Block_Manager_Base::Set_GC_and_WL_Unit(GC_and_WL_Unit_Base* gcwl)
	{
		this->gc_and_wl_unit = gcwl;
		if (temperature_aware_placement_enabled && gcwl != NULL) {
			Validate_temperature_geometry(total_concurrent_streams_no, block_no_per_plane, pages_no_per_block,
				gcwl->Get_minimum_number_of_free_pages_before_GC());
		}
	}

	void Flash_Block_Manager_Base::Validate_temperature_geometry(unsigned int streams, unsigned int blocks,
		unsigned int pages, unsigned int gc_trigger_blocks)
	{
		const std::uint64_t reserve = gc_trigger_blocks + (DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(streams) + 1;
		const std::uint64_t required = reserve + (2 * DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(streams) + 1;
		if (streams == 0 || streams > MAX_SUPPORT_STREAMS || pages == 0
			|| pages > static_cast<unsigned int>(std::numeric_limits<int>::max()) || blocks < required
			|| static_cast<std::uint64_t>(blocks) * pages > std::numeric_limits<unsigned int>::max()) {
			throw std::invalid_argument("Temperature placement geometry must fit page counters and leave R + 7*S + 1 blocks per plane (R = GC threshold + 4*S + 1)");
		}
	}

	void Flash_Block_Manager_Base::Validate_temperature_live_capacity(unsigned int streams, unsigned int blocks,
		unsigned int pages, unsigned int gc_trigger_blocks, std::uint64_t maximum_live_pages)
	{
		Validate_temperature_geometry(streams, blocks, pages, gc_trigger_blocks);
		const std::uint64_t reserve = gc_trigger_blocks + (DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(streams) + 1;
		const std::uint64_t frontier_blocks = (2 * DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(streams);
		const std::uint64_t closed_page_capacity = (blocks - reserve - frontier_blocks) * pages;
		// At admission pressure, at least B-R-7*S blocks are closed. Their
		// capacity must exceed all possible live data/mapping pages, leaving
		// invalid space in a closed block instead of pinning it all in frontiers.
		if (maximum_live_pages >= closed_page_capacity) {
			throw std::invalid_argument("Temperature placement cannot retain its GC reserve and frontier headroom: maximum live pages="
				+ std::to_string(maximum_live_pages) + ", closed-block capacity=" + std::to_string(closed_page_capacity)
				+ ". Increase overprovisioning or blocks per plane, or reduce streams; the full advertised logical space must fit.");
		}
	}

	void Flash_Block_Manager_Base::Validate_preconditioning_capacity(
		const NVM::FlashMemory::Physical_Page_Address& address, std::uint64_t data_blocks,
		std::uint64_t translation_replacements) const
	{
		if (!temperature_aware_placement_enabled) return;
		const auto& plane = plane_manager[address.ChannelID][address.ChipID][address.DieID][address.PlaneID];
		const std::uint64_t free_blocks = plane.Free_block_pool.size();
		const std::uint64_t headroom = static_cast<std::uint64_t>(Get_user_write_reserve_blocks()) + 1;
		// Check by subtraction so oversized initialization requests cannot wrap.
		if (free_blocks < headroom || data_blocks > free_blocks - headroom
			|| translation_replacements > free_blocks - headroom - data_blocks) {
			throw std::invalid_argument("Preconditioning capacity exceeded in plane "
				+ std::to_string(address.ChannelID) + "/" + std::to_string(address.ChipID) + "/"
				+ std::to_string(address.DieID) + "/" + std::to_string(address.PlaneID)
				+ ": need " + std::to_string(data_blocks) + " cold blocks and "
				+ std::to_string(translation_replacements) + " translation replacements; free="
				+ std::to_string(free_blocks) + ", required remaining headroom=" + std::to_string(headroom));
		}
	}

	bool Flash_Block_Manager_Base::Is_temperature_aware_placement_enabled() const
	{
		return temperature_aware_placement_enabled;
	}

	void Flash_Block_Manager_Base::Set_accounting_firmware(FTL* firmware)
	{
		accounting_firmware = firmware;
	}

	Frontier_Accounting Flash_Block_Manager_Base::Get_frontier_accounting() const
	{
		return Get_frontier_accounting_range(0, total_concurrent_streams_no);
	}

	bool Flash_Block_Manager_Base::Has_ongoing_gc_operations() const
	{
		for (unsigned int channel = 0; channel < channel_count; ++channel)
			for (unsigned int chip = 0; chip < chip_no_per_channel; ++chip)
				for (unsigned int die = 0; die < die_no_per_chip; ++die)
					for (unsigned int plane = 0; plane < plane_no_per_die; ++plane)
						if (!plane_manager[channel][chip][die][plane].Ongoing_erase_operations.empty()) return true;
		return false;
	}

	std::uint64_t Flash_Block_Manager_Base::Get_pending_erase_block_count() const
	{
		std::uint64_t count = 0;
		for (unsigned int ch = 0; ch < channel_count; ++ch)
			for (unsigned int chip = 0; chip < chip_no_per_channel; ++chip)
				for (unsigned int die = 0; die < die_no_per_chip; ++die)
					for (unsigned int plane = 0; plane < plane_no_per_die; ++plane)
						count += plane_manager[ch][chip][die][plane].Ongoing_erase_operations.size();
		return count;
	}

	Pending_Physical_Work Flash_Block_Manager_Base::Get_pending_physical_work(int stream) const
	{
		if (stream < -1 || (stream >= 0 && static_cast<unsigned int>(stream) >= total_concurrent_streams_no))
			throw std::out_of_range("Invalid pending-work stream ID");
		Pending_Physical_Work result;
		for (unsigned int channel = 0; channel < channel_count; ++channel)
			for (unsigned int chip = 0; chip < chip_no_per_channel; ++chip)
				for (unsigned int die = 0; die < die_no_per_chip; ++die)
					for (unsigned int plane_id = 0; plane_id < plane_no_per_die; ++plane_id) {
						const auto& plane = plane_manager[channel][chip][die][plane_id];
						for (unsigned int id = 0; id < block_no_per_plane; ++id) {
							const auto& block = plane.Blocks[id];
							if (stream >= 0 && block.Stream_id != stream) continue;
							if (block.Ongoing_user_program_count > 0) {
								if (block.Holds_mapping_data) result.Mapping_program_pages += block.Ongoing_user_program_count;
								else result.Data_program_pages += block.Ongoing_user_program_count;
							}
							if (plane.Ongoing_erase_operations.count(id)) ++result.Erase_blocks;
						}
					}
		return result;
	}

	Frontier_Accounting Flash_Block_Manager_Base::Get_frontier_accounting(stream_id_type stream_id) const
	{
		if (stream_id >= total_concurrent_streams_no) throw std::out_of_range("Invalid frontier accounting stream ID");
		return Get_frontier_accounting_range(stream_id, static_cast<unsigned int>(stream_id) + 1);
	}

	Frontier_Accounting Flash_Block_Manager_Base::Get_frontier_accounting_range(unsigned int first_stream, unsigned int end_stream) const
	{
		Frontier_Accounting result;
		const auto add_data_frontier = [&](const Block_Pool_Slot_Type* frontier, bool relocation) {
			if (frontier == NULL || frontier->Current_page_write_index >= pages_no_per_block) return;
			const std::size_t bucket = Accounting_temperature_bucket(frontier->Temperature_assigned, frontier->Temperature);
			if (relocation) {
				++result.Relocation_open_blocks[bucket];
				result.Relocation_unused_pages[bucket] += pages_no_per_block - frontier->Current_page_write_index;
			} else {
				++result.User_open_blocks[bucket];
				result.User_unused_pages[bucket] += pages_no_per_block - frontier->Current_page_write_index;
			}
		};
		for (unsigned int channel = 0; channel < channel_count; channel++) {
			for (unsigned int chip = 0; chip < chip_no_per_channel; chip++) {
				for (unsigned int die = 0; die < die_no_per_chip; die++) {
					for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
						const auto& plane = plane_manager[channel][chip][die][plane_id];
						for (unsigned int stream = first_stream; stream < end_stream; stream++) {
							add_data_frontier(plane.Data_wf[stream], false);
							add_data_frontier(plane.GC_wf[stream], true);
							if (!plane.Temperature_data_wf.empty()) {
								for (const auto frontier : plane.Temperature_data_wf[stream]) add_data_frontier(frontier, false);
								for (const auto frontier : plane.Temperature_gc_wf[stream]) add_data_frontier(frontier, true);
							}
							const auto translation = plane.Translation_wf[stream];
							if (translation != NULL && translation->Current_page_write_index < pages_no_per_block) {
								++result.Translation_open_blocks;
								result.Translation_unused_pages += pages_no_per_block - translation->Current_page_write_index;
							}
						}
					}
				}
			}
		}
		return result;
	}

	unsigned int Flash_Block_Manager_Base::Get_user_write_reserve_blocks() const
	{
		if (!temperature_aware_placement_enabled) return 0;
		if (gc_and_wl_unit == NULL) {
			throw std::logic_error("Temperature allocation requires a configured GC unit");
		}
		// The existing GC threshold bounds concurrent victims. Add space for
		// fragmentation across three GC classes per stream and translation
		// frontier replacement, with one final block kept as headroom.
		const std::uint64_t reserve = gc_and_wl_unit->Get_minimum_number_of_free_pages_before_GC()
			+ (DATA_TEMPERATURE_COUNT + 1) * static_cast<std::uint64_t>(total_concurrent_streams_no) + 1;
		if (reserve >= block_no_per_plane || reserve > std::numeric_limits<unsigned int>::max()) {
			throw std::invalid_argument("Temperature GC reserve exceeds plane capacity");
		}
		return static_cast<unsigned int>(reserve);
	}

	bool Flash_Block_Manager_Base::User_write_capacity_available(const NVM::FlashMemory::Physical_Page_Address& address) const
	{
		const PlaneBookKeepingType& plane = plane_manager[address.ChannelID][address.ChipID][address.DieID][address.PlaneID];
		return plane.Free_block_pool.size() > Get_user_write_reserve_blocks();
	}

	unsigned int Flash_Block_Manager_Base::Get_gc_pool_size(const NVM::FlashMemory::Physical_Page_Address& address) const
	{
		const std::size_t size = plane_manager[address.ChannelID][address.ChipID][address.DieID][address.PlaneID].Free_block_pool.size();
		const unsigned int reserve = Get_user_write_reserve_blocks();
		return size > reserve ? static_cast<unsigned int>(size - reserve) : 0;
	}

	bool PlaneBookKeepingType::Is_active_write_frontier(flash_block_ID_type block_id, unsigned int stream_count) const
	{
		const Block_Pool_Slot_Type* block = &Blocks[block_id];
		for (unsigned int stream = 0; stream < stream_count; stream++) {
			if (block == Data_wf[stream] || block == GC_wf[stream] || block == Translation_wf[stream]) return true;
		}
		for (const auto& frontiers : Temperature_data_wf) {
			for (const auto frontier : frontiers) if (frontier != NULL && frontier == block) return true;
		}
		for (const auto& frontiers : Temperature_gc_wf) {
			for (const auto frontier : frontiers) if (frontier != NULL && frontier == block) return true;
		}
		return false;
	}

	bool Flash_Block_Manager_Base::Is_active_write_frontier(const NVM::FlashMemory::Physical_Page_Address& address) const
	{
		if (address.BlockID >= block_no_per_plane) throw std::out_of_range("Invalid frontier block ID");
		return plane_manager[address.ChannelID][address.ChipID][address.DieID][address.PlaneID]
			.Is_active_write_frontier(address.BlockID, total_concurrent_streams_no);
	}

	void Block_Pool_Slot_Type::Erase()
	{
		Current_page_write_index = 0;
		Invalid_page_count = 0;
		Erase_count++;
		for (unsigned int i = 0; i < Block_Pool_Slot_Type::Page_vector_size; i++) {
			Invalid_page_bitmap[i] = All_VALID_PAGE;
		}
		Stream_id = NO_STREAM;
		Holds_mapping_data = false;
		Temperature_assigned = false;
		Temperature = Data_Temperature::COLD;
		Initialized_by_preconditioning = false;
		Erase_transaction = NULL;
	}

	Block_Pool_Slot_Type* PlaneBookKeepingType::Get_a_free_block(stream_id_type stream_id, bool for_mapping_data)
	{
		Block_Pool_Slot_Type* new_block = NULL;
		if (Free_block_pool.size() == 0) {
			throw std::runtime_error("Requesting a free block from an empty pool");
		}
		new_block = (*Free_block_pool.begin()).second;//Preserve existing free-block ordering
		Free_block_pool.erase(Free_block_pool.begin());
		new_block->Stream_id = stream_id;
		new_block->Holds_mapping_data = for_mapping_data;
		Block_usage_history.push(new_block->BlockID);

		return new_block;
	}
	
	void PlaneBookKeepingType::Check_bookkeeping_correctness(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		if (Total_pages_count != Free_pages_count + Valid_pages_count + Invalid_pages_count) {
			PRINT_ERROR("Inconsistent status in the plane bookkeeping record!")
		}
		if (Free_pages_count == 0) {
			PRINT_ERROR("Plane " << "@" << plane_address.ChannelID << "@" << plane_address.ChipID << "@" << plane_address.DieID << "@" << plane_address.PlaneID << " pool size: " << Get_free_block_pool_size() << " ran out of free pages! Bad resource management! It is not safe to continue simulation!");
		}
	}

	unsigned int PlaneBookKeepingType::Get_free_block_pool_size()
	{
		return (unsigned int)Free_block_pool.size();
	}

	void PlaneBookKeepingType::Add_to_free_block_pool(Block_Pool_Slot_Type* block, bool consider_dynamic_wl)
	{
		if (consider_dynamic_wl) {
			std::pair<unsigned int, Block_Pool_Slot_Type*> entry(block->Erase_count, block);
			Free_block_pool.insert(entry);
		} else {
			std::pair<unsigned int, Block_Pool_Slot_Type*> entry(0, block);
			Free_block_pool.insert(entry);
		}
	}

	unsigned int Flash_Block_Manager_Base::Get_min_max_erase_difference(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		unsigned int min_erased_block = 0;
		unsigned int max_erased_block = 0;
		PlaneBookKeepingType *plane_record = &plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID];

		for (unsigned int i = 1; i < block_no_per_plane; i++) {
			if (plane_record->Blocks[i].Erase_count > plane_record->Blocks[max_erased_block].Erase_count) {
				max_erased_block = i;
			}
			if (plane_record->Blocks[i].Erase_count < plane_record->Blocks[min_erased_block].Erase_count) {
				min_erased_block = i;
			}
		}

		return plane_record->Blocks[max_erased_block].Erase_count - plane_record->Blocks[min_erased_block].Erase_count;
	}

	flash_block_ID_type Flash_Block_Manager_Base::Get_coldest_block_id(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		unsigned int min_erased_block = 0;
		PlaneBookKeepingType *plane_record = &plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID];

		for (unsigned int i = 1; i < block_no_per_plane; i++) {
			if (plane_record->Blocks[i].Erase_count < plane_record->Blocks[min_erased_block].Erase_count) {
				min_erased_block = i;
			}
		}
		
		return min_erased_block;
	}

	PlaneBookKeepingType* Flash_Block_Manager_Base::Get_plane_bookkeeping_entry(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		return &(plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID]);
	}

	bool Flash_Block_Manager_Base::Block_has_ongoing_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl;
	}
	
	bool Flash_Block_Manager_Base::Can_execute_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return !Is_active_write_frontier(block_address)
			&& (plane_record->Blocks[block_address.BlockID].Ongoing_user_program_count
				+ plane_record->Blocks[block_address.BlockID].Ongoing_user_read_count == 0);
	}
	
	void Flash_Block_Manager_Base::GC_WL_started(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl = true;
		const auto& block = plane_record->Blocks[block_address.BlockID];
		if (accounting_firmware != NULL && block.Erase_transaction != NULL) {
			accounting_firmware->Record_gc_victim(block_address, block.Erase_transaction->Is_wear_leveling,
				block.Current_page_write_index - block.Invalid_page_count, block.Invalid_page_count);
		}
	}
	
	void Flash_Block_Manager_Base::program_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		if (!pending_program_addresses.insert(Page_key(page_address)).second)
			throw std::logic_error("Physical page already has an outstanding program");
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_program_count++;
		++pending_program_pages;
	}

	std::uint64_t Flash_Block_Manager_Base::Page_key(const NVM::FlashMemory::Physical_Page_Address& address) const
	{
		return (((((static_cast<std::uint64_t>(address.ChannelID) * chip_no_per_channel + address.ChipID)
			* die_no_per_chip + address.DieID) * plane_no_per_die + address.PlaneID)
			* block_no_per_plane + address.BlockID) * pages_no_per_block + address.PageID);
	}

	bool Flash_Block_Manager_Base::Is_page_program_pending(const NVM::FlashMemory::Physical_Page_Address& address) const
	{
		return pending_program_addresses.count(Page_key(address)) != 0;
	}

	void Flash_Block_Manager_Base::Read_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_read_count++;
		++pending_read_pages;
	}

	void Flash_Block_Manager_Base::Program_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		if (pending_program_addresses.erase(Page_key(page_address)) != 1)
			throw std::logic_error("Program completion has no pending physical page");
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		if (pending_program_pages == 0 || plane_record->Blocks[page_address.BlockID].Ongoing_user_program_count <= 0)
			throw std::logic_error("Program completion has no outstanding allocation");
		plane_record->Blocks[page_address.BlockID].Ongoing_user_program_count--;
		--pending_program_pages;
	}

	void Flash_Block_Manager_Base::Read_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_read_count--;
		if (pending_read_pages == 0) throw std::logic_error("Read completion has no outstanding allocation");
		--pending_read_pages;
	}
	
	bool Flash_Block_Manager_Base::Is_having_ongoing_program(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return plane_record->Blocks[block_address.BlockID].Ongoing_user_program_count > 0;
	}

	void Flash_Block_Manager_Base::GC_WL_finished(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl = false;
	}
	
	bool Flash_Block_Manager_Base::Is_page_valid(Block_Pool_Slot_Type* block, flash_page_ID_type page_id)
	{
		if ((block->Invalid_page_bitmap[page_id / 64] & (((uint64_t)1) << (page_id % 64))) == 0) {
			return true;
		}
		return false;
	}
}
