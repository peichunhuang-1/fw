#include <filesystem>
#include <string>

#include "fw/fw.hpp"

namespace {
std::string rules_ok(const std::filesystem::path&) { return {}; }
}  // namespace

FW_REGISTER_FILE_VALIDATOR("rules", &rules_ok)
