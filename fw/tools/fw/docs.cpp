// fw docs.
//
//   fw docs [--path]
//       The folder of the user documentation of this fw version (en/ in English, the rest in Chinese): $FW_DOCS_DIR,
//       else share/fw/docs next to this executable's bin/, else the source tree's docs/ (a build tree's fw).
//   fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]
//       Generates ROS Message Wiki style Markdown / HTML / JSON docs from this project's types/ and params/ headers;
//       its blocks, sub-graphs and trees from its manifest (default: the installed one).
//   fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]
//       Lists documented types (and blocks/subgraphs/trees) across the project, installed packages, and built-in fw.
//   fw docs show <id-or-name> [--expand] [--root <project>] [--json]
//       Shows a type's ROS Message Wiki card (compact or recursively expanded).
#include "cli.hpp"

#include "../../src/doc_engine.hpp"

namespace fw_cli {

std::optional<fs::path> user_docs_dir() {
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("FW_DOCS_DIR"); env && *env) candidates.emplace_back(env);
    std::error_code ec;
    if (const fs::path exe = fs::read_symlink("/proc/self/exe", ec); !ec)
        candidates.push_back(exe.parent_path().parent_path() / "share" / "fw" / "docs");
#ifdef FW_DOCS_SOURCE_DIR
    candidates.emplace_back(FW_DOCS_SOURCE_DIR);
#endif
    for (const auto& c : candidates)
        if (fs::is_regular_file(c / "README.md", ec)) return fs::weakly_canonical(c, ec);
    return std::nullopt;
}

std::optional<fs::path> builtin_api_docs_dir() {
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("FW_DOCS_DIR"); env && *env) candidates.push_back(fs::path(env) / "api");
    std::error_code ec;
    if (const fs::path exe = fs::read_symlink("/proc/self/exe", ec); !ec)
        candidates.push_back(exe.parent_path().parent_path() / "share" / "fw" / "docs" / "api");
#ifdef FW_GENERATED_DOCS_DIR
    candidates.emplace_back(FW_GENERATED_DOCS_DIR);
#endif
    for (const auto& c : candidates)
        if (fs::is_regular_file(c / "docs_index.json", ec)) return fs::weakly_canonical(c, ec);
    return std::nullopt;
}

namespace {

std::string package_version_of(const std::string& root) {
    if (root.empty()) return {};
    std::string xml;
    if (!read_text(fs::path(root) / "package.xml", xml)) return {};
    const auto b = xml.find("<version>"), e = xml.find("</version>");
    if (b == std::string::npos || e == std::string::npos || e < b) return {};
    std::string v = xml.substr(b + 9, e - b - 9);
    const auto s = v.find_first_not_of(" \t\r\n");
    if (s == std::string::npos) return {};
    return v.substr(s, v.find_last_not_of(" \t\r\n") - s + 1);
}

std::optional<fs::path> find_project_manifest(const std::string& root, const std::string& pkg) {
    if (root.empty() || pkg.empty()) return std::nullopt;
    std::error_code ec;
    const fs::path cand = fs::path(root) / "install" / pkg / "share" / pkg / "fw_manifest.json";
    if (fs::is_regular_file(cand, ec)) return cand;
    // Also check AMENT_PREFIX_PATH for this package's manifest
    const auto idx = fw::read_package_index();
    for (const auto& p : idx.packages)
        if (p.package == pkg && fs::is_regular_file(p.manifest_path, ec)) return fs::path(p.manifest_path);
    return std::nullopt;
}

bool project_has_type_headers(const std::string& root) {
    if (root.empty()) return false;
    std::error_code ec;
    for (const char* dir : {"types", "params"}) {
        const fs::path d = fs::path(root) / dir;
        if (!fs::is_directory(d, ec)) continue;
        for (const auto& e : fs::recursive_directory_iterator(d, ec)) {
            if (!e.is_regular_file(ec)) continue;
            const auto ext = e.path().extension().string();
            if (ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx") return true;
        }
    }
    return false;
}

// Merge multiple DocIndexes in overlay priority order (first occurrence of a type ID or block wins).
fw::doc::DocIndex merge_doc_indexes(const std::vector<fw::doc::DocIndex>& sources) {
    fw::doc::DocIndex merged;
    merged.schema_version = 1;
    merged.fw_version = FW_VERSION;
    std::set<std::string> seen_types, seen_aliases, seen_blocks, seen_subgraphs, seen_trees;
    for (const auto& src : sources) {
        for (const auto& t : src.types)
            if (seen_types.insert(t.id).second) merged.types.push_back(t);
        for (const auto& a : src.aliases)
            if (seen_aliases.insert(a.cpp).second) merged.aliases.push_back(a);
        for (const auto& b : src.blocks)
            if (seen_blocks.insert(b.package + "/" + b.name).second) merged.blocks.push_back(b);
        for (const auto& sg : src.subgraphs)
            if (seen_subgraphs.insert(sg).second) merged.subgraphs.push_back(sg);
        for (const auto& tr : src.trees)
            if (seen_trees.insert(tr).second) merged.trees.push_back(tr);
    }
    return merged;
}

// Collect DocIndexes in overlay priority order:
//   1. Current project (live headers if present, else <root>/.fw/docs/docs_index.json)
//   2. AMENT_PREFIX_PATH packages (share/<pkg>/docs/docs_index.json, first prefix wins per package)
//   3. Built-in fw API docs (share/fw/docs/api/docs_index.json)
fw::doc::DocIndex collect_all_docs(const std::string& root, std::vector<std::string>& warnings) {
    std::vector<fw::doc::DocIndex> sources;
    std::set<std::string> seen_pkgs;

    if (!root.empty()) {
        const std::string pkg = package_name(root);
        const std::string ver = package_version_of(root);
        if (project_has_type_headers(root)) {
            fw::doc::DocIndex proj;
            std::string err;
            if (fw::doc::build_project_doc_index(root, pkg.empty() ? fs::path(root).filename().string() : pkg, ver, FW_VERSION,
                                                 find_project_manifest(root, pkg), proj, err)) {
                if (!pkg.empty()) seen_pkgs.insert(pkg);
                sources.push_back(std::move(proj));
            } else {
                warnings.push_back(err);
            }
        } else {
            std::error_code ec;
            const fs::path cached = fs::path(root) / ".fw" / "docs" / "docs_index.json";
            if (fs::is_regular_file(cached, ec)) {
                fw::doc::DocIndex proj;
                std::string err;
                if (fw::doc::load_index_file(cached, proj, err)) {
                    if (!pkg.empty()) seen_pkgs.insert(pkg);
                    sources.push_back(std::move(proj));
                }
            }
        }
    }

    // Scan AMENT_PREFIX_PATH for installed packages' share/<pkg>/docs/docs_index.json
    if (const char* env = std::getenv("AMENT_PREFIX_PATH"); env && *env) {
        std::stringstream prefixes(env);
        for (std::string prefix; std::getline(prefixes, prefix, ':');) {
            if (prefix.empty()) continue;
            std::error_code ec;
            const fs::path share = fs::path(prefix) / "share";
            if (!fs::is_directory(share, ec)) continue;
            for (const auto& entry : fs::directory_iterator(share, ec)) {
                if (!entry.is_directory(ec)) continue;
                const std::string pkg = entry.path().filename().string();
                if (pkg == "fw" || seen_pkgs.count(pkg)) continue;
                const fs::path idx_file = entry.path() / "docs" / "docs_index.json";
                if (!fs::is_regular_file(idx_file, ec)) continue;
                fw::doc::DocIndex pkg_idx;
                std::string err;
                if (fw::doc::load_index_file(idx_file, pkg_idx, err)) {
                    seen_pkgs.insert(pkg);
                    sources.push_back(std::move(pkg_idx));
                } else {
                    warnings.push_back(idx_file.string() + ": " + err);
                }
            }
        }
    }

    if (const auto api = builtin_api_docs_dir()) {
        fw::doc::DocIndex fw_idx;
        std::string err;
        if (fw::doc::load_index_file(*api / "docs_index.json", fw_idx, err)) {
            sources.push_back(std::move(fw_idx));
        } else {
            warnings.push_back((*api / "docs_index.json").string() + ": " + err);
        }
    }
    return merge_doc_indexes(sources);
}

int docs_generate(int argc, char** argv) {
    std::string root, out_dir, format = "all";
    std::optional<fs::path> manifest;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--out" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--format" && i + 1 < argc) format = argv[++i];
        else if (a == "--manifest" && i + 1 < argc) manifest = argv[++i];
        else {
            std::fprintf(stderr, "fw docs generate: unknown option '%s'\n", a.c_str());
            return 2;
        }
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    if (root.empty()) {
        std::fprintf(stderr, "fw docs generate: not inside an fw project (no package.xml above here; pass --root <project>)\n");
        return 1;
    }
    if (out_dir.empty()) out_dir = (fs::path(root) / ".fw" / "docs").string();
    if (std::error_code ec; manifest && !fs::is_regular_file(*manifest, ec)) {
        std::fprintf(stderr, "fw docs generate: no manifest at %s\n", manifest->c_str());
        return 1;
    }

    const std::string pkg = package_name(root);
    if (!manifest) manifest = find_project_manifest(root, pkg);
    const std::string ver = package_version_of(root);
    fw::doc::DocIndex idx;
    std::string err;
    if (!fw::doc::build_project_doc_index(root, pkg.empty() ? fs::path(root).filename().string() : pkg, ver, FW_VERSION, manifest,
                                          idx, err)) {
        std::fprintf(stderr, "fw docs generate: %s\n", err.c_str());
        return 1;
    }
    if (!fw::doc::write_all_docs(idx, out_dir, format, err)) {
        std::fprintf(stderr, "fw docs generate: %s\n", err.c_str());
        return 1;
    }
    std::printf("%s (%zu types, %zu blocks)\n", out_dir.c_str(), idx.types.size(), idx.blocks.size());
    return 0;
}

int docs_list(int argc, char** argv) {
    bool f_types = false, f_blocks = false, f_subgraphs = false, f_trees = false, json = false;
    std::string pkg_filter, root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--types") f_types = true;
        else if (a == "--blocks") f_blocks = true;
        else if (a == "--subgraphs") f_subgraphs = true;
        else if (a == "--trees") f_trees = true;
        else if (a == "--json") json = true;
        else if (a == "--package" && i + 1 < argc) pkg_filter = argv[++i];
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else {
            std::fprintf(stderr, "fw docs list: unknown option '%s'\n", a.c_str());
            return 2;
        }
    }
    if (!f_types && !f_blocks && !f_subgraphs && !f_trees) f_types = true;
    if (root.empty()) root = project_root_from(fs::current_path());

    std::vector<std::string> warnings;
    fw::doc::DocIndex merged = collect_all_docs(root, warnings);

    if (!pkg_filter.empty()) {
        auto keep_type = [&](const fw::doc::DocType& t) { return t.package == pkg_filter; };
        merged.types.erase(std::remove_if(merged.types.begin(), merged.types.end(),
                                          [&](const auto& t) { return !keep_type(t); }),
                           merged.types.end());
        merged.blocks.erase(std::remove_if(merged.blocks.begin(), merged.blocks.end(),
                                           [&](const auto& b) { return b.package != pkg_filter; }),
                            merged.blocks.end());
        const std::string prefix = "pkg://" + pkg_filter + "/";
        for (auto* names : {&merged.subgraphs, &merged.trees})
            names->erase(std::remove_if(names->begin(), names->end(), [&](const auto& n) { return n.rfind(prefix, 0) != 0; }),
                         names->end());
    }
    if (!f_types) merged.types.clear();
    if (!f_blocks) merged.blocks.clear();
    if (!f_subgraphs) merged.subgraphs.clear();
    if (!f_trees) merged.trees.clear();

    if (json) {
        std::printf("%s", fw::doc::to_json(merged).c_str());
        return 0;
    }

    for (const auto& w : warnings) std::fprintf(stderr, "fw docs list: warning: %s\n", w.c_str());
    if (f_types) {
        for (const auto& t : merged.types) {
            std::printf("%-34s  %-10s  %-14s  %s\n", t.id.c_str(), t.kind.c_str(), t.package.c_str(),
                        t.wire.empty() ? "(in-process)" : t.wire.c_str());
        }
    }
    if (f_blocks) {
        for (const auto& b : merged.blocks) {
            std::printf("%-34s  %-10s  %-14s\n", b.name.c_str(), b.kind.c_str(), b.package.c_str());
        }
    }
    if (f_subgraphs) {
        for (const auto& s : merged.subgraphs) std::printf("%s\n", s.c_str());
    }
    if (f_trees) {
        for (const auto& tr : merged.trees) std::printf("%s\n", tr.c_str());
    }
    return 0;
}

int docs_show(int argc, char** argv) {
    bool expand = false, json = false;
    std::string root, query;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--expand") expand = true;
        else if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a.rfind("--", 0) == 0) {
            std::fprintf(stderr, "fw docs show: unknown option '%s'\n", a.c_str());
            return 2;
        } else if (query.empty()) {
            query = a;
        } else {
            std::fprintf(stderr, "fw docs show: unexpected argument '%s'\n", a.c_str());
            return 2;
        }
    }
    if (query.empty()) {
        std::fprintf(stderr, "fw docs show: missing <id-or-name>\n");
        return 2;
    }
    if (root.empty()) root = project_root_from(fs::current_path());

    std::vector<std::string> warnings;
    const fw::doc::DocIndex merged = collect_all_docs(root, warnings);
    const fw::doc::DocType* t = fw::doc::find_type(merged, query);
    if (!t) {
        if (json) {
            std::printf("{\"fw_docs\":1,\"error\":%s}\n", fw::json_string("type not found: " + query).c_str());
        } else {
            std::fprintf(stderr, "fw docs show: type '%s' not found (run `fw docs list` to see available types)\n",
                         query.c_str());
        }
        return 1;
    }
    if (json) {
        std::printf("%s", fw::doc::format_type_json(merged, *t, expand).c_str());
    } else {
        std::printf("%s", fw::doc::format_type_text(merged, *t, expand).c_str());
    }
    return 0;
}

}  // namespace

int docs(int argc, char** argv) {
    if (argc >= 1) {
        const std::string sub = argv[0];
        if (sub == "generate") return docs_generate(argc - 1, argv + 1);
        if (sub == "list") return docs_list(argc - 1, argv + 1);
        if (sub == "show") return docs_show(argc - 1, argv + 1);
        if (sub == "--path" && argc == 1) {
            // print user docs directory below
        } else {
            return usage();
        }
    }
    const auto dir = user_docs_dir();
    if (!dir) {
        std::fprintf(stderr, "fw docs: the documentation is not installed with this fw (looked for share/fw/docs beside "
                             "the fw executable; FW_DOCS_DIR sets the folder)\n");
        return 1;
    }
    std::printf("%s\n", dir->string().c_str());
    return 0;
}

}  // namespace fw_cli
