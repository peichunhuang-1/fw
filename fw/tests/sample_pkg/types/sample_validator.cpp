#include <filesystem>
#include <string>

#include "fw/fw.hpp"

namespace {
std::string sample_ok(const std::filesystem::path& file) {
    return std::filesystem::exists(file) ? std::string() : "it is not there";
}
}  // namespace

FW_REGISTER_FILE_VALIDATOR("sample", &sample_ok)
