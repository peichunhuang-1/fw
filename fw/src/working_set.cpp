// Tile files of the disk–RAM working set (§4.8): written to <file>.partial, fsynced, then renamed into place
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "fw/working_set.hpp"

namespace fw::detail {

namespace fs = std::filesystem;

namespace {
std::string fsync_path(const std::string& path, bool folder) {
    const int fd = ::open(path.c_str(), folder ? O_RDONLY : O_WRONLY);
    if (fd < 0) return std::strerror(errno);
    const int r = ::fsync(fd);
    const int err = errno;
    ::close(fd);
    return r == 0 ? std::string() : std::strerror(err);
}
}  // namespace

std::string write_tile_file(const std::string& path, const std::function<void(std::ostream&)>& write) {
    std::error_code ec;
    const fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    if (ec) return "cannot create " + p.parent_path().string() + ": " + ec.message();
    const std::string partial = path + ".partial";
    {
        std::ofstream os(partial, std::ios::binary | std::ios::trunc);
        if (!os) return std::string("cannot open ") + partial + ": " + std::strerror(errno);
        try {
            write(os);
        } catch (const std::exception& e) {
            os.close();
            fs::remove(partial, ec);
            return std::string("write threw: ") + e.what();
        }
        os.flush();
        if (!os) {
            os.close();
            fs::remove(partial, ec);
            return "writing " + partial + " failed";
        }
    }
    if (auto why = fsync_path(partial, false); !why.empty()) return "fsync " + partial + ": " + why;
    fs::rename(partial, p, ec);
    if (ec) return "rename " + partial + ": " + ec.message();
    return {};
}

std::string remove_tile_file(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    return ec ? ec.message() : std::string();
}

std::string sync_folder(const std::string& folder) {
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return {};  // nothing written yet
    return fsync_path(folder, true);
}

bool read_tile_file(const std::string& path, const std::function<void(std::istream&)>& read) {
    std::ifstream is(path, std::ios::binary);
    if (!is) {
        std::error_code ec;
        if (!fs::exists(path, ec)) return false;
        throw std::runtime_error(std::string("cannot open: ") + std::strerror(errno));
    }
    read(is);
    return true;
}

}  // namespace fw::detail
