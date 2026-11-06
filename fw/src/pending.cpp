#include "fw/pending.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include <yaml-cpp/yaml.h>

#include "fw/param_file.hpp"
#include "fw/yaml_edit.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;

fs::path pending_path(const std::string& root, const std::string& file) {
    return fs::path(root) / ".fw" / "pending" / (file + ".yaml");
}
fs::path config_path(const std::string& root, const std::string& file) { return fs::path(root) / "config" / file; }

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error(p.string() + ": cannot be read");
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Atomic: a new file in the same folder, renamed over the old one
void write_atomic(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    const fs::path tmp = p.string() + ".fw-tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw std::runtime_error(tmp.string() + ": cannot be written");
        f << text;
        f.flush();
        if (!f) throw std::runtime_error(tmp.string() + ": cannot be written");
    }
    fs::rename(tmp, p);
}

std::string stamp_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tm);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    char out[48];
    std::snprintf(out, sizeof out, "%s-%03d", buf, static_cast<int>(ms));
    return out;
}

bool selected(const std::string& file, const PendingEntry& e, const PendingFilter& f) {
    if (f.only) return f.only->count({file, e.scope, e.group}) > 0;
    return (f.file.empty() || f.file == file) && (f.scope.empty() || f.scope == e.scope) && (f.group.empty() || f.group == e.group);
}

using Unit = std::tuple<std::string, std::string>;  // scope, group: committed or discarded whole
Unit unit_of(const PendingEntry& e) { return {e.scope, e.group}; }
std::string unit_text(const std::string& file, const Unit& u) {
    const auto& [scope, group] = u;
    return file + (scope.empty() ? "" : "#" + scope) + " group '" + (group.empty() ? "(default)" : group) + "'";
}

// The YAML value at a key now (flow text), and whether it differs from the entry's base
void compare(const ParamNode* doc, PendingLine& line) {
    std::string why;
    const ParamNode* now = doc ? param_pointer(*doc, line.entry.key, why) : nullptr;
    if (now) line.now = param_flow(*now);
    if (!line.entry.base) {
        line.conflict = now != nullptr;
    } else if (!now) {
        line.conflict = true;
    } else {
        line.conflict = param_canonical(*now) != param_canonical(parse_param_yaml(*line.entry.base, "base"));
    }
}

std::vector<PendingLine> lines_of(const std::string& root, const std::string& file) {
    std::vector<PendingLine> out;
    const auto entries = read_pending(root, file);
    std::optional<ParamNode> doc;
    try {
        doc = load_param_file(config_path(root, file).string());
    } catch (const std::exception&) {  // the file is gone or broken: every entry is in conflict
    }
    for (const auto& e : entries) {
        PendingLine l{file, e, std::nullopt, false};
        compare(doc ? &*doc : nullptr, l);
        out.push_back(std::move(l));
    }
    return out;
}

}  // namespace

std::vector<PendingEntry> read_pending(const std::string& root, const std::string& file) {
    const auto p = pending_path(root, file);
    std::error_code ec;
    if (!fs::exists(p, ec)) return {};
    std::vector<PendingEntry> out;
    try {
        const YAML::Node n = YAML::LoadFile(p.string());
        if (!n || n.IsNull()) return {};
        for (const auto& x : n) {
            PendingEntry e;
            e.key = x["key"].as<std::string>();
            e.value = x["value"].as<std::string>();
            if (x["base"] && !x["base"].IsNull()) e.base = x["base"].as<std::string>();
            e.scope = x["scope"] ? x["scope"].as<std::string>() : std::string();
            e.group = x["group"] ? x["group"].as<std::string>() : std::string();
            e.persist = x["persist"] ? x["persist"].as<bool>() : true;
            e.applied = x["applied"] ? x["applied"].as<bool>() : true;
            out.push_back(std::move(e));
        }
    } catch (const YAML::Exception& e) {
        throw std::runtime_error(p.string() + ": " + e.what());
    }
    return out;
}

void write_pending(const std::string& root, const std::string& file, const std::vector<PendingEntry>& entries) {
    const auto p = pending_path(root, file);
    if (entries.empty()) {
        std::error_code ec;
        fs::remove(p, ec);
        return;
    }
    YAML::Emitter y;
    y << YAML::Comment("fw pending parameter changes of config/" + file + ": fw params diff / commit / discard");
    y << YAML::BeginSeq;
    for (const auto& e : entries) {
        y << YAML::Flow << YAML::BeginMap;
        y << YAML::Key << "key" << YAML::Value << YAML::DoubleQuoted << e.key;
        y << YAML::Key << "value" << YAML::Value << YAML::DoubleQuoted << e.value;
        y << YAML::Key << "base" << YAML::Value;
        if (e.base) y << YAML::DoubleQuoted << *e.base;
        else y << YAML::Null;
        y << YAML::Key << "scope" << YAML::Value << YAML::DoubleQuoted << e.scope;
        y << YAML::Key << "group" << YAML::Value << YAML::DoubleQuoted << e.group;
        y << YAML::Key << "persist" << YAML::Value << e.persist;
        if (!e.applied) y << YAML::Key << "applied" << YAML::Value << false;
        y << YAML::EndMap;
    }
    y << YAML::EndSeq;
    write_atomic(p, std::string(y.c_str()) + "\n");
}

std::vector<std::string> pending_files(const std::string& root) {
    std::vector<std::string> out;
    const fs::path dir = fs::path(root) / ".fw" / "pending";
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string rel = e.path().lexically_relative(dir).generic_string();
        if (rel.size() > 5 && rel.compare(rel.size() - 5, 5, ".yaml") == 0) out.push_back(rel.substr(0, rel.size() - 5));
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<PendingLine> diff_pending(const std::string& root, const PendingFilter& filter) {
    std::vector<PendingLine> out;
    for (const auto& file : pending_files(root))
        for (auto& l : lines_of(root, file))
            if (selected(file, l.entry, filter)) out.push_back(std::move(l));
    return out;
}

CommitResult commit_pending(const std::string& root, const PendingFilter& filter) {
    CommitResult r;
    for (const auto& file : pending_files(root)) {
        const auto lines = lines_of(root, file);
        std::map<Unit, std::vector<const PendingLine*>> units;
        for (const auto& l : lines)
            if (selected(file, l.entry, filter)) units[unit_of(l.entry)].push_back(&l);
        if (units.empty()) continue;
        std::vector<YamlEdit> edits;
        std::vector<Unit> taking;
        for (const auto& [u, ls] : units) {
            if (!ls.front()->entry.persist) continue;  // PERSIST(never): applies, never written
            std::string conflicts;
            for (const auto* l : ls)
                if (l->conflict)
                    conflicts += (conflicts.empty() ? "" : ", ") + l->entry.key + " is " + (l->now ? *l->now : "missing") +
                                 " in the file, the change was made against " + (l->entry.base ? *l->entry.base : "no value");
            if (!conflicts.empty()) {
                r.refused.push_back(unit_text(file, u) + ": the file was edited meanwhile (" + conflicts +
                                    "); discard or set it again");
                continue;
            }
            for (const auto* l : ls) edits.push_back({l->entry.key, l->entry.value});
            taking.push_back(u);
        }
        if (taking.empty()) continue;
        const fs::path cfg = config_path(root, file);
        try {
            const std::string text = read_text(cfg);
            const std::string out = edit_yaml(text, edits, cfg.string(), &r.notes);
            write_atomic(fs::path(root) / ".fw" / "history" / (file + "." + stamp_now()), text);  // the old file
            write_atomic(cfg, out);
        } catch (const std::exception& e) {
            for (const auto& u : taking) r.refused.push_back(unit_text(file, u) + ": " + e.what());
            continue;
        }
        std::vector<PendingEntry> keep;
        for (const auto& l : lines) {
            const bool done = selected(file, l.entry, filter) &&
                              std::find(taking.begin(), taking.end(), unit_of(l.entry)) != taking.end();
            if (done) r.written.push_back(l);
            else keep.push_back(l.entry);
        }
        write_pending(root, file, keep);
    }
    return r;
}

std::vector<PendingLine> discard_pending(const std::string& root, const PendingFilter& filter) {
    std::vector<PendingLine> out;
    for (const auto& file : pending_files(root)) {
        std::vector<PendingEntry> keep;
        for (auto& l : lines_of(root, file)) {
            if (selected(file, l.entry, filter)) out.push_back(std::move(l));
            else keep.push_back(l.entry);
        }
        write_pending(root, file, keep);
    }
    return out;
}

}  // namespace fw
