#include "headers.h"
#include "commands.h"
#include "console_text.h"

#ifdef _WIN32
#include <shellapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "Shell32.lib")
#endif

namespace
{
	class Utf8ConsoleOutput
	{
	public:
		Utf8ConsoleOutput() { SetConsoleOutputCP(CP_UTF8); }
		~Utf8ConsoleOutput()
		{
			std::cout.flush();
			std::cerr.flush();
			if (previous) SetConsoleOutputCP(previous);
		}

	private:
		const UINT previous = GetConsoleOutputCP();
	};
}

int main()
#else
int main(int argc, char* argv[])
#endif
{
#ifdef _WIN32
	Utf8ConsoleOutput console;
#endif
	try
	{
		std::vector<std::string_view> arguments;
#ifdef _WIN32
		int argc = 0;
		std::unique_ptr<wchar_t*, decltype(&LocalFree)> wideArgs(
			CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
		if (!wideArgs) throw std::runtime_error("Could not read command-line arguments.");

		std::vector<std::string> utf8Args;
		utf8Args.reserve(argc);
		for (int i = 1; i < argc; ++i)
		{
			auto text = std::filesystem::path(wideArgs.get()[i]).u8string();
			utf8Args.emplace_back(text.begin(), text.end());
		}
		arguments.assign(utf8Args.begin(), utf8Args.end());
#else
		arguments.assign(argv + 1, argv + argc);
#endif
		if (arguments.empty())
		{
			clean::print_help();
			return 0;
		}

		const auto command = arguments.front();
		auto handler = clean::create_command(command);
		if (!handler)
		{
			std::cout << clean::red("Error: Unknown command '") << command << clean::red("'") << std::endl;
			clean::print_help();
			return 1;
		}

		handler->execute({ arguments.begin() + 1, arguments.end() });
		return 0;
	}
	catch (const std::exception& e)
	{
		clean::print_error(e.what());
		return 1;
	}
}
