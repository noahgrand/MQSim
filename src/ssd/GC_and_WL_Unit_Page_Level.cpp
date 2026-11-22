#include <math.h>
#include <vector>
#include <set>
#include "GC_and_WL_Unit_Page_Level.h"
#include "Flash_Block_Manager.h"
#include "FTL.h"

namespace SSD_Components
{

	GC_and_WL_Unit_Page_Level::GC_and_WL_Unit_Page_Level(const sim_object_id_type& id,
		Address_Mapping_Unit_Base* address_mapping_unit, Flash_Block_Manager_Base* block_manager, TSU_Base* tsu, NVM_PHY_ONFI* flash_controller, 
		GC_Block_Selection_Policy_Type block_selection_policy, double gc_threshold, bool preemptible_gc_enabled, double gc_hard_threshold,
		unsigned int ChannelCount, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int Page_no_per_block, unsigned int sectors_per_page, 
		bool use_copyback, double rho, unsigned int max_ongoing_gc_reqs_per_plane, bool dynamic_wearleveling_enabled, bool static_wearleveling_enabled, unsigned int static_wearleveling_threshold, int seed)
		: GC_and_WL_Unit_Base(id, address_mapping_unit, block_manager, tsu, flash_controller, block_selection_policy, gc_threshold, preemptible_gc_enabled, gc_hard_threshold,
		ChannelCount, chip_no_per_channel, die_no_per_chip, plane_no_per_die, block_no_per_plane, Page_no_per_block, sectors_per_page, use_copyback, rho, max_ongoing_gc_reqs_per_plane, 
			dynamic_wearleveling_enabled, static_wearleveling_enabled, static_wearleveling_threshold, seed)
	{
		rga_set_size = (unsigned int)log2(block_no_per_plane);
	}
	
	bool GC_and_WL_Unit_Page_Level::GC_is_in_urgent_mode(const NVM::FlashMemory::Flash_Chip* chip)
	{
		if (!preemptible_gc_enabled) {
			return true;
		}

		NVM::FlashMemory::Physical_Page_Address addr;
		addr.ChannelID = chip->ChannelID; addr.ChipID = chip->ChipID;
		for (unsigned int die_id = 0; die_id < die_no_per_chip; die_id++) {
			for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
				addr.DieID = die_id; addr.PlaneID = plane_id;
				const unsigned int available_blocks = block_manager->Is_temperature_aware_placement_enabled()
					? block_manager->Get_gc_pool_size(addr) : block_manager->Get_pool_size(addr);
				if (available_blocks < block_pool_gc_hard_threshold)
					return true;
			}
		}

		return false;
	}

	void GC_and_WL_Unit_Page_Level::Check_gc_required(const unsigned int free_block_pool_size, const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		if (!block_manager->Is_temperature_aware_placement_enabled()) {
			Check_gc_required_now(free_block_pool_size, plane_address);
			return;
		}
		// CMT eviction and page allocation can request GC before their caller
		// commits its mapping. Copyback moves mappings synchronously, so never
		// start it recursively from one of those incomplete operations.
		pending_gc_checks[std::make_tuple(plane_address.ChannelID, plane_address.ChipID,
			plane_address.DieID, plane_address.PlaneID)] = plane_address;
		if (!gc_check_event_pending) {
			gc_check_event_pending = true;
			Simulator->Register_sim_event(Simulator->Time(), this);
		}
	}

	void GC_and_WL_Unit_Page_Level::Execute_simulator_event(MQSimEngine::Sim_Event* event)
	{
		(void)event;
		gc_check_event_pending = false;
		std::map<Plane_key, NVM::FlashMemory::Physical_Page_Address> checks;
		checks.swap(pending_gc_checks);
		for (const auto& check : checks) {
			// A check may have waited behind other same-time allocations. Use
			// the current pool size and reapply all normal victim safety rules.
			Check_gc_required_now(block_manager->Get_pool_size(check.second), check.second);
		}
	}

	void GC_and_WL_Unit_Page_Level::Check_gc_required_now(const unsigned int free_block_pool_size, const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		const bool temperature_placement = block_manager->Is_temperature_aware_placement_enabled();
		const unsigned int available_blocks = temperature_placement
			? block_manager->Get_gc_pool_size(plane_address) : free_block_pool_size;
		if (available_blocks < block_pool_gc_threshold) {
			flash_block_ID_type gc_candidate_block_id = block_manager->Get_coldest_block_id(plane_address);
			PlaneBookKeepingType* pbke = block_manager->Get_plane_bookkeeping_entry(plane_address);

			// Once writes are blocked and no erase is already making progress,
			// sampling a zero-reclaim block must not strand a useful victim.
			const bool require_progress = temperature_placement && available_blocks == 0
				&& pbke->Ongoing_erase_operations.empty()
				&& address_mapping_unit->Get_pending_capacity_transaction_count(plane_address) != 0;
			const auto eligible_candidate = [this, pbke, require_progress](flash_block_ID_type id) {
				return is_safe_gc_wl_candidate(pbke, id)
					&& (!require_progress || (pbke->Blocks[id].Invalid_page_count > 0
						&& (block_selection_policy != GC_Block_Selection_Policy_Type::RANDOM_PP
							|| pbke->Blocks[id].Invalid_page_count >= random_pp_threshold)));
			};

			if (pbke->Ongoing_erase_operations.size() >= max_ongoing_gc_reqs_per_plane) {
				return;
			}

			switch (block_selection_policy) {
				case SSD_Components::GC_Block_Selection_Policy_Type::GREEDY://Find the set of blocks with maximum number of invalid pages and no free pages
				{
					if (temperature_placement) {
						bool found = false;
						for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
							if (pbke->Blocks[id].Current_page_write_index == pages_no_per_block
								&& eligible_candidate(id)
								&& (!found || pbke->Blocks[id].Invalid_page_count > pbke->Blocks[gc_candidate_block_id].Invalid_page_count)) {
								gc_candidate_block_id = id;
								found = true;
							}
						}
						if (!found) return;
						break;
					}
					gc_candidate_block_id = 0;
					if (pbke->Ongoing_erase_operations.find(0) != pbke->Ongoing_erase_operations.end()) {
						gc_candidate_block_id++;
					}
					for (flash_block_ID_type block_id = 1; block_id < block_no_per_plane; block_id++) {
						if (pbke->Blocks[block_id].Invalid_page_count > pbke->Blocks[gc_candidate_block_id].Invalid_page_count
							&& pbke->Blocks[block_id].Current_page_write_index == pages_no_per_block
							&& eligible_candidate(block_id)) {
							gc_candidate_block_id = block_id;
						}
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RGA:
				{
					std::set<flash_block_ID_type> random_set;
					// Uniform sampling without replacement retains RGA's policy,
					// and terminates when fewer than rga_set_size blocks are safe.
					std::vector<flash_block_ID_type> eligible;
					for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
						if (eligible_candidate(id)
							&& (!temperature_placement || pbke->Blocks[id].Current_page_write_index == pages_no_per_block)) eligible.push_back(id);
					}
					while (!eligible.empty() && random_set.size() < rga_set_size) {
						const unsigned int index = random_generator.Uniform_uint(0, (unsigned int)eligible.size() - 1);
						random_set.insert(eligible[index]);
						eligible[index] = eligible.back();
						eligible.pop_back();
					}
					if (random_set.empty()) return;
					gc_candidate_block_id = *random_set.begin();
					for(auto &block_id : random_set) {
						if (pbke->Blocks[block_id].Invalid_page_count > pbke->Blocks[gc_candidate_block_id].Invalid_page_count
							&& pbke->Blocks[block_id].Current_page_write_index == pages_no_per_block) {
							gc_candidate_block_id = block_id;
						}
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM:
				{
					if (temperature_placement) {
						std::vector<flash_block_ID_type> eligible;
						for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
							if (eligible_candidate(id)
								&& pbke->Blocks[id].Current_page_write_index == pages_no_per_block) eligible.push_back(id);
						}
						if (eligible.empty()) return;
						gc_candidate_block_id = eligible[random_generator.Uniform_uint(0, (unsigned int)eligible.size() - 1)];
						break;
					}
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//A write frontier block should not be selected for garbage collection
					while (!eligible_candidate(gc_candidate_block_id) && repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_P:
				{
					if (temperature_placement) {
						std::vector<flash_block_ID_type> eligible;
						for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
							if (eligible_candidate(id)
								&& pbke->Blocks[id].Current_page_write_index == pages_no_per_block) eligible.push_back(id);
						}
						if (eligible.empty()) return;
						gc_candidate_block_id = eligible[random_generator.Uniform_uint(0, (unsigned int)eligible.size() - 1)];
						break;
					}
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//A write frontier block or a block with free pages should not be selected for garbage collection
					while ((pbke->Blocks[gc_candidate_block_id].Current_page_write_index < pages_no_per_block || !eligible_candidate(gc_candidate_block_id))
						&& repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_PP:
				{
					if (temperature_placement) {
						std::vector<flash_block_ID_type> eligible;
						for (flash_block_ID_type id = 0; id < block_no_per_plane; id++) {
							if (eligible_candidate(id)
								&& pbke->Blocks[id].Current_page_write_index == pages_no_per_block
								&& pbke->Blocks[id].Invalid_page_count >= random_pp_threshold) eligible.push_back(id);
						}
						if (eligible.empty()) return;
						gc_candidate_block_id = eligible[random_generator.Uniform_uint(0, (unsigned int)eligible.size() - 1)];
						break;
					}
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//The selected gc block should have a minimum number of invalid pages
					while ((pbke->Blocks[gc_candidate_block_id].Current_page_write_index < pages_no_per_block 
						|| pbke->Blocks[gc_candidate_block_id].Invalid_page_count < random_pp_threshold
						|| !eligible_candidate(gc_candidate_block_id))
						&& repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::FIFO:
					if (temperature_placement) {
						bool found = false;
						std::queue<flash_block_ID_type> retained;
						while (!pbke->Block_usage_history.empty()) {
							const flash_block_ID_type id = pbke->Block_usage_history.front();
							pbke->Block_usage_history.pop();
							if (!found && pbke->Blocks[id].Current_page_write_index == pages_no_per_block
								&& pbke->Blocks[id].Invalid_page_count > 0 && eligible_candidate(id)) {
								gc_candidate_block_id = id;
								found = true;
							} else retained.push(id);
						}
						pbke->Block_usage_history.swap(retained);
						if (!found) return;
						break;
					}
					if (pbke->Block_usage_history.empty()) return;
					gc_candidate_block_id = pbke->Block_usage_history.front();
					pbke->Block_usage_history.pop();
					break;
				default:
					break;
			}

			// Enforce safety after every selection policy, including bounded
			// random searches and FIFO. A failed search must not select a
			// different policy's fallback victim.
			if (!eligible_candidate(gc_candidate_block_id)
				|| pbke->Ongoing_erase_operations.count(gc_candidate_block_id) != 0) return;
			if ((block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_P
				|| block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_PP)
				&& pbke->Blocks[gc_candidate_block_id].Current_page_write_index != pages_no_per_block) return;
			if (block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_PP
				&& pbke->Blocks[gc_candidate_block_id].Invalid_page_count < random_pp_threshold) return;

			NVM::FlashMemory::Physical_Page_Address gc_candidate_address(plane_address);
			gc_candidate_address.BlockID = gc_candidate_block_id;
			Block_Pool_Slot_Type* block = &pbke->Blocks[gc_candidate_block_id];

			//No invalid page to erase
			if (block->Current_page_write_index == 0 || block->Invalid_page_count == 0) {
				return;
			}
			
			Start_gc_wl(gc_candidate_address, false);
		}
	}
}
