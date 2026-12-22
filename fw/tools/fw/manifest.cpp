// fw manifest.
//
//   fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]
//               [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...
//       The manifest of one package (v2), written by fw_add_blocks() after the build. Exits non-zero on any load
//       error (ABI mismatch, duplicate block names, dlopen failure), so the build fails.
//
//   fw manifest [--all] [--json]
//       All packages' manifests found through AMENT_PREFIX_PATH, as one document (the editor reads it).
#include "cli.hpp"

namespace fw_cli {
namespace {

bool has_suffix(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

std::string read_pkg_xml_version(const fs::path& source_dir) {
    std::string xml;
    if (!read_text(source_dir / "package.xml", xml)) return {};
    const auto b = xml.find("<version>"), e = xml.find("</version>");
    if (b == std::string::npos || e == std::string::npos || e < b) return {};
    std::string v = xml.substr(b + 9, e - b - 9);
    const auto s = v.find_first_not_of(" \t\r\n");
    if (s == std::string::npos) return {};
    return v.substr(s, v.find_last_not_of(" \t\r\n") - s + 1);
}

bool is_hdr_ext(const fs::path& p) {
    const std::string ext = p.extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

// Fast header scan for declared types under types/ and params/ (including types not yet used by any block)
void scan_declared_package_types(const fs::path& source_dir, const std::string& pkg,
                                 std::vector<fw::ManifestDeclaredType>& out) {
    std::error_code ec;
    auto trimmed = [](std::string v) {
        const auto a = v.find_first_not_of(" \t\r");
        if (a == std::string::npos) return std::string();
        return v.substr(a, v.find_last_not_of(" \t\r") - a + 1);
    };
    for (const char* dir : {"types", "params"}) {
        const fs::path d = source_dir / dir;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> files;
        for (const auto& e : fs::recursive_directory_iterator(d, ec))
            if (e.is_regular_file(ec) && is_hdr_ext(e.path())) files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            std::string disk;
            if (!read_text(f, disk)) continue;
            const std::string rel = fs::relative(f, source_dir, ec).generic_string();
            const std::string pub_hdr = pkg.empty() ? std::string() : (pkg + "/" + rel);
            std::istringstream in(disk);
            for (std::string line; std::getline(in, line);) {
                const bool params = line.rfind("FW_PARAMS(", 0) == 0 || line.rfind("FW_HARDWARE(", 0) == 0;
                const bool is_enum = line.rfind("FW_ENUM(", 0) == 0;
                if (!params && !is_enum && line.rfind("FW_REGISTER_TYPE(", 0) != 0) continue;
                const auto open = line.find('('), end = line.find_first_of(",)", open);
                if (end == std::string::npos) continue;
                const std::string cpp = trimmed(line.substr(open + 1, end - open - 1));
                if (cpp.empty()) continue;
                // Service Request / Response types stay on call / serve ports, not in manifest.types[]
                if (has_suffix(cpp, "::Request") || has_suffix(cpp, "::Response")) continue;
                fw::ManifestDeclaredType dt;
                dt.cpp = cpp;
                dt.name = cpp;
                dt.file = rel;
                dt.public_header = pub_hdr;
                dt.is_enum = is_enum;
                if (!params) {
                    const auto q1 = line.find('"', end), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                    if (line[end] != ',' || q2 == std::string::npos) continue;
                    dt.name = line.substr(q1 + 1, q2 - q1 - 1);
                    std::string rest = line.substr(q2 + 1), third;
                    for (int depth = 1;;) {
                        std::size_t i = 0;
                        for (; i < rest.size() && depth > 0; ++i) depth += rest[i] == '(' ? 1 : rest[i] == ')' ? -1 : 0;
                        third += rest.substr(0, depth > 0 ? i : i - 1);
                        if (depth == 0 || !std::getline(in, rest)) break;
                    }
                    third = trimmed(third);
                    if (!third.empty() && third[0] == ',') third = trimmed(third.substr(1));
                    if (is_enum) {
                        for (std::size_t at = 0; at <= third.size();) {
                            const auto comma = third.find(',', at);
                            const std::string n = trimmed(
                                third.substr(at, comma == std::string::npos ? comma : comma - at));
                            if (!n.empty()) dt.enum_names.push_back(n);
                            if (comma == std::string::npos) break;
                            at = comma + 1;
                        }
                    } else if (third.rfind("VIEW", 0) == 0) {
                        const auto vo = third.find('('), vc = third.find_first_of(",)", vo);
                        if (vo != std::string::npos && vc != std::string::npos) {
                            std::string v = trimmed(third.substr(vo + 1, vc - vo - 1));
                            if (v.rfind("::", 0) == 0) v.erase(0, 2);
                            const auto a = v.find("::msg::");
                            dt.view = (a != std::string::npos) ? (v.substr(0, a) + "/msg/" + v.substr(a + 7)) : v;
                        }
                    } else if (!third.empty()) {
                        if (third.rfind("::", 0) == 0) third.erase(0, 2);
                        const auto a = third.find("::msg::");
                        dt.wire = (a != std::string::npos) ? (third.substr(0, a) + "/msg/" + third.substr(a + 7))
                                                           : third;
                    }
                }
                if (!dt.name.empty() && dt.name.find_first_of(" \t") == std::string::npos) out.push_back(std::move(dt));
            }
        }
    }
}

// A sub-graph file's interface for the manifest: description, blocks and ports as written. A file that does not read
// as a sub-graph is listed without one (fw check reports what is wrong with it).
std::optional<fw::ManifestSubgraph> subgraph_interface(const fs::path& file, const std::string& rel) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(file.string());
    } catch (const YAML::Exception&) { return std::nullopt; }
    if (!root.IsMap() || !root["blocks"] || !root["blocks"].IsMap()) return std::nullopt;
    fw::ManifestSubgraph s;
    s.path = rel;
    if (root["description"] && root["description"].IsScalar()) s.description = root["description"].Scalar();
    for (const auto& kv : root["blocks"]) {
        std::string what;
        if (kv.second.IsMap())
            for (const char* k : {"algorithm", "driver", "device", "ros", "tree", "subgraph"})
                if (kv.second[k] && kv.second[k].IsScalar()) what = std::string(k) + ": " + kv.second[k].Scalar();
        s.blocks.emplace_back(kv.first.Scalar(), what);
    }
    if (root["ports"] && root["ports"].IsMap())
        for (const auto& kind : root["ports"]) {
            if (!kind.second.IsMap()) continue;
            auto& ports = s.ports[kind.first.Scalar()];
            for (const auto& p : kind.second) {
                auto& inner = ports[p.first.Scalar()];
                if (!p.second.IsMap()) continue;
                for (const auto& f : p.second) {
                    if (f.second.IsScalar()) inner.push_back(f.second.Scalar());
                    else if (f.second.IsSequence())
                        for (const auto& t : f.second)
                            if (t.IsScalar()) inner.push_back(t.Scalar());
                }
            }
        }
    return s;
}

void scan_package_assets(const fs::path& source_dir, fw::ManifestInput& in) {
    std::error_code ec;
    const fs::path graphs_dir = source_dir / "graphs";
    if (!fs::is_directory(graphs_dir, ec)) return;
    for (const auto& e : fs::recursive_directory_iterator(graphs_dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        const std::string rel = fs::relative(e.path(), graphs_dir, ec).generic_string();
        if (has_suffix(rel, ".subgraph.yaml")) {
            const std::string sub_rel = rel.rfind("subgraphs/", 0) == 0 ? rel.substr(10) : rel;
            in.subgraphs.push_back(sub_rel);
            if (auto s = subgraph_interface(e.path(), sub_rel)) in.subgraph_interfaces.push_back(std::move(*s));
        } else if (has_suffix(rel, ".tree.yaml")) {
            const std::string tree_rel = rel.rfind("trees/", 0) == 0 ? rel.substr(6) : rel;
            in.trees.push_back(tree_rel);
        } else if (has_suffix(rel, ".graph.yaml") && rel.find('/') == std::string::npos) {
            in.graphs.push_back(rel);
        }
    }
}

}  // namespace

int merged() {
    const auto idx = fw::read_package_index();
    print_all("fw manifest: ", idx.errors);
    if (!idx.errors.empty()) return 1;
    std::fputs(fw::merged_manifest(idx).c_str(), stdout);
    return 0;
}

int manifest(int argc, char** argv) {
    fw::ManifestInput in;
    std::string out;
    std::vector<std::string> libs;
    std::string install_dir;
    bool all_flag = false, json_flag = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--all") {
            all_flag = true;
        } else if (a == "--json") {
            json_flag = true;
        } else if (a == "--package") {
            if (!(v = next())) return usage();
            in.package = v;
        } else if (a == "--install-dir") {
            if (!(v = next())) return usage();
            install_dir = v;
        } else if (a == "--source-dir") {
            if (!(v = next())) return usage();
            in.source_dir = v;
        } else if (a == "--version") {
            if (!(v = next())) return usage();
            in.version = v;
        } else if (a == "--types-target") {
            if (!(v = next())) return usage();
            in.types_target = v;
        } else if (a == "--docs-index") {
            if (!(v = next())) return usage();
            in.docs_index = v;
        } else if (a == "-o") {
            if (!(v = next())) return usage();
            out = v;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "fw manifest: unknown option '%s'\n", a.c_str());
            return usage();
        } else {
            libs.push_back(a);
        }
    }
    if ((all_flag || json_flag) && in.package.empty() && out.empty() && libs.empty()) return merged();
    if (in.package.empty() || out.empty() || libs.empty()) return usage();

    if (!in.source_dir.empty()) {
        if (in.version.empty()) in.version = read_pkg_xml_version(in.source_dir);
        scan_declared_package_types(in.source_dir, in.package, in.declared_types);
        scan_package_assets(in.source_dir, in);
        std::error_code ec;
        const bool has_type_dirs = fs::is_directory(fs::path(in.source_dir) / "types", ec) ||
                                   fs::is_directory(fs::path(in.source_dir) / "params", ec);
        if (in.types_target.empty() && has_type_dirs) in.types_target = in.package + "::types";
        if (in.docs_index.empty() && has_type_dirs) in.docs_index = "share/" + in.package + "/docs/docs_index.json";
    }

    bool ok = true;
    for (const auto& path : libs) {
        const auto r = fw::load_library(path);
        for (const auto& e : r.errors) std::fprintf(stderr, "fw manifest: %s\n", e.c_str());
        ok = ok && r.ok;
        // Installed by fw_add_blocks() to lib/<pkg>/ (fw's own built-in blocks: --install-dir lib)
        const std::string dir = install_dir.empty() ? "lib/" + in.package : install_dir;
        in.libraries.push_back({dir + "/" + std::filesystem::path(path).filename().string(), r.blocks});
    }
    if (!ok) return 1;
    const std::string json = fw::manifest_json(in);
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    f << json;
    if (!f) {
        std::fprintf(stderr, "fw manifest: cannot write '%s'\n", out.c_str());
        return 1;
    }
    return 0;
}
}  // namespace fw_cli
