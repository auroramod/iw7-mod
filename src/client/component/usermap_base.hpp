#pragma once

#include <functional>

namespace usermap_base
{
	struct load_mode
	{
		bool custom = false;
		bool permanent = false;
	};

	unsigned int load_flags(unsigned int zone_flags, const load_mode& mode, unsigned int custom_flag);
	void load_before(const char* zone_name, const std::function<void(const char*, const load_mode&)>& load);
}
