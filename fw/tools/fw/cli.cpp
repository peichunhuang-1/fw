// What several of fw's commands use: printing a list, the project's root, asking fw_agent.
#include "cli.hpp"

namespace fw_cli {
void print_all(const char* prefix, const std::vector<std::string>& lines) {
    for (const auto& l : lines) std::fprintf(stderr, "%s%s\n", prefix, l.c_str());
}

// ---- fw params (§4.8): through fw_agent, the only writer of parameter files and the pending layer ----

std::string project_root_from(const fs::path& start) {
    std::error_code ec;
    for (fs::path d = fs::absolute(start, ec).lexically_normal();; d = d.parent_path()) {
        if (fs::exists(d / "package.xml", ec)) return d.string();
        if (d == d.root_path() || d.empty()) return {};
    }
}

bool is_under_root(const std::string& root, const std::string& rel) {
    if (rel.empty() || rel.find('\0') != std::string::npos) return false;
    const fs::path p(rel);
    if (p.is_absolute()) return false;
    const fs::path norm = p.lexically_normal();
    const std::string ns = norm.generic_string();
    if (ns.empty() || ns == "." || ns == ".." || ns.rfind("../", 0) == 0) return false;
    if (root.empty()) return true;
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(fs::path(root), ec);
    if (ec) return false;
    const fs::path target = fs::weakly_canonical(base / norm, ec);
    if (ec) return false;
    std::string b = base.generic_string();
    const std::string t = target.generic_string();
    if (!b.empty() && b.back() != '/') b += '/';
    return t.size() > b.size() && t.compare(0, b.size(), b) == 0;
}

bool read_files_map(const YAML::Node& node, const std::string& root, std::map<std::string, std::string>& files, std::string& why) {
    if (!node || !node.IsMap()) {
        why = "files must be an object mapping relative paths to text";
        return false;
    }
    for (const auto& kv : node) {
        if (!kv.first.IsScalar() || !kv.second.IsScalar()) {
            why = "each entry of files must map a path string to file text";
            return false;
        }
        const std::string key = kv.first.Scalar();
        if (!is_under_root(root, key)) {
            why = "file path '" + key + "' is outside the project root";
            return false;
        }
        files[fs::path(key).lexically_normal().generic_string()] = kv.second.Scalar();
    }
    return true;
}

// No answer: an undefined node (a default YAML::Node is a defined null, which !r would not catch), and error says why
YAML::Node agent_request(const std::string& request, std::string& error) {
    const YAML::Node none(YAML::NodeType::Undefined);
    std::string line;
    // Twice at most: an agent exiting idle may have taken the connection into its backlog and closed it unread
    // (review P10). Only a closed connection is tried again, not one that stays silent.
    for (int attempt = 0;; ++attempt) {
        auto c = fw::AgentConnection::open(error);
        if (!c) return none;
        if (c->send(request) && c->receive(line, 15000)) break;
        if (!c->closed() || attempt == 1) {
            error = "fw_agent did not answer";
            return none;
        }
    }
    try {
        return YAML::Load(line);
    } catch (const std::exception& e) {
        error = std::string("fw_agent's answer is not JSON: ") + e.what();
        return none;
    }
}

std::string where_of(const YAML::Node& l) {
    const std::string scope = l["scope"].as<std::string>(), group = l["group"].as<std::string>();
    return "config/" + l["file"].as<std::string>() + (scope.empty() ? "" : "#" + scope) + " group '" +
           (group.empty() ? "(default)" : group) + "'";
}
}  // namespace fw_cli
