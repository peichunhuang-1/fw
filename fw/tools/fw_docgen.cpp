// Standalone host documentation generator (Stage 1 of bootstrap-safe build).
//
// Depends ONLY on fw_doc_engine (STL + tinyxml2), so CMake builds fw_docgen first to generate
// fw_generated/builtin_types.inc and official API docs before compiling the fw CLI.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "../src/doc_engine.hpp"

namespace fs = std::filesystem;

namespace {
int usage() {
    std::fprintf(stderr,
                 "usage: fw_docgen --builtin --include-dir <dir> --out-inc <file> --out-docs <dir> [--fw-version <ver>]\n"
                 "       fw_docgen --project --root <dir> --package <pkg> --out <dir> [--version <ver>] [--fw-version <ver>]\n"
                 "                 [--manifest <file>] [--format md|html|json|all]\n"
                 "       fw_docgen --fixture --out-json <file> [--predefined <M>...] [--include-unregistered] <header>...\n");
    return 2;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string mode = argv[1];

    if (mode == "--builtin") {
        fs::path include_dir, out_inc, out_docs;
        std::string fw_version = "0.1.0";
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--include-dir" && i + 1 < argc) include_dir = argv[++i];
            else if (a == "--out-inc" && i + 1 < argc) out_inc = argv[++i];
            else if (a == "--out-docs" && i + 1 < argc) out_docs = argv[++i];
            else if (a == "--fw-version" && i + 1 < argc) fw_version = argv[++i];
            else return usage();
        }
        if (include_dir.empty() || out_inc.empty() || out_docs.empty()) return usage();

        fw::doc::DocIndex idx;
        std::string err;
        if (!fw::doc::build_builtin_doc_index(include_dir, fw_version, idx, err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        if (!fw::doc::write_builtin_types_inc(idx, out_inc, err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        if (!fw::doc::write_all_docs(idx, out_docs, "all", err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }

    if (mode == "--project") {
        fs::path root, out_dir;
        std::optional<fs::path> manifest;
        std::string pkg, ver, fw_ver, format = "all";
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--root" && i + 1 < argc) root = argv[++i];
            else if (a == "--package" && i + 1 < argc) pkg = argv[++i];
            else if (a == "--out" && i + 1 < argc) out_dir = argv[++i];
            else if (a == "--version" && i + 1 < argc) ver = argv[++i];
            else if (a == "--fw-version" && i + 1 < argc) fw_ver = argv[++i];
            else if (a == "--manifest" && i + 1 < argc) manifest = argv[++i];
            else if (a == "--format" && i + 1 < argc) format = argv[++i];
            else return usage();
        }
        if (root.empty() || out_dir.empty()) return usage();

        fw::doc::DocIndex idx;
        std::string err;
        if (!fw::doc::build_project_doc_index(root, pkg, ver, fw_ver, manifest, idx, err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        if (!fw::doc::write_all_docs(idx, out_dir, format, err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }

    if (mode == "--fixture") {
        fs::path out_json;
        fw::doc::BuildOptions opts;
        opts.package = "fixture";
        opts.version = "0.0.0";
        bool inc_unreg = false;
        std::vector<fs::path> headers;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--out-json" && i + 1 < argc) out_json = argv[++i];
            else if (a == "--predefined" && i + 1 < argc) opts.predefined_macros.emplace_back(argv[++i]);
            else if (a == "--include-unregistered") inc_unreg = true;
            else if (a.rfind("--", 0) == 0) return usage();
            else headers.emplace_back(a);
        }
        if (out_json.empty() || headers.empty()) return usage();
        for (const auto& h : headers)
            opts.headers.push_back({fs::absolute(h), h.filename().string(), "fixture", inc_unreg});

        fw::doc::DocIndex idx;
        std::string err;
        if (!fw::doc::build_doc_index(opts, idx, err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        if (!fw::doc::write_if_changed(out_json, fw::doc::to_json(idx), err)) {
            std::fprintf(stderr, "fw_docgen: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }

    return usage();
}
