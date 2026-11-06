#pragma once

// The pending layer (§4.8): online parameter changes not yet written to the YAML file. One file per config file,
// <root>/.fw/pending/<path under config/>.yaml. Each entry knows its group (a group is committed or discarded
// whole) and the YAML value it was made against (a different value now is a conflict: someone edited the file).
// fw_agent is the only writer; fw params reads it through fw_agent.

#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace fw {

struct PendingEntry {
    std::string key;                  // file-level JSON Pointer ("/left/kp")
    std::string value;                // the new value, YAML flow text
    std::optional<std::string> base;  // the YAML value when it was made (flow text); unset: the key was not there
    std::string scope;                // the fragment of the structure it belongs to ("" or "/left")
    std::string group;                // its FW_PARAMS group ("" the default group)
    bool persist = true;              // PERSIST(never): applies, never written to the file
    bool applied = true;              // false: an algorithm's proposal waiting for commit to take effect (§4.8)
};

// What is committed or discarded whole: file, scope, group. "" is the file's root and the default group.
using PendingUnit = std::tuple<std::string, std::string, std::string>;

// A selection: empty fields select everything
struct PendingFilter {
    std::string file;   // a path under config/ ("sub/cam.yaml")
    std::string scope;  // with file: one structure's fragment
    std::string group;
    // Set: exactly these and nothing else, the fields above unused. An empty field cannot name the default group.
    std::optional<std::set<PendingUnit>> only;
};

std::vector<PendingEntry> read_pending(const std::string& root, const std::string& file);  // throws on a bad file
void write_pending(const std::string& root, const std::string& file, const std::vector<PendingEntry>& entries);
std::vector<std::string> pending_files(const std::string& root);  // files under config/ with pending entries

struct PendingLine {
    std::string file;
    PendingEntry entry;
    std::optional<std::string> now;  // the YAML value now (flow text); unset: not in the file
    bool conflict = false;           // now differs from base
};
std::vector<PendingLine> diff_pending(const std::string& root, const PendingFilter& filter = {});

struct CommitResult {
    std::vector<PendingLine> written;   // committed into their files
    std::vector<std::string> refused;   // groups not committed, and why (conflicts, edits that cannot be made)
    std::vector<std::string> notes;     // e.g. a block list rewritten on one line
};
// Writes the selected groups (whole groups; PERSIST(never) ones are skipped) into their YAML files: backup in
// <root>/.fw/history/, atomic replace, then the committed entries leave the pending layer
CommitResult commit_pending(const std::string& root, const PendingFilter& filter = {});
// Removes the selected groups' entries; returns them
std::vector<PendingLine> discard_pending(const std::string& root, const PendingFilter& filter = {});

}  // namespace fw
