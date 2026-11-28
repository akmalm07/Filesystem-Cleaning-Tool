#include "headers.h"
#include "learning_state.h"

#include <cerrno>
#include <iomanip>
#include <stdexcept>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace clean
{
	namespace
	{
		constexpr auto stateName = "state.txt";
		constexpr auto stagedState = "state.tmp";
		constexpr auto pendingMove = "move.pending";
		constexpr auto stagedMove = "move.pending.tmp";

		fs::path decode_state_path(std::string_view text, [[maybe_unused]] bool& legacyEncoding)
		{
#ifdef _WIN32
			try
			{
				return path_from_text(text);
			}
			catch (const std::system_error&)
			{
				// Older Windows builds could save paths in the active code page.
				const auto size = static_cast<int>(text.size());
				const auto length = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
				if (!length) throw;
				std::wstring wide(length, L'\0');
				if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), length))
					throw;
				legacyEncoding = true;
				return fs::path(wide);
			}
#else
			return path_from_text(text);
#endif
		}

		struct StateReader
		{
			std::istream& input;
			bool legacyEncoding = false;

			fs::path path(bool allowEmpty = false)
			{
				std::string text;
				if (!(input >> std::quoted(text))) throw std::runtime_error("Invalid clean state path.");
				auto path = decode_state_path(text, legacyEncoding);
				if (!(allowEmpty && path.empty()) && !valid_learning_path(path))
					throw std::runtime_error("Invalid clean state path.");
				return path;
			}

			FileRecord record()
			{
				FileRecord record;
				record.path = path();
				if (!(input >> record.size >> record.modified)) throw std::runtime_error("Invalid clean file record.");
				return record;
			}
		};

		std::ostream& write_record(std::ostream& output, const FileRecord& record)
		{
			return output << std::quoted(path_text(record.path)) << ' ' << record.size << ' ' << record.modified;
		}

		std::ofstream open_staging_file(const fs::path& path)
		{
			if (is_filesystem_link(path))
				throw std::runtime_error("Clean state paths must not be links.");
			std::ofstream output(path, std::ios::trunc);
			if (!output) throw std::runtime_error("Could not save clean state.");
			return output;
		}

		void finish_staging(std::ofstream& output)
		{
			output.close();
			if (!output) throw std::runtime_error("Could not save clean state.");
		}
	}

	struct LearningStore::Lock
	{
		explicit Lock(const fs::path& path)
		{
			if (is_filesystem_link(path)) throw std::runtime_error("Clean state paths must not be links.");
#ifdef _WIN32
			handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
				OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (handle != INVALID_HANDLE_VALUE) return;
			const auto error = GetLastError();
			if (error != ERROR_SHARING_VIOLATION)
				throw fs::filesystem_error("Could not lock Clean state", path,
					std::error_code(error, std::system_category()));
#else
			handle = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
			if (handle < 0)
				throw fs::filesystem_error("Could not open Clean state lock", path, { errno, std::generic_category() });
			if (flock(handle, LOCK_EX | LOCK_NB) == 0) return;
			const auto error = errno;
			close(handle);
			if (error != EWOULDBLOCK)
				throw fs::filesystem_error("Could not lock Clean state", path, { error, std::generic_category() });
#endif
			throw std::runtime_error("Another Clean command is using this directory's state. Stop it and retry.");
		}

		~Lock()
		{
#ifdef _WIN32
			CloseHandle(handle);
#else
			close(handle);
#endif
		}

		Lock(const Lock&) = delete;
		Lock& operator=(const Lock&) = delete;

	private:
#ifdef _WIN32
		HANDLE handle;
#else
		int handle;
#endif
	};

	struct LearningStore::PendingMove
	{
		fs::path source;
		fs::path target;
		FileIdentity identity;
	};

	bool valid_learning_path(const fs::path& path)
	{
		if (path.empty() || path.has_root_path()) return false;
		for (const auto& part : path)
			if (part == ".." || part == "." || is_internal_path_component(part)) return false;
		return true;
	}

	bool matches_snapshot(const fs::path& path, const FileRecord& record)
	{
		std::error_code error;
		const auto size = fs::file_size(path, error);
		if (error || size != record.size) return false;
		const auto modified = fs::last_write_time(path, error);
		return !error && modified.time_since_epoch().count() == record.modified;
	}

	LearningStore::LearningStore(const fs::path& directory)
		: root(directory), stateDir(root / ".clean")
	{
		if (is_filesystem_link(stateDir)) throw std::runtime_error("Clean state paths must not be links.");
		fs::create_directories(stateDir);
		lock = std::make_unique<Lock>(stateDir / "lock");
		recover();
	}

	LearningStore::~LearningStore() = default;

	std::optional<LearningState> LearningStore::load() const
	{
		const auto path = stateDir / stateName;
		std::ifstream input(path);
		if (!input)
		{
			if (fs::exists(path)) throw std::runtime_error("Could not read clean state.");
			return std::nullopt;
		}

		LearningState state;
		std::string version;
		if (!(input >> version >> state.accepted >> state.rejected) ||
			(version != "CLEAN1" && version != "CLEAN2"))
			throw std::runtime_error("Unknown clean state version.");

		StateReader reader{ input };
		for (char type; input >> type;)
		{
			switch (type)
			{
			case 'S':
			{
				auto record = reader.record();
				state.snapshot[record.path] = record;
				break;
			}
			case 'O':
			case 'A':
				state.observations.push_back({ reader.record(), reader.path(), type == 'A' });
				break;
			case 'C':
			{
				auto record = reader.record();
				std::string kind;
				if (!(input >> std::quoted(kind))) throw std::runtime_error("Invalid clean change record.");
				state.changes.push_back({ std::move(kind), std::move(record), reader.path(true) });
				break;
			}
			case 'R':
			{
				auto source = reader.path();
				state.declined.emplace(std::move(source), reader.path());
				break;
			}
			default:
				throw std::runtime_error("Invalid clean state record type.");
			}
		}
		if (input.bad()) throw std::runtime_error("Could not read clean state.");
		state.needsMigration = version == "CLEAN1" || reader.legacyEncoding;
		return state;
	}

	void LearningStore::stage(const LearningState& state) const
	{
		auto output = open_staging_file(stateDir / stagedState);
		output << "CLEAN2 " << state.accepted << ' ' << state.rejected << '\n';
		for (const auto& [path, record] : state.snapshot)
			write_record(output << "S ", record) << '\n';
		for (const auto& observation : state.observations)
			write_record(output << (observation.approved ? "A " : "O "), observation.file)
				<< ' ' << std::quoted(path_text(observation.destination)) << '\n';
		for (const auto& change : state.changes)
			write_record(output << "C ", change.file)
				<< ' ' << std::quoted(change.kind) << ' ' << std::quoted(path_text(change.destination)) << '\n';
		for (const auto& [source, target] : state.declined)
			output << "R " << std::quoted(path_text(source)) << ' ' << std::quoted(path_text(target)) << '\n';
		finish_staging(output);
	}

	void LearningStore::commit() const
	{
		fs::rename(stateDir / stagedState, stateDir / stateName);
	}

	void LearningStore::save(const LearningState& state) const
	{
		stage(state);
		commit();
	}

	void LearningStore::write_pending(const PendingMove& move) const
	{
		const auto temporary = stateDir / stagedMove;
		auto output = open_staging_file(temporary);
		output << "CLEAN_MOVE1 " << std::quoted(path_text(move.source)) << ' '
			<< std::quoted(path_text(move.target)) << ' ' << move.identity.volume << ' '
			<< move.identity.index << '\n';
		finish_staging(output);
		fs::rename(temporary, stateDir / pendingMove);
	}

	void LearningStore::discard_pending() const
	{
		fs::remove(stateDir / stagedState);
		fs::remove(stateDir / pendingMove);
	}

	void LearningStore::recover() const
	{
		const auto journal = stateDir / pendingMove;
		if (!fs::exists(fs::symlink_status(journal))) return;
		if (is_filesystem_link(journal)) throw std::runtime_error("Clean state paths must not be links.");

		PendingMove move{};
		{
			std::ifstream input(journal);
			std::string version;
			if (!(input >> version) || version != "CLEAN_MOVE1")
				throw std::runtime_error("Invalid pending clean move.");
			StateReader reader{ input };
			move.source = reader.path();
			move.target = reader.path();
			if (!(input >> move.identity.volume >> move.identity.index))
				throw std::runtime_error("Invalid pending clean move.");
		}

		if (has_link_component(root, move.source) || has_link_component(root, move.target))
			throw std::runtime_error("Could not recover clean move: a path now points elsewhere.");
		const auto atSource = file_identity(root / move.source) == move.identity;
		const auto atTarget = file_identity(root / move.target) == move.identity;
		if (atSource == atTarget)
			throw std::runtime_error("Could not recover clean move from " + path_text(move.source) +
				" to " + path_text(move.target) + ": expected the original file at exactly one path.");

		if (atSource)
		{
			discard_pending();
			return;
		}

		const auto staged = stateDir / stagedState;
		if (is_filesystem_link(staged)) throw std::runtime_error("Clean state paths must not be links.");
		if (fs::exists(staged)) commit();
		else if (!fs::is_regular_file(stateDir / stateName))
			throw std::runtime_error("Could not recover clean move: saved history is missing.");
		fs::remove(journal);
	}

	void LearningStore::move_file(const LearningState& state, const FileRecord& sourceRecord, const fs::path& relativeTarget,
		const FileIdentity& identity) const
	{
		const auto source = root / sourceRecord.path;
		const auto target = root / relativeTarget;
		stage(state);
		write_pending({ sourceRecord.path, relativeTarget, identity });
		try
		{
			if (has_link_component(root, relativeTarget))
				throw std::runtime_error("The destination now points elsewhere: " + path_text(target));
			fs::create_directories(target.parent_path());
			if (has_link_component(root, sourceRecord.path) || has_link_component(root, relativeTarget) ||
				file_identity(source) != identity || !matches_snapshot(source, sourceRecord))
				throw std::runtime_error("File changed before the move: " + path_text(source));
			if (!move_without_replacing(source, target))
				throw std::runtime_error("The destination already exists: " + path_text(target));
		}
		catch (...)
		{
			// Leave the journal when the filesystem may already contain the moved file.
			if (file_identity(target) != identity) discard_pending();
			throw;
		}

		if (file_identity(target) != identity)
			throw std::runtime_error("File changed during the move. Check " + path_text(source) +
				" and " + path_text(target) + ".");
		try
		{
			commit();
		}
		catch (...)
		{
			if (has_link_component(root, sourceRecord.path) || has_link_component(root, relativeTarget) ||
				file_identity(target) != identity || !move_without_replacing(target, source))
				throw std::runtime_error("Could not save clean state or restore the original path. Check " +
					path_text(source) + " and " + path_text(target) + ".");
			discard_pending();
			throw;
		}
		fs::remove(stateDir / pendingMove);
	}
}
