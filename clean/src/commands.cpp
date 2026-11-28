#include "headers.h"
#include "commands.h"
#include "console_text.h"
#include "file_metadata.h"
#include "learning.h"
#include "systems.h"

#include <array>
#include <atomic>
#include <charconv>
#include <cctype>
#include <iomanip>
#include <optional>
#include <stdexcept>

#ifdef _WIN32
#include <shobjidl.h>
#ifdef _MSC_VER
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Uuid.lib")
#endif
#endif

namespace clean
{
	namespace fs = std::filesystem;

	namespace
	{
		enum class SortCriterion { Type, Date, Size };
		enum class SortAction { Copy, Move, Link };

		struct SortSettings
		{
			std::vector<SortCriterion> criteria;
			SortAction action = SortAction::Copy;
			size_t threads = 1;
			bool overwrite = false;
		};

		int parse_number(std::string_view text, int minimum, int maximum, const char* error)
		{
			int value = 0;
			const auto end = text.data() + text.size();
			const auto [parsed, status] = std::from_chars(text.data(), end, value);
			if (status != std::errc{} || parsed != end || value < minimum || value > maximum)
				throw std::runtime_error(error);
			return value;
		}

		std::optional<SortCriterion> sort_criterion(std::string_view option)
		{
			if (option == "--by-type" || option == "-bt") return SortCriterion::Type;
			if (option == "--by-date" || option == "-bd") return SortCriterion::Date;
			if (option == "--by-size" || option == "-bs") return SortCriterion::Size;
			return std::nullopt;
		}

		SortSettings parse_sort_options(const std::vector<std::string_view>& options, size_t first)
		{
			SortSettings settings;
			std::array<std::optional<SortCriterion>, 3> ranks;
			std::vector<SortCriterion> unranked;
			for (size_t i = first; i < options.size(); ++i)
			{
				const auto option = options[i];
				if (auto criterion = sort_criterion(option))
				{
					if (std::ranges::find(ranks, criterion) != ranks.end() ||
						std::ranges::find(unranked, *criterion) != unranked.end())
						throw std::runtime_error("Duplicate sorting attribute: " + std::string(option));

					if (i + 1 < options.size() && !options[i + 1].starts_with('-'))
					{
						const auto rank = parse_number(options[++i], 1, 3, "Sort priority must be between 1 and 3.");
						if (ranks[rank - 1]) throw std::runtime_error("Sort priorities must be distinct.");
						ranks[rank - 1] = criterion;
					}
					else unranked.push_back(*criterion);
				}
				else if (option == "--move" || option == "-m" || option == "--no-copy" || option == "-nc")
				{
					const auto action = (option == "--move" || option == "-m") ? SortAction::Move : SortAction::Link;
					if (settings.action != SortAction::Copy && settings.action != action)
						throw std::runtime_error("Choose either --move or --no-copy.");
					settings.action = action;
				}
				else if (option == "--overwrite" || option == "-o") settings.overwrite = true;
				else if (option == "--threads" || option == "-t")
				{
					if (++i == options.size()) throw std::runtime_error("Missing thread count.");
					settings.threads = parse_number(options[i], 1, 8, "Thread count must be between 1 and 8.");
				}
				else if (option != "--no-git" && option != "-ngit")
					throw std::runtime_error("Unknown sort option: " + std::string(option));
			}

			auto nextUnranked = unranked.begin();
			for (const auto& rank : ranks)
			{
				if (rank) settings.criteria.push_back(*rank);
				else if (nextUnranked != unranked.end()) settings.criteria.push_back(*nextUnranked++);
			}
			if (settings.criteria.empty())
				throw std::runtime_error("Choose a sorting attribute: --by-type, --by-date, or --by-size.");
			return settings;
		}

		std::string_view file_type(const fs::path& file)
		{
			auto ext = path_text(file.extension());
			std::transform(ext.begin(), ext.end(), ext.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

			if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".gif" || ext == ".bmp" || ext == ".tiff")
				return "Images";
			if (ext == ".mp4" || ext == ".mov" || ext == ".avi" || ext == ".mkv" || ext == ".flv" || ext == ".wmv")
				return "Videos";
			if (ext == ".mp3" || ext == ".wav" || ext == ".flac" || ext == ".aac" || ext == ".ogg")
				return "Audio";
			if (ext == ".pdf" || ext == ".docx" || ext == ".doc" || ext == ".txt" || ext == ".rtf" || ext == ".odt")
				return "Documents";
			if (ext == ".zip" || ext == ".rar" || ext == ".7z" || ext == ".tar" || ext == ".gz" || ext == ".bz2")
				return "Archives";
			if (ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".c" || ext == ".py" || ext == ".js" || ext == ".java")
				return "Code";
			if (ext == ".html" || ext == ".css" || ext == ".ts" || ext == ".json" || ext == ".xml")
				return "Web";
			return "Other";
		}

		fs::path category_path(const fs::path& file, const std::vector<SortCriterion>& criteria)
		{
			fs::path category;
			for (auto criterion : criteria)
			{
				switch (criterion)
				{
				case SortCriterion::Type:
					category /= file_type(file);
					break;
				case SortCriterion::Date:
					category /= std::to_string(file_creation_year(file));
					break;
				case SortCriterion::Size:
					auto size = fs::file_size(file);
					category /= size < 1'000'000 ? "Small" : (size < 10'000'000 ? "Medium" : "Large");
					break;
				}
			}
			return category;
		}

		class StagedFile
		{
		public:
			StagedFile(const fs::path& parent, const fs::path& name)
			{
				static std::atomic<size_t> nextId = 0;
				do
				{
					directory = parent / (".clean-sort-" + std::to_string(nextId++));
				} while (!fs::create_directory(directory));
				temporary = directory / name;
			}

			~StagedFile()
			{
				std::error_code error;
				fs::remove(temporary, error);
#ifdef _WIN32
				if (error)
				{
					const auto attributes = GetFileAttributesW(temporary.c_str());
					if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) &&
						!(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
					{
						const auto writable = attributes & ~FILE_ATTRIBUTE_READONLY;
						SetFileAttributesW(temporary.c_str(), writable ? writable : FILE_ATTRIBUTE_NORMAL);
						fs::remove(temporary, error);
					}
				}
#endif
				fs::remove(directory, error);
			}

			StagedFile(const StagedFile&) = delete;
			StagedFile& operator=(const StagedFile&) = delete;

			const fs::path& file() const { return temporary; }

		private:
			fs::path directory;
			fs::path temporary;
		};

		void create_shortcut(const fs::path& source, const fs::path& target)
		{
#ifdef _WIN32
			auto require_success = [&](HRESULT result)
			{
				if (FAILED(result))
					throw fs::filesystem_error("Could not create shortcut", source, target,
						std::error_code(result, std::system_category()));
			};
			require_success(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
			struct Apartment
			{
				~Apartment() { CoUninitialize(); }
			} apartment;
			auto release = [](IUnknown* object) { object->Release(); };

			IShellLinkW* shortcut = nullptr;
			require_success(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
				reinterpret_cast<void**>(&shortcut)));
			std::unique_ptr<IShellLinkW, decltype(release)> link(shortcut, release);
			require_success(link->SetPath(source.c_str()));

			IPersistFile* storage = nullptr;
			require_success(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&storage)));
			std::unique_ptr<IPersistFile, decltype(release)> file(storage, release);
			require_success(file->Save(target.c_str(), TRUE));
#else
			fs::create_symlink(source, target);
#endif
		}

		bool sort_file(const fs::path& source, const fs::path& destination, const SortSettings& settings)
		{
			const auto category = category_path(source, settings.criteria);
			auto parent = destination;
			for (const auto& component : category)
			{
				parent /= component;
				if (is_filesystem_link(parent))
					throw std::runtime_error("Sort category points to another directory: " + path_text(parent));
				fs::create_directory(parent);
			}
			auto target = parent / source.filename();
			fs::path stagingName = "file";
#ifdef _WIN32
			if (settings.action == SortAction::Link)
			{
				target += ".lnk";
				stagingName += ".lnk";
			}
#endif
			const auto status = fs::symlink_status(target);
			if (fs::exists(status))
			{
				if (!settings.overwrite) return false;
				std::error_code error;
				if (!fs::is_symlink(status) && fs::equivalent(source, target, error)) return false;
			}

			if (settings.action == SortAction::Move)
			{
				if (!settings.overwrite) return move_without_replacing(source, target);
				fs::rename(source, target);
				return true;
			}

			// Publish completed copies and links without opening an existing target.
			StagedFile staged(parent, stagingName);
			const auto& temporary = staged.file();
			if (settings.action == SortAction::Link) create_shortcut(source, temporary);
			else fs::copy_file(source, temporary);
			if (!settings.overwrite) return move_without_replacing(temporary, target);
			fs::rename(temporary, target);
			return true;
		}

		void perform_sort(const fs::path& source, const fs::path& destination, const SortSettings& settings)
		{
			const bool inPlace = fs::equivalent(source, destination);
			std::vector<fs::path> files;
			for (fs::recursive_directory_iterator it(source), end; it != end; ++it)
			{
				const auto& path = it->path();
				if (is_internal_path_component(path.filename()) || is_filesystem_link(path) ||
					(!inPlace && it->is_directory() && fs::equivalent(path, destination)))
				{
					it.disable_recursion_pending();
					continue;
				}
#ifdef _WIN32
				if (settings.action == SortAction::Link &&
					CompareStringOrdinal(path.extension().c_str(), -1, L".lnk", -1, TRUE) == CSTR_EQUAL)
					continue;
#endif
				if (it->is_regular_file()) files.push_back(path);
			}

			std::cout << "Found " << files.size() << " files.\n";
			std::mutex output;
			std::atomic<size_t> next = 0, failed = 0;
			auto worker = [&]()
			{
				for (size_t i = next++; i < files.size(); i = next++)
				{
					const auto& file = files[i];
					try
					{
						if (!sort_file(file, destination, settings))
						{
							std::lock_guard lock(output);
							std::cout << "Skipping existing file for: " << std::quoted(path_text(file)) << '\n';
						}
					}
					catch (const std::exception& error)
					{
						++failed;
						std::lock_guard lock(output);
						std::cerr << "Error processing " << std::quoted(path_text(file)) << ": " << error.what() << '\n';
					}
				}
			};

			{
				std::vector<std::jthread> workers;
				const auto threads = (std::min)(settings.threads, files.size());
				for (size_t i = 0; i < threads; ++i) workers.emplace_back(worker);
			}
			if (failed) throw std::runtime_error("Sorting finished with " + std::to_string(failed) + " failed file operations.");
			std::cout << "File sorting completed successfully.\n";
		}
	}

	std::unique_ptr<Command> create_command(std::string_view command)
	{
		if (command == "help" || command == "--help") return std::make_unique<HelpCommand>();
		if (command == "version" || command == "--version") return std::make_unique<VersionCommand>();
		if (command == "sort") return std::make_unique<SortCommand>();
		if (command == "listen") return std::make_unique<ListenCommand>();
		if (command == "execute") return std::make_unique<ExecuteCommand>();
		return nullptr;
	}

	void print_help()
	{
		std::cout
			<< "Clean - A File Cleaning Utility\n\n"
			<< "Usage: clean [command] [options]\n\n"
			<< "Available Commands:\n"
			<< "\thelp        Show this help message\n"
			<< "\tversion     Show version information\n"
			<< "\tsort        Organize files by type, date, or size\n"
			<< "\tlisten      Learn from file changes in subdirectories\n"
			<< "\texecute     Suggest moves learned by listen\n\n"
			<< "Use 'clean [command] --help' for more information on a command.\n";
	}

	void HelpCommand::execute(const std::vector<std::string_view>&)
	{
		print_help();
	}

	void VersionCommand::execute(const std::vector<std::string_view>&)
	{
		std::cout << "Clean version " << version << '\n';
	}

	void ListenCommand::execute(const std::vector<std::string_view>& options)
	{
		bool once = false;
		int interval = 2;
		for (size_t i = 0; i < options.size(); ++i)
		{
			if (options[i] == "--help" || options[i] == "-h")
			{
				std::cout << "Usage: clean listen [--once] [--interval seconds]\n"
					<< "Run from the top-level directory. Only files in subdirectories are observed.\n";
				return;
			}
			else if (options[i] == "--once") once = true;
			else if (options[i] == "--interval" && i + 1 < options.size())
				interval = parse_number(options[++i], 1, 3600, "Interval must be between 1 and 3600 seconds.");
			else throw std::runtime_error("Unknown listen option. Use clean listen --help.");
		}
		listen_for_moves(fs::current_path(), once, interval);
	}

	void ExecuteCommand::execute(const std::vector<std::string_view>& options)
	{
		bool automatic = false;
		for (auto option : options)
		{
			if (option == "--help" || option == "-h")
			{
				std::cout << "Usage: clean execute [--auto]\n"
					<< "Approve moves one by one. --auto requires prior accepted suggestions.\n";
				return;
			}
			else if (option == "--auto") automatic = true;
			else throw std::runtime_error("Unknown execute option. Use clean execute --help.");
		}
		review_moves(fs::current_path(), automatic);
	}

	void SortCommand::print_sort_help() const
	{
		std::cout
			<< "Usage: clean sort <source_directory> [destination_directory] [options]\n\n"
			<< "The destination defaults to the current directory. Files are copied by default.\n"
			<< "Priority is a number from 1 to 3. Unnumbered attributes fill free slots in command order.\n\n"
			<< "\t--by-type [priority], -bt       Group by file type\n"
			<< "\t--by-date [priority], -bd       Group by creation year (modification year if unavailable)\n"
			<< "\t--by-size [priority], -bs       Group by file size\n"
			<< "\t--move, -m                      Move files\n"
			<< "\t--no-copy, -nc                   Create shortcuts (symbolic links on Unix)\n"
			<< "\t--overwrite, -o                 Replace existing destination files\n"
			<< "\t--no-git, -ngit                  Accepted for compatibility\n"
			<< "\t--threads <num>, -t             Number of workers (1 to 8)\n"
			<< "\t--see-example, -e                Show an example layout\n"
			<< "\t--help, -h                      Show this help message\n\n"
			<< "Example: clean sort source destination --by-type 1 --by-date 2 --move\n";
	}

	void SortCommand::print_sort_example() const
	{
		std::cout
			<< "clean sort source destination --by-type 1 --by-date 2 --move --threads 4\n\n"
			<< "Example output:\n"
			<< "  destination/Images/2023/image.jpg\n"
			<< "  destination/Documents/2022/document.pdf\n"
			<< "  destination/Videos/2021/video.mp4\n";
	}

	void SortCommand::execute(const std::vector<std::string_view>& options)
	{
		if (options.empty()) throw std::runtime_error("Provide a source directory. Use clean sort --help.");
		if (options.front() == "--help" || options.front() == "-h")
		{
			print_sort_help();
			return;
		}
		if (options.front() == "--see-example" || options.front() == "-e")
		{
			print_sort_example();
			return;
		}

		const bool hasDestination = options.size() > 1 && !options[1].starts_with('-');
		const auto settings = parse_sort_options(options, hasDestination ? 2 : 1);
		if (options.front().empty() || (hasDestination && options[1].empty()))
			throw std::runtime_error("Directory arguments cannot be empty.");
		const auto source = fs::weakly_canonical(fs::absolute(path_from_text(options.front())));
		if (!fs::is_directory(source))
			throw std::runtime_error("Source is missing or is not a directory: " + path_text(source));

		const auto destination = hasDestination
			? fs::weakly_canonical(fs::absolute(path_from_text(options[1])))
			: fs::current_path();
		if (std::ranges::any_of(source, is_internal_path_component) ||
			std::ranges::any_of(destination, is_internal_path_component))
			throw std::runtime_error("Cannot sort from or into a Git or Clean metadata directory.");
		fs::create_directories(destination);
		std::cout << "Sorting files from " << bold(path_text(source)) << " to " << bold(path_text(destination)) << '\n';
		perform_sort(source, destination, settings);
	}
}
