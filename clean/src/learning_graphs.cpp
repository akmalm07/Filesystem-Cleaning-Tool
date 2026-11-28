#include "headers.h"
#include "learning_graphs.h"

#include <array>
#include <cctype>
#include <stdexcept>

namespace clean
{
	namespace
	{
		constexpr auto activityGraph = "graph.svg";
		constexpr auto suggestionsGraph = "suggestions.svg";

		using Point = std::array<double, 17>;

		struct Center
		{
			Point point{};
			fs::path destination;
			int members = 0;
		};

		std::string escape_svg(std::string_view value)
		{
			std::string result;
			for (char c : value)
			{
				if (c == '&') result += "&amp;";
				else if (c == '<') result += "&lt;";
				else if (c == '>') result += "&gt;";
				else if (c == '"') result += "&quot;";
				else result += c;
			}
			return result;
		}

		Point features(const FileRecord& file)
		{
			Point point{};
			std::string extension = path_text(file.path.extension());
			std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			unsigned int hash = 2166136261u;
			for (unsigned char c : extension) hash = (hash ^ c) * 16777619u;
			point[hash % 16] = 2.0;
			point[16] = std::log2(static_cast<double>(file.size) + 1.0) / 20.0;
			return point;
		}

		double distance(const Point& a, const Point& b)
		{
			double total = 0;
			for (size_t i = 0; i < a.size(); ++i) total += (a[i] - b[i]) * (a[i] - b[i]);
			return total;
		}

		std::vector<Center> cluster_activity(const std::vector<MoveExample>& observations)
		{
			std::vector<Center> centers;
			std::set<fs::path> destinations;
			for (const auto& observation : observations) destinations.insert(observation.destination);
			if (destinations.empty()) return centers;
			for (const auto& destination : destinations)
			{
				if (centers.size() == 8) break;
				for (const auto& observation : observations)
					if (observation.destination == destination)
					{
						centers.push_back({ features(observation.file), destination });
						break;
					}
			}

			std::vector<size_t> assignment(observations.size());
			for (int iteration = 0; iteration < 30; ++iteration)
			{
				std::vector<Point> sums(centers.size());
				std::vector<int> counts(centers.size());
				for (size_t i = 0; i < observations.size(); ++i)
				{
					Point point = features(observations[i].file);
					size_t best = 0;
					for (size_t j = 1; j < centers.size(); ++j)
						if (distance(point, centers[j].point) < distance(point, centers[best].point)) best = j;
					assignment[i] = best;
					counts[best]++;
					for (size_t n = 0; n < point.size(); ++n) sums[best][n] += point[n];
				}
				bool unchanged = true;
				for (size_t j = 0; j < centers.size(); ++j)
				{
					if (!counts[j]) continue;
					for (size_t n = 0; n < sums[j].size(); ++n) sums[j][n] /= counts[j];
					if (distance(sums[j], centers[j].point) > 0.000001) unchanged = false;
					centers[j].point = sums[j];
				}
				if (unchanged) break;
			}

			for (size_t j = 0; j < centers.size(); ++j)
			{
				std::map<fs::path, int> votes;
				for (size_t i = 0; i < observations.size(); ++i)
					if (assignment[i] == j) votes[observations[i].destination]++;
				int bestVotes = 0;
				for (const auto& [destination, count] : votes)
				{
					centers[j].members += count;
					if (count > bestVotes)
					{
						bestVotes = count;
						centers[j].destination = destination;
					}
				}
			}
			return centers;
		}

		void render_suggestions(std::ostream& graph, const LearningState& state, const MoveProposals& proposals)
		{
			SuggestionModel model(state.observations);
			auto points = model.plot_examples();
			for (const auto& [file, proposal] : proposals)
				points.push_back(model.plot_suggestion(file, proposal));

			size_t lanes = model.cluster_count() + 1;
			size_t height = 180 + lanes * 54;
			graph << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"960\" height=\"" << height
				<< "\" viewBox=\"0 0 960 " << height << "\">\n";
			graph << "<rect width=\"100%\" height=\"100%\" fill=\"#111827\"/>"
				<< "<g fill=\"#e5e7eb\" font-family=\"Arial\" font-size=\"14\">\n"
				<< "<text x=\"32\" y=\"36\" font-size=\"22\">Clean: filename K-means and move suggestions</text>\n"
				<< "<text x=\"32\" y=\"64\">Blue: observed move | Green: approved move | Amber: proposed move</text>\n";
			if (points.empty())
				graph << "<text x=\"32\" y=\"92\">Observe some moves to populate this graph.</text>\n";
			for (size_t i = 0; i < lanes; ++i)
			{
				size_t y = 130 + i * 54;
				graph << "<path d=\"M 160 " << y << " H 910\" stroke=\"#374151\"/>"
					<< "<text x=\"32\" y=\"" << y + 5 << "\">";
				if (i < model.cluster_count()) graph << "Cluster " << i + 1;
				else graph << "No name cluster";
				graph << "</text>\n";
			}
			std::map<std::pair<size_t, int>, size_t> overlap;
			for (const auto& point : points)
			{
				double x = 160 + point.similarity * 750;
				size_t slot = overlap[{ point.cluster, static_cast<int>(x) / 11 }]++;
				const int offsets[] = { 0, -12, 12, -23, 23 };
				int y = 130 + static_cast<int>(point.cluster) * 54 + offsets[slot % 5];
				const char* color = point.proposed ? "#fbbf24" : (point.approved ? "#34d399" : "#60a5fa");
				graph << "<circle cx=\"" << x << "\" cy=\"" << y << "\" r=\"5\" fill=\"" << color
					<< "\"><title>" << escape_svg(point.label) << "</title></circle>\n";
			}
			graph << "<text x=\"150\" y=\"" << height - 47 << "\">0%</text>"
				<< "<text x=\"880\" y=\"" << height - 47 << "\">100%</text>"
				<< "<text x=\"393\" y=\"" << height - 20 << "\">Similarity to name cluster center</text></g></svg>\n";
		}

		void render_activity(std::ostream& graph, const LearningState& state)
		{
			const auto centers = cluster_activity(state.observations);
			graph << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"900\" height=\"540\" viewBox=\"0 0 900 540\">\n";
			graph << "<rect width=\"900\" height=\"540\" fill=\"#111827\"/><g fill=\"#e5e7eb\" font-family=\"Arial\">";
			graph << "<text x=\"40\" y=\"35\" font-size=\"20\">Clean: file changes and K-means clusters</text>";
			graph << "<text x=\"40\" y=\"510\">File size (log scale)</text><text x=\"40\" y=\"65\">Extension bucket</text></g>\n";
			graph << "<path d=\"M 60 80 V 470 H 850\" stroke=\"#9ca3af\" fill=\"none\"/>\n";
			const char* colors[] = { "#60a5fa", "#f472b6", "#34d399", "#fbbf24", "#a78bfa", "#fb7185", "#2dd4bf", "#f97316" };
			for (const auto& change : state.changes)
			{
				Point point = features(change.file);
				size_t bucket = 0;
				for (; bucket < 16 && point[bucket] == 0; ++bucket) {}
				double x = 60 + (std::min)(1.0, point[16]) * 790;
				double y = 470 - static_cast<double>(bucket) / 15.0 * 390;
				std::string color = "#9ca3af";
				if (!centers.empty())
				{
					size_t best = 0;
					for (size_t j = 1; j < centers.size(); ++j)
						if (distance(point, centers[j].point) < distance(point, centers[best].point)) best = j;
					color = colors[best];
				}
				graph << "<circle cx=\"" << x << "\" cy=\"" << y << "\" r=\"" << (change.kind == "moved" ? 6 : 4) << "\" fill=\"" << color << "\" opacity=\"0.8\"><title>";
				graph << escape_svg(change.kind + ": " + path_text(change.file.path));
				if (!change.destination.empty()) graph << escape_svg(" to " + path_text(change.destination));
				graph << "</title></circle>\n";
			}
			graph << "<g fill=\"#e5e7eb\" font-family=\"Arial\" font-size=\"12\">";
			for (size_t i = 0; i < centers.size(); ++i)
				graph << "<text x=\"" << 60 + (i % 4) * 200 << "\" y=\"" << 95 + (i / 4) * 18 << "\" fill=\"" << colors[i] << "\">" << escape_svg(path_text(centers[i].destination)) << " (" << centers[i].members << " moves)</text>";
			graph << "</g></svg>\n";
		}

		void publish_graph(const fs::path& path, const auto& render)
		{
			auto temporary = path;
			temporary += ".tmp";
			if (is_filesystem_link(temporary)) throw std::runtime_error("Clean graph staging path must not be a link.");
			std::ofstream output(temporary, std::ios::trunc);
			if (!output) throw std::runtime_error("Could not write graph: " + path_text(path));
			render(output);
			output.close();
			if (!output) throw std::runtime_error("Could not write graph: " + path_text(path));
			fs::rename(temporary, path);
		}
	}

	bool learning_graphs_are_stale(const fs::path& directory)
	{
		const auto stateTime = fs::last_write_time(directory / "state.txt");
		for (const auto* name : { activityGraph, suggestionsGraph })
		{
			const auto graph = directory / name;
			if (!fs::exists(graph) || fs::last_write_time(graph) < stateTime) return true;
		}
		return false;
	}

	void write_learning_graphs(const fs::path& directory, const LearningState& state, const MoveProposals& proposals)
	{
		publish_graph(directory / activityGraph, [&](std::ostream& output) { render_activity(output, state); });
		publish_graph(directory / suggestionsGraph, [&](std::ostream& output) { render_suggestions(output, state, proposals); });
	}
}
