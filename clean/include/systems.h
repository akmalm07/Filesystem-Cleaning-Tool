#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace clean
{
	struct FileIdentity
	{
		uint64_t volume;
		uint64_t index;

		bool operator==(const FileIdentity&) const = default;
	};

	std::string path_text(const std::filesystem::path& path);
	std::filesystem::path path_from_text(std::string_view text);
	bool is_internal_path_component(const std::filesystem::path& path);
	bool is_filesystem_link(const std::filesystem::path& path);
	bool has_link_component(const std::filesystem::path& root, const std::filesystem::path& relative);
	std::optional<FileIdentity> file_identity(const std::filesystem::path& path);
	bool move_without_replacing(const std::filesystem::path& source, const std::filesystem::path& target);
}
