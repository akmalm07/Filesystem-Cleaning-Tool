#pragma once

#include "suggestions.h"
#include "systems.h"

#include <optional>
#include <set>

namespace clean
{
	using Snapshot = std::map<fs::path, FileRecord>;

	struct FileChange
	{
		std::string kind;
		FileRecord file;
		fs::path destination;
	};

	struct LearningState
	{
		Snapshot snapshot;
		std::vector<MoveExample> observations;
		std::vector<FileChange> changes;
		std::set<std::pair<fs::path, fs::path>> declined;
		int accepted = 0;
		int rejected = 0;
		bool needsMigration = false;
	};

	bool valid_learning_path(const fs::path& path);
	bool matches_snapshot(const fs::path& path, const FileRecord& record);

	class LearningStore
	{
	public:
		explicit LearningStore(const fs::path& root);
		~LearningStore();

		const fs::path& directory() const { return stateDir; }
		std::optional<LearningState> load() const;
		void save(const LearningState& state) const;
		void move_file(const LearningState& state, const FileRecord& source, const fs::path& target,
			const FileIdentity& identity) const;

	private:
		struct Lock;
		struct PendingMove;
		fs::path root;
		fs::path stateDir;
		std::unique_ptr<Lock> lock;

		void stage(const LearningState& state) const;
		void commit() const;
		void write_pending(const PendingMove& move) const;
		void discard_pending() const;
		void recover() const;
	};
}
