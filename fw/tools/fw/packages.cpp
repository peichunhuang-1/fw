// fw packages [--json]: inspect AMENT_PREFIX_PATH overlay order, discovered fw packages, shadowed prefixes, and ABI status.
#include "cli.hpp"

namespace fw_cli {

int packages(int argc, char** argv) {
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else {
            std::fprintf(stderr, "fw packages: unknown option '%s'\n", a.c_str());
            return usage();
        }
    }

    const auto idx = fw::read_package_index();
    if (json) {
        std::ostringstream out;
        out << "{\"fw_packages\":1,\"abi\":{\"version\":" << fw::kAbiTag.version
            << ",\"arch\":" << fw::json_string(fw::kAbiTag.arch)
            << ",\"compiler\":" << fw::json_string(fw::kAbiTag.compiler)
            << "},\"prefixes\":" << strings_json(idx.prefixes) << ",\"packages\":[";
        for (std::size_t i = 0; i < idx.packages.size(); ++i) {
            const auto& p = idx.packages[i];
            out << (i ? ",\n" : "\n") << "{\"package\":" << fw::json_string(p.package)
                << ",\"version\":" << (p.version.empty() ? "null" : fw::json_string(p.version))
                << ",\"manifest_version\":" << p.manifest_version
                << ",\"prefix\":" << fw::json_string(p.prefix)
                << ",\"manifest\":" << fw::json_string(p.manifest_path)
                << ",\"abi_status\":" << fw::json_string(p.abi_status)
                << ",\"abi_detail\":" << (p.abi_detail.empty() ? "null" : fw::json_string(p.abi_detail))
                << ",\"cmake\":{\"package\":" << (p.cmake_package.empty() ? "null" : fw::json_string(p.cmake_package))
                << ",\"types_target\":" << (p.cmake_types_target.empty() ? "null" : fw::json_string(p.cmake_types_target)) << "}"
                << ",\"counts\":{\"blocks\":" << p.blocks.size()
                << ",\"types\":" << p.type_count
                << ",\"subgraphs\":" << p.subgraphs.size()
                << ",\"trees\":" << p.trees.size()
                << ",\"graphs\":" << p.graphs.size()
                << ",\"docs\":" << (p.docs_index.empty() ? 0 : 1) << "}"
                << ",\"subgraphs\":" << strings_json(p.subgraphs)
                << ",\"trees\":" << strings_json(p.trees)
                << ",\"graphs\":" << strings_json(p.graphs)
                << ",\"docs_index\":" << (p.docs_index.empty() ? "null" : fw::json_string(p.docs_index))
                << ",\"shadowed\":[";
            for (std::size_t j = 0; j < p.shadowed.size(); ++j) {
                const auto& sh = p.shadowed[j];
                if (j) out << ",";
                out << "{\"prefix\":" << fw::json_string(sh.prefix)
                    << ",\"version\":" << (sh.version.empty() ? "null" : fw::json_string(sh.version))
                    << ",\"abi_status\":" << fw::json_string(sh.abi_status)
                    << ",\"manifest\":" << fw::json_string(sh.manifest_path) << "}";
            }
            out << "]}";
        }
        out << "\n],\"errors\":" << strings_json(idx.errors) << "}\n";
        std::fputs(out.str().c_str(), stdout);
        return idx.errors.empty() ? 0 : 1;
    }

    std::printf("AMENT_PREFIX_PATH search order (%zu prefixes, highest priority first):\n", idx.prefixes.size());
    for (std::size_t i = 0; i < idx.prefixes.size(); ++i)
        std::printf("  %zu. %s\n", i + 1, idx.prefixes[i].c_str());

    std::printf("\nDiscovered fw packages (%zu):\n", idx.packages.size());
    for (const auto& p : idx.packages) {
        std::printf("  %-18s  v%-8s  abi=%-9s  blocks=%-3zu types=%-3zu subgraphs=%-2zu trees=%-2zu docs=%s  (%s)\n",
                    p.package.c_str(), p.version.empty() ? "?" : p.version.c_str(), p.abi_status.c_str(),
                    p.blocks.size(), p.type_count, p.subgraphs.size(), p.trees.size(),
                    p.docs_index.empty() ? "no" : "yes", p.prefix.c_str());
        if (!p.abi_detail.empty()) std::printf("    ! ABI mismatch: %s\n", p.abi_detail.c_str());
        for (const auto& sh : p.shadowed) {
            std::printf("    shadowed: %s (v%s, abi=%s)\n", sh.prefix.c_str(),
                        sh.version.empty() ? "?" : sh.version.c_str(), sh.abi_status.c_str());
        }
    }
    print_all("fw packages: ", idx.errors);
    return idx.errors.empty() ? 0 : 1;
}

}  // namespace fw_cli
