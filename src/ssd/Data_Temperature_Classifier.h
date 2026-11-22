#ifndef DATA_TEMPERATURE_CLASSIFIER_H
#define DATA_TEMPERATURE_CLASSIFIER_H

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>
#include "../nvm_chip/flash_memory/FlashTypes.h"
#include "Data_Temperature.h"

namespace SSD_Components
{
	// Exact history of host page writes, independently aged for each stream.
	// The caller observes each distinct LPA in a newly arrived write once;
	// internal writebacks, retries, reads, and relocations must not observe writes.
	class Data_Temperature_Classifier
	{
	public:
		Data_Temperature_Classifier(unsigned int stream_count,
			std::uint64_t window_size = 4096,
			std::uint64_t warm_threshold = 2, std::uint64_t hot_threshold = 4);

		void Observe_write(stream_id_type stream_id, LPA_type lpa);
		Data_Temperature Get_temperature(stream_id_type stream_id, LPA_type lpa) const;
		void Clear();
		void Clear(stream_id_type stream_id);

		// Occupancy counts observations, including repeated writes to one LPA.
		std::uint64_t Get_history_occupancy(stream_id_type stream_id) const;
		std::uint64_t Get_total_history_occupancy() const;
		std::uint64_t Get_tracked_page_count(stream_id_type stream_id) const;

	private:
		struct Stream_History
		{
			std::deque<LPA_type> Recent_writes;
			std::unordered_map<LPA_type, std::uint64_t> Write_counts;
		};

		void Validate_stream_id(stream_id_type stream_id) const;
		std::uint64_t window_size;
		std::uint64_t warm_threshold;
		std::uint64_t hot_threshold;
		std::vector<Stream_History> histories;
	};
}

#endif // DATA_TEMPERATURE_CLASSIFIER_H
