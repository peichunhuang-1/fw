// fw doctor, fw completion, and structured subcommand --help.
#include "cli.hpp"
#include "ros_env.hpp"

#include "../../src/doc_engine.hpp"
#include "../../src/robots_root.hpp"

namespace fw_cli {

namespace {

std::vector<std::string> split_colon_env(const char* name) {
    std::vector<std::string> out;
    const char* env = std::getenv(name);
    if (!env || !*env) return out;
    std::stringstream ss(env);
    for (std::string item; std::getline(ss, item, ':');)
        if (!item.empty()) out.push_back(std::move(item));
    return out;
}

std::string executable_path() {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : exe.string();
}

}  // namespace

int print_command_help(const std::string& cmd) {
    if (cmd.empty() || cmd == "fw") {
        std::printf(
            "fw %s - C++17 / ROS 2 robotics framework CLI\n\n"
            "Usage: fw <command> [options]\n\n"
            "Core Commands:\n"
            "  new <name> [--path <dir>]          Create a new fw project\n"
            "  check [options] <graph>            Validate a graph or behavior tree (--tree)\n"
            "  explain <code> | --list [--json]   Explain a fw check diagnostic code and how to fix it\n"
            "  launch [options] <graph>           Launch a graph (real or sim target)\n"
            "  manifest [...]                     Build or inspect merged fw package manifests\n"
            "  packages [--json]                  Show AMENT_PREFIX_PATH overlay order, shadowed packages & ABI\n"
            "  pack [...]                         Export this project as an installable .deb package\n"
            "  types [--json] [--root <project>]  List port types and services\n"
            "  scaffold [...]                     Scaffold blocks, params, hardware, types, or adapters\n"
            "  spec schema|check|show|list|apply  Inspect and edit block/type specs\n"
            "\n"
            "Documentation & Diagnostics:\n"
            "  docs [--path]                      Print user documentation directory\n"
            "  docs generate|list|show [...]      Generate, list, or inspect type Wiki docs (Doxygen)\n"
            "  doctor [--json] [--root <project>] Verify ROS 2, AMENT_PREFIX_PATH, doxygen, and packages\n"
            "  completion bash|zsh                Print shell completion script\n"
            "  skill [--update]                   Print or update the Claude Code skill file\n"
            "\n"
            "Runtime, Parameters, Data & Behavior Trees:\n"
            "  params set|diff|commit|discard     Inspect and commit runtime parameter changes\n"
            "  data backups|restore               Manage data:// backups\n"
            "  bt import|export|trace             Import/export BT.CPP XML or inspect BT MCAP traces\n"
            "  rec list|show|note|recover|rm|prune  Manage MCAP recordings\n"
            "  robots root|list|migrate [...]     Inspect fixed robots root or migrate old devcontainer\n"
            "  sim world [...]                    Inspect simulated world state\n"
            "\n"
            "Run `fw <command> --help` or `fw help <command>` for detailed options.\n",
            FW_VERSION);
        return 0;
    }

    if (cmd == "docs") {
        std::printf(
            "usage: fw docs [--path]\n"
            "       fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]\n"
            "       fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]\n"
            "       fw docs show <id-or-name> [--expand] [--root <project>] [--json]\n"
            "\n"
            "Commands:\n"
            "  (default) / --path   Print the directory containing this fw version's user documentation.\n"
            "  generate             Run Doxygen + fw registration analysis on a project's types/ and params/.\n"
            "  list                 List documented types/blocks across this project, AMENT_PREFIX_PATH, and built-in fw.\n"
            "  show <id-or-name>    Display a type's ROS Message Wiki definition (use --expand for recursive fields).\n");
        return 0;
    }
    if (cmd == "doctor") {
        std::printf(
            "usage: fw doctor [--root <project>] [--json]\n\n"
            "Checks the local fw environment: ROS_DISTRO, AMENT_PREFIX_PATH, doxygen availability,\n"
            "user and API documentation paths, discovered fw packages, and current project health.\n");
        return 0;
    }
    if (cmd == "completion") {
        std::printf(
            "usage: fw completion bash|zsh\n\n"
            "Prints a shell completion script to stdout. Example:\n"
            "  eval \"$(fw completion bash)\"\n");
        return 0;
    }
    if (cmd == "check") {
        std::printf(
            "usage: fw check [--json [--stdin | --stdin-files] | --explain] [--profile dev|prod] [--target real|sim] <graph>\n"
            "       fw check --json [--stdin-files] --tree <tree.yaml>\n");
        return 0;
    }
    if (cmd == "explain") {
        std::printf(
            "usage: fw explain <code> [--json]\n"
            "       fw explain --list [--json]\n\n"
            "What a diagnostic's code in fw check --json means (R1, type_mismatch, subgraph_port, ...), when it\n"
            "happens, and the smallest change that fixes it. --list lists every code.\n");
        return 0;
    }
    if (cmd == "launch") {
        std::printf(
            "usage: fw launch <graph> [-o <file>] [--no-run] [--profile dev|prod] [--target real|sim] [--instance <name>]\n");
        return 0;
    }
    if (cmd == "manifest") {
        std::printf(
            "usage: fw manifest [--all] [--json]\n"
            "       fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]\n"
            "                   [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...\n");
        return 0;
    }
    if (cmd == "packages") {
        std::printf(
            "usage: fw packages [--json]\n\n"
            "Lists AMENT_PREFIX_PATH search order, discovered fw packages, active prefix,\n"
            "shadowed lower-priority prefixes, ABI compatibility status, and exported asset counts.\n");
        return 0;
    }
    if (cmd == "pack") {
        std::printf(
            "usage: fw pack [--root <project>] [-o <out-dir>] [--prefix /opt/ros/$ROS_DISTRO]\n"
            "               [--version <ver>] [--no-build] [--allow-todo] [--verify]\n\n"
            "Builds and packages an fw project into a reproducible Debian package (.deb) installing under\n"
            "/opt/ros/<ROS_DISTRO>, complete with headers, libraries, subgraphs, trees, launch files, and docs.\n");
        return 0;
    }
    if (cmd == "new") {
        std::printf("usage: fw new <name> [--path <dir>]\n");
        return 0;
    }
    if (cmd == "types") {
        std::printf("usage: fw types [--json] [--stdin-files] [--root <project>]\n");
        return 0;
    }
    if (cmd == "scaffold") {
        std::printf(
            "usage: fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition [...]\n"
            "       fw scaffold <Name> --kind params|type|hardware [...]\n"
            "       fw scaffold <Type> --kind adapter --to <msg> [--root <project>]\n"
            "       fw scaffold --spec <file | -> [--json] [--edits] [--stdin-files] [--root <project>]\n");
        return 0;
    }
    if (cmd == "spec") {
        std::printf(
            "usage: fw spec schema [--json]\n"
            "       fw spec check [--json] [--stdin-files] [--edit <file>[#<name>]] [--rename <old>=<new>]... [--root <project>]\n"
            "       fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]\n"
            "       fw spec list [--json] [--stdin-files] [--root <project>]\n"
            "       fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]\n");
        return 0;
    }
    if (cmd == "params") {
        std::printf(
            "usage: fw params set [<instance>:]config://<file>#/<key> <value>\n"
            "       fw params diff|commit|discard [--group <g>] [config://<file>[#/<scope>]]\n");
        return 0;
    }
    if (cmd == "data") {
        std::printf(
            "usage: fw data backups data://<file>\n"
            "       fw data restore data://<file> --backup <n>\n");
        return 0;
    }
    if (cmd == "bt") {
        std::printf(
            "usage: fw bt import <file.xml> <dir under graphs/> [--force] [--json]\n"
            "       fw bt export <tree.yaml> [-o <file.xml>] [--json]\n"
            "       fw bt trace <file.mcap> [--block <name>] [--at <seconds>] [--json]\n");
        return 0;
    }
    if (cmd == "rec") {
        std::printf("usage: fw rec list|show|note|recover|rm|prune ... (run `fw rec` for full subcommand usage)\n");
        return 0;
    }
    if (cmd == "robots") {
        std::printf(
            "usage: fw robots root [--json] [--root <project>]\n"
            "       fw robots list [--json]\n"
            "       fw robots migrate [--root <project>]\n\n"
            "Shared robot repositories live on the host at ~/%s/robots (managed by fw_sim)\n"
            "and are mounted read-only at %s in fw's dev container.\n",
            fw::sim_protocol::host_assets_rel, fw::sim_protocol::robots_root);
        return 0;
    }
    if (cmd == "skill") {
        std::printf("usage: fw skill [--update [--root <project>]]\n");
        return 0;
    }
    if (cmd == "sim") {
        std::printf("usage: fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]\n");
        return 0;
    }

    std::fprintf(stderr, "fw help: unknown command '%s'\n", cmd.c_str());
    return 2;
}

int doctor(int argc, char** argv) {
    bool json = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else {
            std::fprintf(stderr, "fw doctor: unknown option '%s'\n", a.c_str());
            return 2;
        }
    }
    if (root.empty()) root = project_root_from(fs::current_path());

    const char* ros_env = std::getenv("ROS_DISTRO");
    const std::string ros_distro = (ros_env && *ros_env) ? std::string(ros_env) : std::string();
    const auto prefixes = split_colon_env("AMENT_PREFIX_PATH");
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
            << ",\"fw_version\":" << fw::json_string(FW_VERSION)
            << ",\"fw_bin\":" << fw::json_string(exe)
            << ",\"ros_distro\":" << (ros_distro.empty() ? "null" : fw::json_string(ros_distro))
            << ",\"ament_prefix_path\":" << strings_json(prefixes)
            << ",\"doxygen\":{\"ok\":" << (dox_ver ? "true" : "false")
            << ",\"version\":" << (dox_ver ? fw::json_string(*dox_ver) : "null") << "}"
            << ",\"user_docs_dir\":" << opt(udocs)
            << ",\"api_docs_dir\":" << opt(adocs)
            << ",\"rmw\":" << (rmw.empty() ? "null" : fw::json_string(rmw))
            << ",\"ros_domain_id\":" << (domain.empty() ? "null" : fw::json_string(domain))
            << ",\"robots_root\":{\"target\":" << fw::json_string(fw::sim_protocol::robots_root)
            << ",\"host_rel\":" << fw::json_string(std::string(fw::sim_protocol::host_assets_rel) + "/robots")
            << ",\"dir\":" << fw::json_string(rroot.dir.string())
            << ",\"status\":" << fw::json_string(rroot.status)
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

int completion(int argc, char** argv) {
    if (argc != 1) return print_command_help("completion"), 2;
    const std::string shell = argv[0];
    if (shell == "bash") {
        std::printf(
            "# bash completion for fw\n"
            "_fw_complete() {\n"
            "  local cur prev cmd\n"
            "  cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
            "  prev=\"${COMP_WORDS[COMP_CWORD-1]}\"\n"
            "  cmd=\"${COMP_WORDS[1]:-}\"\n"
            "  local cmds=\"new check explain launch manifest packages pack types scaffold spec docs doctor completion skill params data bt rec robots sim help\"\n"
            "  if [[ $COMP_CWORD -eq 1 ]]; then\n"
            "    COMPREPLY=( $(compgen -W \"$cmds --help --version\" -- \"$cur\") )\n"
            "    return\n"
            "  fi\n"
            "  case \"$cmd\" in\n"
            "    docs)\n"
            "      if [[ $COMP_CWORD -eq 2 ]]; then\n"
            "        COMPREPLY=( $(compgen -W \"generate list show --path --help\" -- \"$cur\") )\n"
            "      elif [[ \"${COMP_WORDS[2]}\" == \"show\" && $COMP_CWORD -eq 3 ]]; then\n"
            "        local types\n"
            "        types=$(fw docs list --types 2>/dev/null | awk '{print $1}')\n"
            "        COMPREPLY=( $(compgen -W \"$types --expand --json --help\" -- \"$cur\") )\n"
            "      else\n"
            "        COMPREPLY=( $(compgen -W \"--root --out --format --types --blocks --package --expand --json --help\" -- \"$cur\") )\n"
            "      fi\n"
            "      ;;\n"
            "    doctor)\n"
            "      COMPREPLY=( $(compgen -W \"--root --json --help\" -- \"$cur\") )\n"
            "      ;;\n"
            "    robots)\n"
            "      if [[ $COMP_CWORD -eq 2 ]]; then\n"
            "        COMPREPLY=( $(compgen -W \"root list migrate --help\" -- \"$cur\") )\n"
            "      else\n"
            "        COMPREPLY=( $(compgen -W \"--root --json --help\" -- \"$cur\") )\n"
            "      fi\n"
            "      ;;\n"
            "    explain)\n"
            "      local codes\n"
            "      codes=$(fw explain --list 2>/dev/null | awk '{print $1}')\n"
            "      COMPREPLY=( $(compgen -W \"$codes --list --json --help\" -- \"$cur\") )\n"
            "      ;;\n"
            "    completion)\n"
            "      COMPREPLY=( $(compgen -W \"bash zsh --help\" -- \"$cur\") )\n"
            "      ;;\n"
            "    help)\n"
            "      COMPREPLY=( $(compgen -W \"$cmds\" -- \"$cur\") )\n"
            "      ;;\n"
            "    *)\n"
            "      COMPREPLY=( $(compgen -W \"--help --json\" -- \"$cur\") )\n"
            "      ;;\n"
            "  esac\n"
            "}\n"
            "complete -F _fw_complete fw\n");
        return 0;
    }
    if (shell == "zsh") {
        std::printf(
            "#compdef fw\n"
            "_fw() {\n"
            "  local -a cmds\n"
            "  cmds=(\n"
            "    'new:Create a new fw project'\n"
            "    'check:Validate a graph or behavior tree'\n"
            "    'explain:Explain a fw check diagnostic code'\n"
            "    'launch:Launch a graph'\n"
            "    'manifest:Inspect or generate package manifest'\n"
            "    'packages:List discovered fw packages, overlay order, and ABI status'\n"
            "    'pack:Export an fw project as a .deb package'\n"
            "    'types:List port types and services'\n"
            "    'scaffold:Scaffold blocks, params, hardware, or types'\n"
            "    'spec:Inspect and edit block/type specs'\n"
            "    'docs:Generate, list, or show documentation'\n"
            "    'doctor:Check fw environment health'\n"
            "    'completion:Print shell completion script'\n"
            "    'skill:Print or update Claude Code skill'\n"
            "    'params:Inspect and commit runtime parameters'\n"
            "    'data:Manage data:// backups'\n"
            "    'bt:Behavior tree XML import/export/trace'\n"
            "    'rec:Manage MCAP recordings'\n"
            "    'robots:Inspect fixed robots root or migrate old devcontainer'\n"
            "    'sim:Inspect simulated world'\n"
            "    'help:Show command help'\n"
            "  )\n"
            "  if (( CURRENT == 2 )); then\n"
            "    _describe 'command' cmds\n"
            "    return\n"
            "  fi\n"
            "  case $words[2] in\n"
            "    docs) _values 'subcommand' generate list show --path --help ;;\n"
            "    completion) _values 'shell' bash zsh ;;\n"
            "    doctor) _arguments '--root[Project root]:dir:_files -/' '--json[JSON output]' '--help[Show help]' ;;\n"
            "    robots) _values 'subcommand' root list migrate --help ;;\n"
            "  esac\n"
            "}\n"
            "compdef _fw fw\n");
        return 0;
    }
    std::fprintf(stderr, "fw completion: unsupported shell '%s' (expected bash or zsh)\n", shell.c_str());
    return 2;
}

}  // namespace fw_cli
