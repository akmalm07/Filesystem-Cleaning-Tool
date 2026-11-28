#pragma once

#include <string>
#include <string_view>

namespace clean
{
	inline constexpr std::string_view version = "1.0.0";

	std::string red(std::string_view text);
	std::string bold(std::string_view text);
	void print_error(std::string_view message);
}
