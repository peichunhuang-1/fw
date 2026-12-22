#pragma once

// What tells that a file changed: its size, modification time and inode. A different stamp proves a change; an equal
// one proves nothing (Linux file times are coarse: a same-size rewrite within one tick keeps all three).

#include <sys/stat.h>

#include <string>

namespace fw::internal {

struct FileStamp {
    bool exists = false;
    long long size = 0, mtime_ns = 0, inode = 0;
    bool operator==(const FileStamp& o) const {
        return exists == o.exists && size == o.size && mtime_ns == o.mtime_ns && inode == o.inode;
    }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

inline FileStamp file_stamp(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return {};
#ifdef __APPLE__
    const auto& at = st.st_mtimespec;
#else
    const auto& at = st.st_mtim;
#endif
    return {true, static_cast<long long>(st.st_size), static_cast<long long>(at.tv_sec) * 1000000000LL + at.tv_nsec,
            static_cast<long long>(st.st_ino)};
}

}  // namespace fw::internal
