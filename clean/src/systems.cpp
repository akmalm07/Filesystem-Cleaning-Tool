#include "headers.h"
#include "systems.h"

#include <cerrno>
#include <cctype>
#ifdef __linux__
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <cstdio>
#endif

namespace clean
{
	namespace fs = std::filesystem;

	std::string path_text(const fs::path& path)
	{
		auto text = path.generic_u8string();
		return { text.begin(), text.end() };
	}

	fs::path path_from_text(std::string_view text)
	{
		return fs::path(std::u8string(text.begin(), text.end()));
	}

	bool is_internal_path_component(const fs::path& path)
	{
		auto name = path_text(path);
#ifdef _WIN32
		std::transform(name.begin(), name.end(), name.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
		return name == ".git" || name == ".clean" || name.starts_with(".clean-sort-");
	}

	bool is_filesystem_link(const fs::path& path)
	{
		if (fs::is_symlink(path)) return true;
#ifdef _WIN32
		const auto attributes = GetFileAttributesW(path.c_str());
		const auto junction = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & junction) == junction;
#else
		return false;
#endif
	}

	bool has_link_component(const fs::path& root, const fs::path& relative)
	{
		auto current = root;
		for (const auto& part : relative)
		{
			current /= part;
			if (is_filesystem_link(current)) return true;
		}
		return false;
	}

	std::optional<FileIdentity> file_identity(const fs::path& path)
	{
#ifdef _WIN32
		const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (file == INVALID_HANDLE_VALUE)
		{
			const auto error = GetLastError();
			if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return std::nullopt;
			throw fs::filesystem_error("Could not identify file", path,
				std::error_code(error, std::system_category()));
		}
		BY_HANDLE_FILE_INFORMATION information{};
		const auto success = GetFileInformationByHandle(file, &information);
		const auto error = GetLastError();
		CloseHandle(file);
		if (!success)
			throw fs::filesystem_error("Could not identify file", path,
				std::error_code(error, std::system_category()));
		if (information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
			return std::nullopt;
		const auto index = (static_cast<uint64_t>(information.nFileIndexHigh) << 32) | information.nFileIndexLow;
		return FileIdentity{ information.dwVolumeSerialNumber, index };
#else
		struct stat information{};
		if (lstat(path.c_str(), &information) != 0)
		{
			const auto error = errno;
			if (error == ENOENT || error == ENOTDIR) return std::nullopt;
			throw fs::filesystem_error("Could not identify file", path, { error, std::generic_category() });
		}
		if (!S_ISREG(information.st_mode)) return std::nullopt;
		return FileIdentity{ static_cast<uint64_t>(information.st_dev), static_cast<uint64_t>(information.st_ino) };
#endif
	}

	bool move_without_replacing(const fs::path& source, const fs::path& target)
	{
#ifdef _WIN32
		if (MoveFileExW(source.c_str(), target.c_str(), 0)) return true;
		const auto error = GetLastError();
		if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) return false;
		throw fs::filesystem_error("Could not move file", source, target,
			std::error_code(error, std::system_category()));
#else
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
		if (syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0)
			return true;
		if (errno == EEXIST) return false;
		if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
			throw fs::filesystem_error("Could not move file", source, target, { errno, std::generic_category() });
#elif defined(__APPLE__)
		if (renamex_np(source.c_str(), target.c_str(), RENAME_EXCL) == 0) return true;
		if (errno == EEXIST) return false;
		throw fs::filesystem_error("Could not move file", source, target, { errno, std::generic_category() });
#endif
		// A hard link claims the target exclusively where an exclusive rename is unavailable.
		std::error_code error;
		fs::create_hard_link(source, target, error);
		if (error == std::errc::file_exists) return false;
		if (error) throw fs::filesystem_error("Could not move file", source, target, error);
		fs::remove(source, error);
		if (error)
		{
			std::error_code cleanup;
			fs::remove(target, cleanup);
			throw fs::filesystem_error("Could not remove source after linking", source, target, error);
		}
		return true;
#endif
	}
}
