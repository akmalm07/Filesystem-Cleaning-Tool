#include "headers.h"
#include "file_metadata.h"

#include <ctime>
#include <stdexcept>

#ifdef __linux__
#include <fcntl.h>
#endif

namespace clean
{
    int file_creation_year(const std::filesystem::path& path)
    {
        namespace fs = std::filesystem;
#ifdef _WIN32
        WIN32_FILE_ATTRIBUTE_DATA attributes;
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes))
            throw fs::filesystem_error("Could not read file dates", path,
                std::error_code(GetLastError(), std::system_category()));
        const auto& created = attributes.ftCreationTime;
        const auto& timestamp = (created.dwHighDateTime || created.dwLowDateTime)
            ? created : attributes.ftLastWriteTime;
        SYSTEMTIME utc, local;
        if (!FileTimeToSystemTime(&timestamp, &utc) ||
            !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
            throw fs::filesystem_error("Could not convert file date", path,
                std::error_code(GetLastError(), std::system_category()));
        return local.wYear;
#else
        std::time_t timestamp;
#if defined(__linux__) && defined(STATX_BTIME)
        struct statx attributes{};
        if (statx(AT_FDCWD, path.c_str(), 0, STATX_BTIME, &attributes) == 0 &&
            (attributes.stx_mask & STATX_BTIME))
            timestamp = attributes.stx_btime.tv_sec;
        else
#elif defined(__APPLE__)
        struct stat attributes{};
        if (stat(path.c_str(), &attributes) == 0 && attributes.st_birthtimespec.tv_sec != 0)
            timestamp = attributes.st_birthtimespec.tv_sec;
        else
#endif
        {
            const auto modified = fs::file_time_type::clock::to_sys(fs::last_write_time(path));
            timestamp = std::chrono::system_clock::to_time_t(modified);
        }
        std::tm local{};
        if (!localtime_r(&timestamp, &local)) throw std::runtime_error("Could not convert file date.");
        return local.tm_year + 1900;
#endif
    }
}
