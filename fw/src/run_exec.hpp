#pragma once

#include <string>
#include <vector>

namespace fw::internal {

// Runs a program directly via fork + execvp (no shell). out: its stdout, with trailing newlines removed; its stderr
// goes nowhere. argv ends with nullptr. True when it ran and exited with 0.
bool run_exec(const std::vector<const char*>& argv, std::string& out);

}  // namespace fw::internal
