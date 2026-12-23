// fw doctor: what the environment has and lacks.
#include "cli.hpp"
#include "ros_env.hpp"

#include "../../src/doc_engine.hpp"
#include "../../src/robots_root.hpp"

namespace fw_cli {

namespace {

std::string executable_path() {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : exe.string();
}

}  // namespace

int doctor(int argc, char** argv) {
    bool json = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return bad_argument("doctor", a);
    }
    if (root.empty()) root = project_root_from(fs::current_path());

    const char* ros_env = std::getenv("ROS_DISTRO");
    const std::string ros_distro = (ros_env && *ros_env) ? std::string(ros_env) : std::string();
    const auto prefixes = ament_prefixes();
    const auto dox_ver = fw::doc::probe_doxygen();
    const auto udocs = user_docs_dir();
    const auto adocs = builtin_api_docs_dir();
    const auto idx = fw::read_package_index();
    const auto rroot = fw::internal::resolve_robots_root();
    const std::string exe = executable_path();

    std::vector<std::string> errors, warnings;
    if (!dox_ver) warnings.push_back("doxygen not found on PATH (`fw docs generate` requires doxygen)");
    if (!udocs) warnings.push_back("user documentation folder not found (set FW_DOCS_DIR or install share/fw/docs)");
    if (!adocs) warnings.push_back("built-in API docs_index.json not found");
    if (ros_distro.empty()) warnings.push_back("ROS_DISTRO is not set (source /opt/ros/<distro>/setup.bash)");
    if (rroot.in_container && rroot.status == "unmounted")
        warnings.push_back(std::string("robots root ") + fw::sim_protocol::robots_root +
                           " is not mounted in this container (run 'fw robots migrate' and Rebuild Container)");
    for (const auto& w : fw::cli::ros_env_warnings()) warnings.push_back(w);
    for (const auto& e : idx.errors) errors.push_back("package index: " + e);
    const std::string rmw = fw::cli::env_or_empty("RMW_IMPLEMENTATION");
    const std::string domain = fw::cli::env_or_empty("ROS_DOMAIN_ID");

    std::error_code ec;
    const std::string proj_pkg = root.empty() ? std::string() : package_name(root);
    const bool proj_built = !root.empty() && fs::is_directory(fs::path(root) / "install", ec);

    const bool ok = errors.empty();
    if (json) {
        auto opt = [](const std::optional<fs::path>& p) {
            return p ? fw::json_string(p->string()) : std::string("null");
        };
        std::ostringstream out;
        out << "{\"fw_doctor\":1,\"ok\":" << (ok ? "true" : "false")
            << ",\"fw_version\":" << fw::json_string(FW_VERSION) << ",\"fw_bin\":" << fw::json_string(exe)
            << ",\"ros_distro\":" << (ros_distro.empty() ? "null" : fw::json_string(ros_distro))
            << ",\"ament_prefix_path\":" << strings_json(prefixes)
            << ",\"doxygen\":{\"ok\":" << (dox_ver ? "true" : "false")
            << ",\"version\":" << (dox_ver ? fw::json_string(*dox_ver) : "null") << "}"
            << ",\"user_docs_dir\":" << opt(udocs) << ",\"api_docs_dir\":" << opt(adocs)
            << ",\"rmw\":" << (rmw.empty() ? "null" : fw::json_string(rmw))
            << ",\"ros_domain_id\":" << (domain.empty() ? "null" : fw::json_string(domain))
            << ",\"robots_root\":{\"target\":" << fw::json_string(fw::sim_protocol::robots_root)
            << ",\"host_rel\":" << fw::json_string(std::string(fw::sim_protocol::host_assets_rel) + "/robots")
            << ",\"dir\":" << fw::json_string(rroot.dir.string()) << ",\"status\":" << fw::json_string(rroot.status)
            << ",\"available\":" << (rroot.available ? "true" : "false") << "}"
            << ",\"packages\":[";
        for (std::size_t i = 0; i < idx.packages.size(); ++i) {
            if (i) out << ",";
            out << "{\"name\":" << fw::json_string(idx.packages[i].package)
                << ",\"prefix\":" << fw::json_string(idx.packages[i].prefix)
                << ",\"manifest\":" << fw::json_string(idx.packages[i].manifest_path) << "}";
        }
        out << "],\"project\":";
        if (root.empty()) {
            out << "null";
        } else {
            out << "{\"root\":" << fw::json_string(root) << ",\"package\":" << fw::json_string(proj_pkg)
                << ",\"has_install\":" << (proj_built ? "true" : "false") << "}";
        }
        out << ",\"warnings\":" << strings_json(warnings) << ",\"errors\":" << strings_json(errors) << "}\n";
        std::printf("%s", out.str().c_str());
        return ok ? 0 : 1;
    }

    std::printf("fw doctor (fw %s)\n", FW_VERSION);
    std::printf("  fw binary:         %s\n", exe.empty() ? "(unknown)" : exe.c_str());
    std::printf("  ROS_DISTRO:        %s\n", ros_distro.empty() ? "(unset)" : ros_distro.c_str());
    std::printf("  RMW:               %s\n", rmw.empty() ? "(unset: ROS's default, Fast DDS)" : rmw.c_str());
    std::printf("  ROS_DOMAIN_ID:     %s\n", domain.empty() ? "(unset: 0)" : domain.c_str());
    std::printf("  doxygen:           %s\n", dox_ver ? ("ok (" + *dox_ver + ")").c_str() : "MISSING");
    std::printf("  user docs:         %s\n", udocs ? udocs->string().c_str() : "(not found)");
    std::printf("  built-in API docs: %s\n", adocs ? adocs->string().c_str() : "(not found)");
    std::printf("  robots root:       %s (%s%s)\n", rroot.dir.string().c_str(), rroot.status.c_str(),
                rroot.available ? "" : ", not found");
    std::printf("  AMENT_PREFIX_PATH: %zu entries\n", prefixes.size());
    for (const auto& p : prefixes) std::printf("    - %s\n", p.c_str());
    std::printf("  fw packages:       %zu found\n", idx.packages.size());
    for (const auto& p : idx.packages) std::printf("    - %s (%s)\n", p.package.c_str(), p.prefix.c_str());
    if (!root.empty()) {
        std::printf("  project:           %s (package: %s, install/: %s)\n", root.c_str(),
                    proj_pkg.empty() ? "(unnamed)" : proj_pkg.c_str(), proj_built ? "yes" : "no");
    }
    for (const auto& w : warnings) std::printf("  warning: %s\n", w.c_str());
    for (const auto& e : errors) std::printf("  error:   %s\n", e.c_str());
    return ok ? 0 : 1;
}

}  // namespace fw_cli
