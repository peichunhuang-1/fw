#pragma once

// Recordings on disk: what fw rec and fw bt trace read, from the mcap files alone

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "fw/bt.hpp"

namespace fw::rec {

// One recording file: from its summary section; a .partial has none, so only the records after its header
struct FileInfo {
    std::string path;
    bool partial = false;    // <name>.mcap.partial
    bool recording = false;  // partial and its writer still holds the lock
    std::uint64_t size = 0;
    std::map<std::string, std::string> run;  // the fw_run metadata; empty: none
    struct Attachment {
        std::string name, data;
    };
    std::vector<Attachment> attachments;  // with with_attachments only
    bool summary = false;                 // the fields below are known
    std::uint64_t start_ns = 0, end_ns = 0, messages = 0;
    std::map<std::string, std::uint64_t> channels;  // messages per topic
    std::string error;                              // could not be read
};
FileInfo read_file(const std::string& path, bool with_attachments);

// What a recording has on one topic, of one type
struct Topic {
    std::string topic, type;  // type: the message's, pkg/msg/Name
    std::uint64_t messages = 0;
    bool envelope = false;   // fw's cross-box envelopes: the type of what is in them shows only as they are played
    std::string unplayable;  // why an mcap driver cannot play it; empty: it can
};
// Every topic of a finished or a cut-off file, by name; empty with *error when it cannot be read
std::vector<Topic> topics_of(const std::string& path, std::string* error);

// A writer holds the file (an exclusive flock while it writes)
bool locked(const std::string& path);

// <name>.mcap from <name>.mcap.partial: every whole record up to the damaged tail; the partial is removed
// only when the new file is written
struct Recovered {
    std::string out, error;
    std::uint64_t messages = 0, dropped_bytes = 0;
};
Recovered recover(const std::string& partial);

// A behavior block's state at one time, rebuilt from its checkpoints and traces
struct TreeState {
    std::string box, block, tree, tree_sha256;
    std::vector<std::string> path, kind;  // from _tree_info; empty: none recorded
    std::vector<std::int32_t> parent;
    std::uint64_t tick_seq = 0;
    std::int64_t stamp_ns = 0;   // of the last tick applied
    std::int64_t origin_ns = 0;  // the block's first trace: --at counts from it
    int segment = 0;             // 1, 2, ...: one per activate
    int segments = 0;
    bool known = false;           // a checkpoint was applied (false: no state yet, or missing data since gap_after)
    std::uint64_t gap_after = 0;  // missing data after this tick, waiting for the next checkpoint
    std::vector<bt::Status> status, result;
    std::vector<std::uint64_t> last_tick;
    std::vector<bool> ticked;  // in the last tick applied
    std::uint64_t root_since = 0;
    // Self-check: checkpoints met while the state was known, and those that differed from it
    std::uint64_t checked = 0, mismatched = 0;
};
// Every block (or only block) of the file; at: seconds from each block's first trace, none: the end
std::vector<TreeState> trace_at(const std::string& path, const std::string& block, std::optional<double> at,
                                std::string* error);

// The commands: fw rec <sub> ... (root: the project) and fw bt trace ...
extern const char* const kRecUsage;  // fw rec's lines (cli_usage.hpp)
int rec_command(int argc, char** argv, const std::string& root);
extern const char* const kTraceUsage;
int bt_trace_command(int argc, char** argv);

}  // namespace fw::rec
