#include "Data_Temperature_Classifier.h"

#include <limits>
#include <stdexcept>

namespace SSD_Components
{
	Data_Temperature_Classifier::Data_Temperature_Classifier(unsigned int stream_count,
		std::uint64_t window_size, std::uint64_t warm_threshold, std::uint64_t hot_threshold)
		: window_size(window_size), warm_threshold(warm_threshold), hot_threshold(hot_threshold)
	{
		const std::uint64_t stream_id_capacity =
			static_cast<std::uint64_t>(std::numeric_limits<stream_id_type>::max()) + 1;
		if (stream_count == 0 || stream_count > stream_id_capacity) {
			throw std::invalid_argument("Stream count must fit the stream ID range and be positive");
		}
		if (window_size == 0 || warm_threshold < 2 || warm_threshold >= hot_threshold
			|| hot_threshold > window_size) {
			throw std::invalid_argument("Require 2 <= warm threshold < hot threshold <= positive window size");
		}
		// Leave room for the temporary observation before expiration and ensure
		// that aggregate occupancy reporting also fits its counter type.
		if (window_size >= std::deque<LPA_type>().max_size()
			|| window_size > std::numeric_limits<std::uint64_t>::max() / stream_count) {
			throw std::invalid_argument("History window exceeds representable storage or occupancy");
		}
		histories.resize(stream_count);
	}

	void Data_Temperature_Classifier::Validate_stream_id(stream_id_type stream_id) const
	{
		if (static_cast<std::size_t>(stream_id) >= histories.size()) {
			throw std::out_of_range("Invalid temperature classifier stream ID");
		}
	}

	void Data_Temperature_Classifier::Observe_write(stream_id_type stream_id, LPA_type lpa)
	{
		Validate_stream_id(stream_id);
		Stream_History& history = histories[stream_id];
		auto entry = history.Write_counts.emplace(lpa, 0);
		try {
			history.Recent_writes.push_back(lpa);
		} catch (...) {
			if (entry.second) {
				history.Write_counts.erase(entry.first);
			}
			throw;
		}
		++entry.first->second;

		if (history.Recent_writes.size() > window_size) {
			const LPA_type expired_lpa = history.Recent_writes.front();
			history.Recent_writes.pop_front();
			auto expired_entry = history.Write_counts.find(expired_lpa);
			if (--expired_entry->second == 0) {
				history.Write_counts.erase(expired_entry);
			}
		}
	}

	Data_Temperature Data_Temperature_Classifier::Get_temperature(stream_id_type stream_id, LPA_type lpa) const
	{
		Validate_stream_id(stream_id);
		const auto& counts = histories[stream_id].Write_counts;
		const auto entry = counts.find(lpa);
		if (entry == counts.end() || entry->second < warm_threshold) {
			return Data_Temperature::COLD;
		}
		return entry->second < hot_threshold ? Data_Temperature::WARM : Data_Temperature::HOT;
	}

	void Data_Temperature_Classifier::Clear()
	{
		for (auto& history : histories) {
			history.Recent_writes.clear();
			history.Write_counts.clear();
		}
	}

	void Data_Temperature_Classifier::Clear(stream_id_type stream_id)
	{
		Validate_stream_id(stream_id);
		histories[stream_id].Recent_writes.clear();
		histories[stream_id].Write_counts.clear();
	}

	std::uint64_t Data_Temperature_Classifier::Get_history_occupancy(stream_id_type stream_id) const
	{
		Validate_stream_id(stream_id);
		return static_cast<std::uint64_t>(histories[stream_id].Recent_writes.size());
	}

	std::uint64_t Data_Temperature_Classifier::Get_total_history_occupancy() const
	{
		std::uint64_t total = 0;
		for (const auto& history : histories) {
			total += static_cast<std::uint64_t>(history.Recent_writes.size());
		}
		return total;
	}

	std::uint64_t Data_Temperature_Classifier::Get_tracked_page_count(stream_id_type stream_id) const
	{
		Validate_stream_id(stream_id);
		return static_cast<std::uint64_t>(histories[stream_id].Write_counts.size());
	}
}
