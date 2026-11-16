#pragma once

// File resources (§4.4 fw::File): a library that reads and writes its own file while it runs (RTAB-Map's sqlite
// database) gets the file from the data:// plugin; the block only hands the path to the library:
//
//   RESOURCES(("db", fw::File, read_write))   ->  fw::File&         (at most one read_write user per file)
//   RESOURCES(("db", fw::File, read))         ->  const fw::File&
//
//   resources:
//     db: { plugin: "data://maps/site.db", create_if_missing: true, backup_on_open: true, keep: 5 }
//
// The plugin manages the file (backups, the clean / after_crash mark, copy_on_open); no lock is taken: exclusive
// use is a load-time check. A URI ending in '/' names a folder.

#include <filesystem>
#include <string>

#include "fw/type_id.hpp"

namespace fw {

namespace detail {
struct FileAccess;
}  // namespace detail

class File {
public:
    const std::string& path() const { return path_; }  // the file (or folder) to use: a copy with copy_on_open
    const std::string& uri() const { return uri_; }

private:
    friend struct detail::FileAccess;
    std::string path_, uri_;
};

// A check of a file's content (§4.4), named in the graph (validate: sqlite): empty when it is fine, else why not.
// Used to pick the backup restore_last_clean restores.
using FileValidator = std::string (*)(const std::filesystem::path&);
void register_file_validator(const std::string& name, FileValidator fn);

}  // namespace fw

FW_REGISTER_TYPE(fw::File, "fw/File")

#define FW_DETAIL_VALIDATOR_CAT2(a, b) a##b
#define FW_DETAIL_VALIDATOR_CAT(a, b) FW_DETAIL_VALIDATOR_CAT2(a, b)
// At namespace scope in a block library: FW_REGISTER_FILE_VALIDATOR("sqlite", &sqlite_ok);
#define FW_REGISTER_FILE_VALIDATOR(name, fn)                                                   \
    static const bool FW_DETAIL_VALIDATOR_CAT(fw_file_validator_, __COUNTER__) [[maybe_unused]] = \
        (::fw::register_file_validator(name, fn), true);
