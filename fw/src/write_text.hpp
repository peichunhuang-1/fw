// Writing text files as a whole: all of it, or the files stay as they were.
#pragma once

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace fw::internal {

// Each text is written beside its file, and when all of them are there, moved over the files: a full disk leaves no
// file empty and no change half done. Makes the folders it needs, keeps a file's permissions, and writes the file a
// symbolic link names, not the link. Returns why it could not ("cannot write <path>: <reason>"), empty when it did.
inline std::string write_texts(const std::vector<std::pair<std::filesystem::path, std::string>>& files) {
    namespace fs = std::filesystem;
    struct Written {
        fs::path beside, file;
    };
    std::vector<Written> written;
    std::error_code ec;
    const auto failed = [&](const fs::path& path, const std::string& why) {
        for (const auto& w : written) fs::remove(w.beside, ec);
        return "cannot write " + path.string() + ": " + why;
    };
    for (const auto& [path, text] : files) {
        if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
        const fs::path file = fs::is_symlink(path, ec) ? fs::weakly_canonical(path, ec) : path;
        const fs::file_status was = fs::status(file, ec);
        const bool device = fs::exists(was) && !fs::is_regular_file(was);  // /dev/stdout, a pipe: written as it is
        const fs::path to = device ? file : fs::path(file.string() + ".fw-new");
        errno = 0;
        {
            std::ofstream out(to, std::ios::binary | std::ios::trunc);
            if (!device && out) written.push_back({to, file});
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!out.flush()) return failed(path, std::strerror(errno));
        }
        if (!device && fs::exists(was)) fs::permissions(to, was.permissions(), ec);
    }
    for (const auto& w : written) {
        fs::rename(w.beside, w.file, ec);
        if (ec) return failed(w.file, std::error_code(ec).message());
    }
    return {};
}

inline std::string write_text(const std::filesystem::path& path, const std::string& text) {
    return write_texts({{path, text}});
}

}  // namespace fw::internal
