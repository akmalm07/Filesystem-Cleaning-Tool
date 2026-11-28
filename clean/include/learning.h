#pragma once

#include <filesystem>

namespace clean
{
	void listen_for_moves(const std::filesystem::path& directory, bool once, int interval);
	void review_moves(const std::filesystem::path& directory, bool automatic);
}
