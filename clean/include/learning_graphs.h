#pragma once

#include "learning_state.h"

namespace clean
{
	using MoveProposals = std::vector<std::pair<FileRecord, MoveSuggestion>>;

	bool learning_graphs_are_stale(const fs::path& directory);
	void write_learning_graphs(const fs::path& directory, const LearningState& state,
		const MoveProposals& proposals = {});
}
