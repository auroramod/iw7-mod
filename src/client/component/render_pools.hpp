#pragma once

#include <cstdint>

namespace render_pools
{
	struct drawsurf_list
	{
		unsigned int index;
		std::uint32_t stock_capacity;
		std::uintptr_t stock_base;
		std::uint32_t grown_capacity;
		const char* label;
	};

	struct byte_patch
	{
		std::uintptr_t address;
		const std::uint8_t* expected;
		const std::uint8_t* replacement;
		std::size_t size;
	};
}
