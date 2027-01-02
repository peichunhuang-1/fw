#pragma once

// Reading YAML for the graph file and tree files: every error with file:line:col, all reported at once,
// unknown keys with a "did you mean" hint (never corrected).

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <yaml-cpp/yaml.h>

#include "fw/container.hpp"
#include "fw/graph_file.hpp"
#include "fw/params.hpp"

#include "file_keys.hpp"

namespace fw::internal {

// YAML -> ParamNode, with its lines and columns (param_file.cpp)
ParamNode param_node(const YAML::Node& y);

inline std::size_t edit_distance(const std::string& a, const std::string& b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) row[j] = j;
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diag = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diag = up;
        }
    }
    return row[b.size()];
}

class YamlReader {
public:
    // path: what messages name; file: Diagnostic::file (empty: the graph file itself)
    explicit YamlReader(std::string path, std::string file = {}) : path_(std::move(path)), file_(std::move(file)) {}

    std::vector<std::string> errors_;
    std::vector<std::string> warnings_;
    std::vector<Diagnostic> diagnostics_;
    std::map<std::string, std::pair<int, int>> positions_;  // written_at

    std::string where(const YAML::Mark& m) const {
        if (m.line < 0) return path_;
        return path_ + ":" + std::to_string(m.line + 1) + ":" + std::to_string(m.column + 1);
    }
    void error_at(const YAML::Mark& m, const std::string& msg) {
        errors_.push_back(where(m) + ": " + msg);
        diagnose(Severity::error, m, errors_.back());
    }
    void diagnose(Severity severity, const YAML::Mark& m, const std::string& text) {
        Diagnostic d;
        d.severity = severity;
        d.message = text;
        d.line = m.line < 0 ? 0 : m.line + 1;
        d.column = m.line < 0 ? 0 : m.column + 1;
        d.file = file_;
        diagnostics_.push_back(std::move(d));
    }
    void written_at(const std::string& item, const YAML::Node& n) {
        const auto m = n.Mark();
        if (m.line >= 0) positions_.emplace(item, std::make_pair(m.line + 1, m.column + 1));
    }
    void error(const YAML::Node& n, const std::string& msg) { error_at(n.Mark(), msg); }
    void warning(const YAML::Node& n, const std::string& msg) {
        warnings_.push_back(where(n.Mark()) + ": " + msg);
        diagnose(Severity::warning, n.Mark(), warnings_.back());
    }

    // The entries of a mapping, in file order; unknown and repeated keys are reported and skipped
    std::vector<std::pair<std::string, YAML::Node>> entries(const YAML::Node& map, const std::string& what,
                                                            const std::vector<std::string>& known) {
        std::vector<std::pair<std::string, YAML::Node>> r;
        if (!map.IsMap()) {
            error(map, what + " is a mapping");
            return r;
        }
        std::set<std::string> seen;
        for (const auto& kv : map) {
            const std::string k = kv.first.Scalar();
            if (std::find(known.begin(), known.end(), k) == known.end()) {
                std::string hint;
                std::size_t best = 3;
                for (const auto& c : known)
                    if (auto d = edit_distance(k, c); d < best) {
                        best = d;
                        hint = c;
                    }
                error(kv.first,
                      "unknown key '" + k + "' in " + what + (hint.empty() ? "" : " (did you mean '" + hint + "'?)"));
                continue;
            }
            if (!seen.insert(k).second) {
                error(kv.first, "'" + k + "' appears twice in " + what);
                continue;
            }
            r.emplace_back(k, kv.second);
        }
        return r;
    }

    std::optional<std::string> scalar(const YAML::Node& n, const std::string& what) {
        if (!n.IsScalar()) {
            error(n, what + " is a single value");
            return std::nullopt;
        }
        return n.Scalar();
    }
    std::optional<long long> integer(const YAML::Node& n, const std::string& what, std::optional<long long> min = {},
                                     std::optional<long long> max = {}) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        long long v = 0;
        std::size_t used = 0;
        try {
            v = std::stoll(*s, &used);
        } catch (const std::exception&) { used = 0; }
        if (used == 0 || used != s->size()) {
            error(n, what + " is an integer, not '" + *s + "'");
            return std::nullopt;
        }
        if ((min && v < *min) || (max && v > *max)) {
            error(n, what + " must be " +
                         (min && max ? std::to_string(*min) + " .. " + std::to_string(*max)
                          : min      ? "at least " + std::to_string(*min)
                                     : "at most " + std::to_string(*max)));
            return std::nullopt;
        }
        return v;
    }
    std::optional<bool> boolean(const YAML::Node& n, const std::string& what) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (*s == "true") return true;
        if (*s == "false") return false;
        error(n, what + " is true or false, not '" + *s + "'");
        return std::nullopt;
    }
    std::optional<std::string> choice(const YAML::Node& n, const std::string& what,
                                      const std::vector<std::string>& options) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (std::find(options.begin(), options.end(), *s) != options.end()) return s;
        std::string list;
        for (const auto& o : options) list += (list.empty() ? "" : ", ") + o;
        error(n, what + " is one of " + list + ", not '" + *s + "'");
        return std::nullopt;
    }
    std::optional<Duration> duration(const YAML::Node& n, const std::string& what) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (auto d = parse_duration(*s)) return d;
        error(n, what + " is a duration with a unit (ns, us, ms, s, m, h), e.g. 500ms, not '" + *s + "'");
        return std::nullopt;
    }

    static std::vector<std::string> all_keys(const YAML::Node& map) {
        std::vector<std::string> r;
        if (map.IsMap())
            for (const auto& kv : map) r.push_back(kv.first.Scalar());
        return r;
    }

    // depth, or { depth, policy }
    std::optional<QueueOverride> queue_value(const YAML::Node& q, const std::string& qw) {
        QueueOverride o;
        if (q.IsScalar()) {
            auto d = integer(q, qw, 1);
            if (!d) return std::nullopt;
            o.depth = static_cast<std::size_t>(*d);
            return o;
        }
        bool has_depth = false;
        for (const auto& [k, x] : entries(q, qw, graph_file_keys().at("queue"))) {
            if (k == "depth") {
                if (auto d = integer(x, qw + " depth", 1)) {
                    o.depth = static_cast<std::size_t>(*d);
                    has_depth = true;
                }
            } else if (auto p = choice(x, qw + " policy", {"drop_oldest", "drop_newest"})) {
                o.policy = *p == "drop_oldest" ? QueuePolicy::drop_oldest : QueuePolicy::drop_newest;
            }
        }
        if (!has_depth) {
            error(q, qw + " needs a depth");
            return std::nullopt;
        }
        return o;
    }

    void note(const YAML::Node& n, const std::string& msg) {
        diagnose(Severity::info, n.Mark(), where(n.Mark()) + ": " + msg);
    }

protected:
    std::string path_;
    std::string file_;
};

}  // namespace fw::internal
