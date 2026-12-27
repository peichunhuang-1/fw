// What a header registers, read from its text: a type is known to the editor before the package is built.
#include "cli.hpp"
#include "../../src/cpp_source.hpp"

namespace fw_cli {
namespace {

// The rest of a macro's arguments, after `line`'s `from` and on the lines after: up to the ")" that closes it
std::string rest_of_macro(std::string line, std::istream& in) {
    std::string out;
    for (int depth = 1;;) {
        std::size_t i = 0;
        for (; i < line.size() && depth > 0; ++i) depth += line[i] == '(' ? 1 : line[i] == ')' ? -1 : 0;
        out += line.substr(0, depth > 0 ? i : i - 1);
        if (depth == 0 || !std::getline(in, line)) break;
    }
    out = trim(out);
    if (!out.empty() && out[0] == ',') out = trim(std::string_view(out).substr(1));
    return out;
}

// <pkg>::msg::<Name> as <pkg>/msg/<Name>; one that is not written so is given as written
std::string message_id(std::string cpp) {
    if (starts_with(cpp, "::")) cpp.erase(0, 2);
    const auto at = cpp.find("::msg::");
    if (at == std::string::npos || !is_identifier(cpp.substr(0, at)) || !is_identifier(cpp.substr(at + 7))) return cpp;
    return cpp.substr(0, at) + "/msg/" + cpp.substr(at + 7);
}

}  // namespace

bool is_header(const fs::path& file) {
    const auto ext = file.extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

std::vector<Registration> registrations(const std::string& header) {
    std::vector<Registration> out;
    std::istringstream in(fw::internal::blank_cpp_comments_and_raw_strings(header));
    for (std::string line; std::getline(in, line);) {
        // Registration macros live at column 0 (file scope; check_fw_scaffold.py tests indented lines are ignored).
        // A robot's hardware (FW_HARDWARE) is named as parameters are: by its C++ name
        const bool by_cpp_name = starts_with(line, "FW_PARAMS(") || starts_with(line, "FW_HARDWARE(");
        Registration r;
        r.is_enum = starts_with(line, "FW_ENUM(");
        if (!by_cpp_name && !r.is_enum && !starts_with(line, "FW_REGISTER_TYPE(")) continue;
        const auto open = line.find('('), end = line.find_first_of(",)", open);
        if (end == std::string::npos) continue;
        r.cpp = r.id = trim(std::string_view(line).substr(open + 1, end - open - 1));
        if (!by_cpp_name) {
            const auto q1 = line.find('"', end), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
            if (line[end] != ',' || q2 == std::string::npos) continue;
            r.id = line.substr(q1 + 1, q2 - q1 - 1);
            const std::string rest = rest_of_macro(line.substr(q2 + 1), in);
            if (r.is_enum) {
                for (const auto& n : split(rest, ','))
                    if (auto name = trim(n); !name.empty()) r.names.push_back(std::move(name));
            } else if (starts_with(rest, "VIEW")) {
                const auto from = rest.find('('), to = rest.find_first_of(",)", from);
                if (from != std::string::npos && to != std::string::npos)
                    r.view = message_id(trim(std::string_view(rest).substr(from + 1, to - from - 1)));
            } else {
                r.wire = message_id(rest);
            }
        }
        if (!r.cpp.empty() && !r.id.empty() && r.id.find_first_of(" \t") == std::string::npos)
            out.push_back(std::move(r));
    }
    return out;
}
}  // namespace fw_cli
