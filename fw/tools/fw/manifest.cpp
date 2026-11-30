// fw manifest.
//
//   fw manifest --package <pkg> --source-dir <dir> -o <file> <lib.so>...
//       The manifest of one package (§4.9), written by fw_add_blocks() after the build. Exits non-zero on any load
//       error (ABI mismatch, duplicate block names, dlopen failure), so the build fails.
//
//   fw manifest
//       All packages' manifests found through AMENT_PREFIX_PATH, as one document (the editor reads it).
#include "cli.hpp"

namespace fw_cli {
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
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--package") {
            if (!(v = next())) return usage();
            in.package = v;
        } else if (a == "--install-dir") {
            if (!(v = next())) return usage();
            install_dir = v;
        } else if (a == "--source-dir") {
            if (!(v = next())) return usage();
            in.source_dir = v;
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
    if (in.package.empty() || out.empty() || libs.empty()) return usage();

    bool ok = true;
    for (const auto& path : libs) {
        const auto r = fw::load_library(path);
        for (const auto& e : r.errors) std::fprintf(stderr, "fw manifest: %s\n", e.c_str());
        ok = ok && r.ok;
        // Installed by fw_add_blocks() to lib/<pkg>/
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
