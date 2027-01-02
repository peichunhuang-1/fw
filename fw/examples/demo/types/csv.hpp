#pragma once
// Numbers separated by commas, the same number of them on each line: what CsvFile and CsvLog write, and the
// validator Csv checks

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace demo {

inline std::vector<std::vector<double>> read_csv(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("cannot read " + file.string());
    std::vector<std::vector<double>> rows;
    for (std::string line; std::getline(in, line);) {
        const std::string where = file.string() + ":" + std::to_string(rows.size() + 1);
        auto& row = rows.emplace_back();
        std::stringstream cells(line);
        for (std::string cell; std::getline(cells, cell, ',');) {
            std::size_t used = 0;
            try {
                row.push_back(std::stod(cell, &used));
            } catch (const std::logic_error&) {  // not a number, or too large for one
            }
            if (used == 0 || cell.find_first_not_of(" \r", used) != std::string::npos)
                throw std::runtime_error(where + ": '" + cell + "' is not a number");
        }
        if (row.empty() || row.size() != rows.front().size())
            throw std::runtime_error(where + ": " + std::to_string(row.size()) + " number(s), the first line has " +
                                     std::to_string(rows.front().size()));
    }
    return rows;
}

}  // namespace demo
