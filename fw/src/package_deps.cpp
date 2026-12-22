#include "fw/package_deps.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "fw/package_index.hpp"

namespace fw {
namespace {

struct Owners {
    std::map<std::string, std::string> types;    // block type -> package
    std::map<std::string, std::string> plugins;  // URI prefix -> package
};

Owners owners_of(const PackageIndex& index) {
    Owners o;
    for (const auto& p : index.packages) {  // the first prefix that has a package wins, as in the index
        for (const auto& [type, _] : p.blocks) o.types.emplace(type, p.package);
        for (const auto& [prefix, _] : p.plugins) o.plugins.emplace(prefix, p.package);
    }
    return o;
}

class Walk {
public:
    Walk(const Owners& owners, bool tree) : owners_(owners), tree_(tree) {}

    void node(const YAML::Node& n, const std::string& block, bool tree_nodes, bool top = false) {
        if (n.IsScalar()) {
            scalar(n.Scalar(), block);
        } else if (n.IsSequence()) {
            for (const auto& x : n) node(x, block, tree_nodes);
        } else if (n.IsMap()) {
            for (const auto& kv : n) {
                const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
                const YAML::Node& v = kv.second;
                if (tree_nodes) type(key, block);  // a tree's node names: its BT algorithms
                if (!tree_ && key == "blocks" && v.IsMap()) {
                    for (const auto& b : v)
                        if (b.first.IsScalar()) entry(b.second, b.first.Scalar());
                    continue;
                }
                node(v, block, tree_nodes || (tree_ && top && key == "root"));
            }
        }
    }

    void run(const YAML::Node& root) { node(root, "", false, true); }

    std::vector<PackageUse> uses;

private:
    void entry(const YAML::Node& e, const std::string& block) {
        if (!e.IsMap()) return node(e, block, false);
        for (const auto& kv : e) {
            const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
            if ((key == "algorithm" || key == "driver" || key == "device") && kv.second.IsScalar())
                type(kv.second.Scalar(), block);
            else node(kv.second, block, false);
        }
    }

    void type(const std::string& t, const std::string& block) {
        if (auto it = owners_.types.find(t); it != owners_.types.end())
            add(it->second, block, "block type '" + t + "'");
    }

    void scalar(const std::string& s, const std::string& block) {
        if (s.rfind("pkg://", 0) == 0) {
            const auto slash = s.find('/', 6);
            const std::string pkg = s.substr(6, slash == std::string::npos ? std::string::npos : slash - 6);
            const auto end = s.find_first_of(" \t#");
            if (!pkg.empty()) add(pkg, block, s.substr(0, end));
        }
        for (auto at = s.find("://"); at != std::string::npos; at = s.find("://", at + 3)) {
            auto from = at;
            while (from > 0 && (std::isalnum(static_cast<unsigned char>(s[from - 1])) || s[from - 1] == '_' ||
                                s[from - 1] == '-' || s[from - 1] == '+' || s[from - 1] == '.'))
                --from;
            const std::string prefix = s.substr(from, at - from);
            if (auto it = owners_.plugins.find(prefix); it != owners_.plugins.end())
                add(it->second, block, prefix + "://");
        }
    }

    void add(const std::string& package, const std::string& block, const std::string& what) {
        for (const auto& u : uses)
            if (u.package == package && u.block == block && u.what == what) return;
        uses.push_back({package, block, what});
    }

    const Owners& owners_;
    bool tree_;
};

std::string strip_comments(const std::string& xml) {
    std::string out;
    for (std::size_t pos = 0; pos < xml.size();) {
        const auto c = xml.find("<!--", pos);
        if (c == std::string::npos) {
            out += xml.substr(pos);
            break;
        }
        out += xml.substr(pos, c - pos);
        const auto end = xml.find("-->", c + 4);
        if (end == std::string::npos) break;
        pos = end + 3;
    }
    return out;
}

std::string trimmed(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// The text of each <tag ...>text</tag>
std::vector<std::string> tag_texts(const std::string& xml, const std::string& tag) {
    std::vector<std::string> out;
    const std::string open = "<" + tag;
    for (std::size_t pos = xml.find(open); pos != std::string::npos; pos = xml.find(open, pos + 1)) {
        const std::size_t after = pos + open.size();
        if (after >= xml.size() || !(xml[after] == '>' || std::isspace(static_cast<unsigned char>(xml[after]))))
            continue;
        const auto gt = xml.find('>', after);
        if (gt == std::string::npos) break;
        const auto close = xml.find("</" + tag + ">", gt + 1);
        if (close == std::string::npos) break;
        if (auto v = trimmed(xml.substr(gt + 1, close - gt - 1)); !v.empty()) out.push_back(v);
    }
    return out;
}

}  // namespace

std::vector<PackageUse> package_uses(const std::string& yaml_text, bool tree, const PackageIndex& index) {
    YAML::Node root;
    try {
        root = YAML::Load(yaml_text);
    } catch (const YAML::Exception&) {
        return {};  // the file's own check reports it
    }
    const Owners owners = owners_of(index);
    Walk w(owners, tree);
    w.run(root);
    return std::move(w.uses);
}

std::optional<PackageXml> read_package_xml(const std::string& path) {
    std::ifstream in(path);
    if (!in) return std::nullopt;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string xml = strip_comments(ss.str());
    PackageXml out;
    const auto names = tag_texts(xml, "name");
    if (names.empty()) return std::nullopt;
    out.name = names.front();
    for (const char* tag : {"depend", "exec_depend", "run_depend", "build_export_depend"})
        for (auto& d : tag_texts(xml, tag)) out.depends.insert(std::move(d));
    return out;
}

std::vector<PackageUse> undeclared_uses(const std::vector<PackageUse>& uses, const PackageXml& xml) {
    std::vector<PackageUse> out;
    for (const auto& u : uses)
        if (u.package != xml.name && u.package != "fw" && !xml.depends.count(u.package)) out.push_back(u);
    return out;
}

std::vector<Diagnostic> package_depend_warnings(const std::vector<PackageUse>& undeclared) {
    std::vector<std::string> order;
    std::map<std::string, std::vector<const PackageUse*>> by_package;
    for (const auto& u : undeclared) {
        if (!by_package.count(u.package)) order.push_back(u.package);
        by_package[u.package].push_back(&u);
    }
    std::vector<Diagnostic> out;
    for (const auto& pkg : order) {
        Where where;
        std::vector<std::string> whats;
        for (const auto* u : by_package[pkg]) {
            if (!u->block.empty() &&
                std::find(where.blocks.begin(), where.blocks.end(), u->block) == where.blocks.end())
                where.blocks.push_back(u->block);
            const std::string w = u->what + (u->block.empty() ? "" : " (" + u->block + ")");
            if (std::find(whats.begin(), whats.end(), w) == whats.end()) whats.push_back(w);
        }
        std::string used;
        for (const auto& w : whats) used += (used.empty() ? "" : ", ") + w;
        out.push_back(
            {Severity::warning,
             "package.xml does not name " + pkg + ", which this graph uses: " + used +
                 "; the .deb fw pack makes would install without it: add <exec_depend>" + pkg +
                 "</exec_depend> (<depend> when the project also builds against it), or move the graph to systems/, "
                 "which is not installed",
             std::move(where.code("package_depend"))});
    }
    return out;
}

}  // namespace fw
