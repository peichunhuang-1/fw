// fw new and fw skill.
//
//   fw new <name> [--path <dir>]
//       A new project: an ament_cmake package with fw_add_blocks(), the fixed folders,
//       a runnable example (graphs/example.graph.yaml, graphs/example_job.graph.yaml) and the Claude Code skill
//       .claude/skills/fw/SKILL.md, which points to the documentation of this fw version (fw docs --path).
//
//   fw skill [--update [--root <project>]]
//       The Claude Code skill of this fw version (tools/templates/claude_skill.md); --update writes it to the
//       project's .claude/skills/fw/SKILL.md, replacing what an older fw new wrote.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- fw new ----
const char* kPackageXml =  // tools/templates/new/package.xml.in
#include "fw_new_package_xml.inc"
    ;

const char* kCMakeLists =  // tools/templates/new/CMakeLists.txt.in
#include "fw_new_CMakeLists_txt.inc"
    ;

const char* kGitignore =  // tools/templates/new/gitignore.in
#include "fw_new_gitignore.inc"
    ;

// The development container: the shared base image of this fw version, and what a robot's process needs
const char* kDevDockerfile =  // tools/templates/new/Dockerfile.in
#include "fw_new_Dockerfile.inc"
    ;

const char* kDevContainerJson =  // tools/templates/new/devcontainer.json.in
#include "fw_new_devcontainer_json.inc"
    ;

// The Claude Code skill of a new project: small, and pointing to the documentation installed with this very fw
// version (fw docs --path), so that it is never older than the framework the project builds against.
// The Claude Code skill of a project (.claude/skills/fw/SKILL.md): tools/templates/claude_skill.md, embedded by CMake
const char* kClaudeSkill =
#include "fw_claude_skill.inc"
    ;
const char* kClaudeSkillPath = ".claude/skills/fw/SKILL.md";

// The skill of this fw version, as fw new and fw skill write it
std::string claude_skill() {
    std::string t = kClaudeSkill;
    for (std::size_t p; (p = t.find("@VERSION@")) != std::string::npos;) t.replace(p, 9, FW_VERSION);
    return t;
}

const char* kExampleCount =  // tools/templates/new/example_count.cpp.in
#include "fw_new_example_count_cpp.inc"
    ;

const char* kExamplePulse =  // tools/templates/new/example_pulse.cpp.in
#include "fw_new_example_pulse_cpp.inc"
    ;

const char* kExampleAlgorithm =  // tools/templates/new/example_print.cpp.in
#include "fw_new_example_print_cpp.inc"
    ;

const char* kExampleGraph =  // tools/templates/new/example.graph.yaml.in
#include "fw_new_example_graph_yaml.inc"
    ;

const char* kExampleJobGraph =  // tools/templates/new/example_job.graph.yaml.in
#include "fw_new_example_job_graph_yaml.inc"
    ;

// The project's README: how to build, check and run it, on the robot safely, and after an fw upgrade
const char* kReadme =  // tools/templates/new/README.md.in
#include "fw_new_README_md.inc"
    ;
}  // namespace

int new_project(int argc, char** argv) {
    std::string name, path;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--path" && i + 1 < argc) path = argv[++i];
        else if (!a.empty() && a[0] != '-' && name.empty()) name = a;
        else return bad_argument("new", a);
    }
    if (name.empty()) return bad_usage("new", "name the project");
    // A ROS package name: lowercase letters, digits and _, starting with a letter
    bool valid = std::islower(static_cast<unsigned char>(name[0])) != 0;
    for (char c : name)
        valid = valid && (std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) ||
                          c == '_');
    if (!valid) {
        std::fprintf(stderr,
                     "fw new: '%s' is not a valid package name (lowercase letters, digits and _, starting with a "
                     "letter)\n",
                     name.c_str());
        return 1;
    }
    // An installed package's runs go to ~/.local/share/fw/<package>: assets is the shared robots' and worlds'
    if (name == std::filesystem::path(fw::sim_protocol::host_assets_rel).filename().string()) {
        std::fprintf(stderr, "fw new: '%s' is taken: ~/%s holds the shared robots and worlds; pick another name\n",
                     name.c_str(), fw::sim_protocol::host_assets_rel);
        return 1;
    }
    namespace fs = std::filesystem;
    const fs::path root = fs::path(path.empty() ? "." : path) / name;
    std::error_code ec;
    if (fs::exists(root, ec) && !fs::is_empty(root, ec)) {
        std::fprintf(stderr, "fw new: %s exists and is not empty; nothing was written\n", root.string().c_str());
        return 1;
    }
    auto subst = [&](std::string t) {
        for (std::size_t p; (p = t.find("@NAME@")) != std::string::npos;) t.replace(p, 6, name);
        for (std::size_t p; (p = t.find("@VERSION@")) != std::string::npos;) t.replace(p, 9, FW_VERSION);
        for (std::size_t p; (p = t.find("@IMAGE@")) != std::string::npos;) t.replace(p, 7, FW_BASE_IMAGE);
        for (std::size_t p; (p = t.find("@ROBOTS@")) != std::string::npos;)
            t.replace(p, 8, fw::sim_protocol::robots_root);
        for (std::size_t p; (p = t.find("@HOST_ASSETS@")) != std::string::npos;)
            t.replace(p, 13, fw::sim_protocol::host_assets_rel);
        return t;
    };
    const std::vector<std::pair<std::string, std::string>> files = {
        {"README.md", subst(kReadme)},
        {"package.xml", subst(kPackageXml)},
        {"CMakeLists.txt", subst(kCMakeLists)},
        {".gitignore", kGitignore},
        {".devcontainer/Dockerfile", subst(kDevDockerfile)},
        {".devcontainer/devcontainer.json", subst(kDevContainerJson)},
        {kClaudeSkillPath, claude_skill()},  // Claude Code reads it on demand (fw docs); fw skill --update renews it
        {"drivers/example_count/example_count.cpp", kExampleCount},  // the folder is the driver's name
        {"drivers/example_pulse/example_pulse.cpp", kExamplePulse},
        {"algorithms/example/example_print.cpp", kExampleAlgorithm},
        {"graphs/example.graph.yaml", kExampleGraph},
        {"graphs/example_job.graph.yaml", kExampleJobGraph},
    };
    for (const char* d :
         {"drivers", "algorithms", "types", "params", "config", "bags", "data", "graphs", "graphs/trees", "systems"})
        fs::create_directories(root / d, ec);
    for (const char* d : {"types", "params", "config", "bags", "graphs/trees", "systems"})
        std::ofstream(root / d / ".gitkeep");  // systems: graphs run from source only
    for (const auto& [rel, text] : files) {
        fs::create_directories((root / rel).parent_path(), ec);
        std::ofstream f(root / rel, std::ios::binary);
        f << text;
        if (!f) {
            std::fprintf(stderr, "fw new: cannot write %s\n", (root / rel).string().c_str());
            return 1;
        }
    }
    std::printf(
        "fw new: created %s\n"
        "  build:  cd %s && colcon build && source install/setup.bash\n"
        "  run:    fw launch graphs/example.graph.yaml\n"
        "  docs:   fw docs --path   (Claude Code: .claude/skills/fw/SKILL.md)\n",
        root.string().c_str(), root.string().c_str());
    return 0;
}

int skill(int argc, char** argv) {
    bool update = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--update") update = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return bad_argument("skill", a);
    }
    const std::string text = claude_skill();
    if (!update) {
        if (!root.empty()) return bad_usage("skill", "--root goes with --update");
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    root = project_root_from(root.empty() ? fs::current_path() : fs::path(root));
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw skill: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / kClaudeSkillPath;
    std::error_code ec;
    const bool existed = fs::exists(file, ec);
    if (existed) {
        std::ifstream in(file, std::ios::binary);
        const std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in.is_open() && old == text) {
            std::printf("fw skill: %s is up to date (fw %s)\n", file.string().c_str(), FW_VERSION);
            return 0;
        }
    }
    fs::create_directories(file.parent_path(), ec);
    const fs::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << text;
        if (!out) {
            std::fprintf(stderr, "fw skill: cannot write %s\n", tmp.string().c_str());
            fs::remove(tmp, ec);
            return 1;
        }
    }
    fs::rename(tmp, file, ec);  // whole or not at all
    if (ec) {
        std::fprintf(stderr, "fw skill: cannot write %s: %s\n", file.string().c_str(), ec.message().c_str());
        fs::remove(tmp, ec);
        return 1;
    }
    std::printf("fw skill: %s %s (fw %s)\n", existed ? "updated" : "wrote", file.string().c_str(), FW_VERSION);
    return 0;
}
}  // namespace fw_cli
