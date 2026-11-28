#include "headers.h"
#include "learning.h"
#include "learning_graphs.h"
#include "learning_state.h"

#include <iomanip>
#include <stdexcept>
#include <tuple>

namespace clean
{
	namespace
	{
		enum class Decision { Approve, Decline, Stop };

		Snapshot scan(const fs::path& root)
		{
			Snapshot files;
			fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied), end;
			for (; it != end; ++it)
			{
				std::error_code ec;
				if (is_internal_path_component(it->path().filename()) || is_filesystem_link(it->path()))
				{
					it.disable_recursion_pending();
					continue;
				}
				fs::path relative = it->path().lexically_relative(root);
				if (!it->is_regular_file(ec) || relative.parent_path().empty() || !valid_learning_path(relative)) continue;
				auto size = it->file_size(ec);
				if (ec) continue;
				auto modified = it->last_write_time(ec);
				if (ec) continue;
				files[relative] = { relative, size, modified.time_since_epoch().count() };
			}
			return files;
		}

		bool update_snapshot(LearningState& state, Snapshot current)
		{
			const auto previousChanges = state.changes.size();
			std::vector<FileRecord> removed, added;
			for (const auto& [path, old] : state.snapshot)
			{
				auto found = current.find(path);
				if (found == current.end()) removed.push_back(old);
				else if (found->second.size != old.size || found->second.modified != old.modified)
					state.changes.push_back({ "modified", found->second, {} });
			}
			for (const auto& [path, file] : current)
				if (!state.snapshot.contains(path)) added.push_back(file);

			using Signature = std::tuple<uintmax_t, long long, fs::path>;
			struct Candidates
			{
				std::vector<size_t> removed;
				std::vector<size_t> added;
			};
			auto signature = [](const FileRecord& file) -> Signature {
				return { file.size, file.modified, file.path.extension() };
			};
			std::map<Signature, Candidates> groups;
			for (size_t i = 0; i < removed.size(); ++i)
				groups[signature(removed[i])].removed.push_back(i);
			for (size_t i = 0; i < added.size(); ++i)
			{
				auto group = groups.find(signature(added[i]));
				if (group != groups.end()) group->second.added.push_back(i);
			}

			std::vector<bool> matchedRemoved(removed.size()), matchedAdded(added.size());
			auto match_unique = [&](const Candidates& group)
			{
				if (group.removed.size() != 1 || group.added.size() != 1) return;
				const auto oldIndex = group.removed.front(), newIndex = group.added.front();
				const auto& old = removed[oldIndex];
				const auto& moved = added[newIndex];
				if (old.path.parent_path() == moved.path.parent_path()) return;
				state.observations.push_back({ old, moved.path.parent_path() });
				state.changes.push_back({ "moved", old, moved.path });
				matchedRemoved[oldIndex] = true;
				matchedAdded[newIndex] = true;
			};
			for (auto& [key, group] : groups)
			{
				if (group.added.empty()) continue;
				if (group.removed.size() > 1 || group.added.size() > 1)
				{
					// Resolve unique filenames on both sides before using metadata alone.
					std::map<fs::path, Candidates> byName;
					for (auto i : group.removed) byName[removed[i].path.filename()].removed.push_back(i);
					for (auto i : group.added) byName[added[i].path.filename()].added.push_back(i);
					for (const auto& [name, candidates] : byName) match_unique(candidates);
					std::erase_if(group.removed, [&](size_t i) { return matchedRemoved[i]; });
					std::erase_if(group.added, [&](size_t i) { return matchedAdded[i]; });
				}
				match_unique(group);
			}
			for (size_t i = 0; i < removed.size(); ++i)
				if (!matchedRemoved[i]) state.changes.push_back({ "deleted", removed[i], {} });
			for (size_t i = 0; i < added.size(); ++i)
				if (!matchedAdded[i]) state.changes.push_back({ "added", added[i], {} });


			state.snapshot = std::move(current);
			return state.changes.size() != previousChanges;
		}

		void poll(const fs::path& root, const LearningStore& store, LearningState& state)
		{
			const bool changed = update_snapshot(state, scan(root));
			const bool saveNeeded = changed || state.needsMigration;
			if (saveNeeded)
			{
				store.save(state);
				state.needsMigration = false;
			}
			if (saveNeeded || learning_graphs_are_stale(store.directory()))
				write_learning_graphs(store.directory(), state);
			std::cout << "Scanned " << state.snapshot.size() << " files. Learned " << state.observations.size()
				<< " moves. Graph: " << std::quoted(path_text(store.directory() / "graph.svg")) << std::endl;
		}

		Decision ask_to_move(const fs::path& path, const MoveSuggestion& suggestion)
		{
			std::cout << "Reason: " << suggestion.reason << '\n';
			for (std::string answer;;)
			{
				std::cout << "Move " << std::quoted(path_text(path)) << " to "
					<< std::quoted(path_text(suggestion.destination)) << "? [y/n/q] " << std::flush;
				if (!std::getline(std::cin, answer) || answer == "q" || answer == "Q") return Decision::Stop;
				if (answer == "y" || answer == "Y") return Decision::Approve;
				if (answer == "n" || answer == "N") return Decision::Decline;
				std::cout << "Please enter y, n, or q.\n";
			}
		}

		void record_move(LearningState& state, const FileRecord& source, const fs::path& target, bool approved)
		{
			if (approved)
			{
				++state.accepted;
				state.observations.push_back({ source, target.parent_path(), true });
			}
			state.changes.push_back({ "moved", source, target });
			state.snapshot.erase(source.path);
			state.snapshot[target] = { target, source.size, source.modified };
		}

		void review(const fs::path& root, const LearningStore& store, LearningState state, bool automatic)
		{
			const SuggestionModel model(state.observations);
			MoveProposals proposals;
			size_t moved = 0;
			for (const auto& [path, record] : scan(root))
			{
				auto suggestion = model.suggest(record);
				const auto& destination = suggestion.destination;
				if (!valid_learning_path(destination) || destination == path.parent_path() ||
					state.declined.contains({ path, destination })) continue;

				const auto source = root / path;
				const auto target = destination / path.filename();
				if (has_link_component(root, path) || has_link_component(root, target) ||
					fs::exists(fs::symlink_status(root / target))) continue;
				const auto identity = file_identity(source);
				if (!identity || !matches_snapshot(source, record)) continue;

				proposals.emplace_back(record, suggestion);
				const auto decision = automatic ? Decision::Approve : ask_to_move(path, suggestion);
				if (decision == Decision::Stop) break;
				if (has_link_component(root, path) || file_identity(source) != identity ||
					!matches_snapshot(source, record))
				{
					std::cout << "Skipped changed file: " << std::quoted(path_text(path)) << '\n';
					continue;
				}
				if (decision == Decision::Decline)
				{
					++state.rejected;
					state.declined.emplace(path, destination);
					store.save(state);
					continue;
				}
				if (has_link_component(root, target) || fs::exists(fs::symlink_status(root / target))) continue;

				record_move(state, record, target, !automatic);
				store.move_file(state, record, target, *identity);
				++moved;
				std::cout << "Moved " << std::quoted(path_text(path)) << " to " << std::quoted(path_text(target)) << '\n';
			}
			write_learning_graphs(store.directory(), state, proposals);
			std::cout << "Suggestion graph: " << std::quoted(path_text(store.directory() / "suggestions.svg")) << '\n';
			std::cout << "Suggested " << proposals.size() << ", moved " << moved << ". Accepted: "
				<< state.accepted << ", rejected: " << state.rejected << ".\n";
		}
	}

	void listen_for_moves(const fs::path& directory, bool once, int interval)
	{
		const auto root = fs::weakly_canonical(directory);
		const LearningStore store(root);
		auto saved = store.load();
		LearningState state;
		if (saved) state = std::move(*saved);
		else
		{
			state.snapshot = scan(root);
			store.save(state);
			write_learning_graphs(store.directory(), state);
			std::cout << "Baseline saved for " << state.snapshot.size() << " files. Watching subdirectories only.\n";
			if (once) return;
		}

		if (once)
		{
			poll(root, store, state);
			return;
		}
		std::cout << "Listening every " << interval << " seconds. Press Ctrl+C to stop.\n";
		while (true)
		{
			std::this_thread::sleep_for(std::chrono::seconds(interval));
			poll(root, store, state);
		}
	}

	void review_moves(const fs::path& directory, bool automatic)
	{
		const auto root = fs::weakly_canonical(directory);
		std::optional<LearningStore> store;
		if (fs::exists(root / ".clean")) store.emplace(root);
		auto state = store ? store->load() : std::nullopt;
		if (automatic && (!state || state->accepted < 3 || state->accepted / 3 < state->rejected))
			throw std::runtime_error("Automatic mode needs at least 3 accepted suggestions and 3 accepts per rejection.");
		if (state && !state->observations.empty())
		{
			review(root, *store, std::move(*state), automatic);
			return;
		}
		std::cout << "No moves learned yet. Run clean listen and organize files inside subdirectories first.\n";
	}
}
