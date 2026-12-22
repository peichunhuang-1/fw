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

// The types that the headers under types/ and params/ register, those no block uses yet too
void scan_declared_package_types(const fs::path& source_dir, const std::string& pkg,
                                 std::vector<fw::ManifestDeclaredType>& out) {
    std::error_code ec;
    for (const char* dir : {"types", "params"}) {
        const fs::path d = source_dir / dir;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> files;
        for (const auto& e : fs::recursive_directory_iterator(d, ec))
            if (e.is_regular_file(ec) && is_header(e.path())) files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            std::string text;
            if (!read_text(f, text)) continue;
            const std::string rel = fs::relative(f, source_dir, ec).generic_string();
            for (auto& r : registrations(text)) {
                // Service Request / Response types stay on call / serve ports, not in manifest.types[]
                if (ends_with(r.cpp, "::Request") || ends_with(r.cpp, "::Response")) continue;
                fw::ManifestDeclaredType dt;
                dt.cpp = std::move(r.cpp);
                dt.name = std::move(r.id);
                dt.file = rel;
                dt.public_header = pkg.empty() ? std::string() : pkg + "/" + rel;
                dt.is_enum = r.is_enum;
                dt.enum_names = std::move(r.names);
                dt.view = std::move(r.view);
                dt.wire = std::move(r.wire);
                out.push_back(std::move(dt));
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
        if (ends_with(rel, ".subgraph.yaml")) {
            const std::string sub_rel = rel.rfind("subgraphs/", 0) == 0 ? rel.substr(10) : rel;
            in.subgraphs.push_back(sub_rel);
            if (auto s = subgraph_interface(e.path(), sub_rel)) in.subgraph_interfaces.push_back(std::move(*s));
        } else if (ends_with(rel, ".tree.yaml")) {
            const std::string tree_rel = rel.rfind("trees/", 0) == 0 ? rel.substr(6) : rel;
            in.trees.push_back(tree_rel);
        } else if (ends_with(rel, ".graph.yaml") && rel.find('/') == std::string::npos) {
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
    if (argc == 0) return merged();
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
            if (!(v = next())) return bad_argument("manifest", a);
            in.package = v;
        } else if (a == "--install-dir") {
            if (!(v = next())) return bad_argument("manifest", a);
            install_dir = v;
        } else if (a == "--source-dir") {
            if (!(v = next())) return bad_argument("manifest", a);
            in.source_dir = v;
        } else if (a == "--version") {
            if (!(v = next())) return bad_argument("manifest", a);
            in.version = v;
        } else if (a == "--types-target") {
            if (!(v = next())) return bad_argument("manifest", a);
            in.types_target = v;
        } else if (a == "--docs-index") {
            if (!(v = next())) return bad_argument("manifest", a);
            in.docs_index = v;
        } else if (a == "-o") {
            if (!(v = next())) return bad_argument("manifest", a);
            out = v;
        } else if (!a.empty() && a[0] == '-') {
            return bad_argument("manifest", a);
        } else {
            libs.push_back(a);
        }
    }
    if ((all_flag || json_flag) && in.package.empty() && out.empty() && libs.empty()) return merged();
    if (in.package.empty() || out.empty() || libs.empty())
        return bad_usage("manifest", "a package's manifest takes --package, -o and its libraries");

    if (!in.source_dir.empty()) {
        if (in.version.empty()) in.version = fw::internal::package_xml(in.source_dir, "version");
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
