#ifndef DATA_TEMPERATURE_H
#define DATA_TEMPERATURE_H

#include <cstddef>
#include <stdexcept>

namespace SSD_Components
{
	// Keep these values contiguous for temperature-indexed storage.
	enum class Data_Temperature { COLD = 0, WARM = 1, HOT = 2 };
	constexpr std::size_t DATA_TEMPERATURE_COUNT = 3;

	// Reject invalid enum values rather than indexing beyond a three-slot array.
	inline std::size_t Temperature_to_index(Data_Temperature temperature)
	{
		switch (temperature) {
			case Data_Temperature::COLD: return 0;
			case Data_Temperature::WARM: return 1;
			case Data_Temperature::HOT: return 2;
			default: throw std::out_of_range("Invalid data temperature");
		}
	}
}

#endif // DATA_TEMPERATURE_H
