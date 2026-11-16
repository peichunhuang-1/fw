#pragma once

// Where tap recordings go and what they carry about their run (§6 M9 R1, R2, R4, S1-9, S1-10)

#include <string>

namespace fw::internal {

// This process's session: FW_SESSION, whose folder <root>/out/runs/<session> the launch file made (an error when it
// is missing); without it, one this process reserves the first time (an atomic mkdir of
// YYYYmmdd-HHMMSS_<graph name>, then -2, -3, ...) and removes at exit when it stayed empty. Empty with session_id set, else
// why there is none.
std::string session(const std::string& root, const std::string& graph_file, std::string& session_id);
// The session's folder
std::string session_dir(const std::string& root, const std::string& session);
// This box's recording file name for one more configure of this process: <box>-<run id, 8 hex>.mcap, then -2, -3
std::string next_recording_name(const std::string& box);
// The project's git commit and whether it has uncommitted changes; empty when it is not a git repository (or there
// is no git)
std::string git_commit(const std::string& root, bool* dirty);

}  // namespace fw::internal
