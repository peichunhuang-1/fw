// Csv: whether a file is a good CSV (chapter 09). After a crash fw asks it which copy to go on with (validate: Csv)
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>

#include "fw/fw.hpp"
#include "types/csv.hpp"

namespace {
std::string csv_ok(const std::filesystem::path& file) {
    try {
        demo::read_csv(file);
        std::ifstream in(file, std::ios::ate);
        if (in.tellg() > 0 && in.seekg(-1, std::ios::end).get() != '\n') return "its last line is cut off";
        return {};  // good
    } catch (const std::exception& e) { return e.what(); }
}
}  // namespace

FW_REGISTER_FILE_VALIDATOR("Csv", &csv_ok)
