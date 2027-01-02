#pragma once
// data:// files: what the plugin does with a file around its users. Shared by the container
// (open at configure, close at cleanup), a resource's store:, and fw_agent (fw data backups / restore).
//
// Next to the file (or folder) <f> the plugin keeps <f>.backups/: state.json (open while a box uses it, clean once
// all users cleaned up), backups <YYYYmmdd-HHMMSS>-<clean|after_crash>[-n]<ext>, and copies copy-<box>-<start>.
#include <cstddef>
#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw::data {

std::string data_path(const std::string& root, const std::string& uri);  // data://a/b.db -> <root>/data/a/b.db
std::string sidecar_of(const std::string& path);                         // <path>.backups (a folder: without '/')

struct DataOpen {
    std::string path;                // what the users get (the copy with copy_on_open)
    std::string copy;                // copy_on_open: the copy, removed at close
    std::string error;               // configure fails
    std::string degraded;            // after_crash, use_as_is
    bool fresh = false;              // store: there is no file yet (create_if_missing): start from the default value
    std::vector<std::string> notes;  // what was done (backups, restore)
};
// writer: a read_write user: it backs up, marks open, and recovers after a crash. Readers only open. store: a
// resource's store: file, written whole at cleanup: backed up (always clean), never marked open.
DataOpen open_data_file(const std::string& path, const ResourceSpec& spec, bool writer, bool store,
                        const std::string& box, const std::string& start);
// After all users cleaned up: clean marks a writer's file clean (otherwise it stays open: after_crash next time);
// a copy is removed
void close_data_file(const std::string& path, bool writer, bool store, bool clean, const std::string& copy);

struct Backup {
    std::string name, path;
    bool clean = false;
};
std::vector<Backup> list_backups(const std::string& path);  // newest first
// fw data restore: the current file is backed up first (labelled by state.json), then backup n (from
// list_backups, 0 = newest) replaces it. Empty when done, else why not.
std::string restore_backup(const std::string& path, std::size_t n, std::string& note);

bool file_validator_known(const std::string& name);
std::vector<std::string> file_validators();  // the names registered, sorted

// The data files this process holds (fw_agent refuses to restore them), resolved
void hold_data_file(const std::string& path, bool held);
std::vector<std::string> data_held_files();

// Write a whole file, replaced at once: its folder made when it is not there, <path>.partial, fsync, renamed over the
// old one (a failure leaves no .partial), the folder fsync'ed. Empty when done, else why not. The one way files are
// written whole here: the pending layer and config files, out:// and state:// (fs_writers), state.json.
std::string atomic_write(const std::string& path, const std::string& content);
std::string atomic_write(const std::string& path, const std::string& head, const void* data,
                         std::size_t size);  // head, then data
std::string fsync_path(const std::string& path);

}  // namespace fw::data
