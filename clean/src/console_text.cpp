#include "headers.h"
#include "console_text.h"

#include <format>

namespace clean
{
	std::string red(std::string_view text)
	{
		return std::format("\033[31m{}\033[0m", text);
	}

	std::string bold(std::string_view text)
	{
		return std::format("\033[1m{}\033[0m", text);
	}

	void print_error(std::string_view message)
	{
		std::cout << red("Error:") << ' ' << message << std::endl;
	}
}
