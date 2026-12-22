// The fw command line tool: one executable; tools/fw/<command>.cpp has each of its commands, cli.hpp
// what they share, usage() below lists them.
#ifdef FW_WITH_ROS_WRITERS
#include <rclcpp/rclcpp.hpp>

#include "fw/ros/fs_writers.hpp"
#include "fw/ros/sim_world.hpp"
#endif

#include "spec.hpp"

namespace fw_cli {
int usage() {
    std::fprintf(stderr,
                 "usage: fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]\n"
                 "                   [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...\n"
                 "       fw manifest [--all] [--json]\n"
                 "       fw packages [--json]                     (discovered fw packages, AMENT_PREFIX_PATH order, shadowed & ABI)\n"
                 "       fw pack [--root <project>] [-o <out-dir>] [--prefix <dir>] [--version <ver>] [--no-build] [--allow-todo] [--verify]\n"
                 "       fw check [--json [--stdin | --stdin-files] | --explain] [--profile dev|prod] [--target real|sim] <graph>\n"
                 "       fw check --json [--stdin-files] --tree <tree.yaml>\n"
                 "       fw explain <code> [--json] | fw explain --list [--json]   (what a fw check diagnostic's code means and how to fix it)\n"
                 "       fw launch <graph> [-o <file>] [--no-run] [--for-install] [--profile dev|prod] [--target real|sim] [--instance <name>] [--runtime-dir <dir>]\n"
                 "       fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]   (the simulated world, and whether\n"
                 "                    the graph may run in it; starts nothing)\n"
                 "       fw new <name> [--path <dir>]\n"
                 "       fw docs [--path]                         (the documentation of this fw version)\n"
                 "       fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]\n"
                 "       fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]\n"
                 "       fw docs show <id-or-name> [--expand] [--root <project>] [--json]\n"
                 "       fw doctor [--root <project>] [--json]    (check ROS 2, doxygen, docs, and fw packages)\n"
                 "       fw completion bash|zsh                   (shell completion script)\n"
                 "       fw help [<command>]                      (or --help / -h on any command; fw --version)\n"
                 "       fw robots root|list|migrate [--json] [--root <project>]   (shared robots at ~/%s/robots, read-only at %s)\n"
                 "       fw skill [--update [--root <project>]]   (the Claude Code skill; --update writes it to the project)\n"
                 "       fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition\n"
                 "                   [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]...\n"
                 "                   [--inout <port>[=<type>]]... [--resource <port>[=<type>][:read|write]]... [--period <n>ns|us|ms|s]\n"
                 "                   [--class] [--root <project>] [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...\n"
                 "       fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>] [--root <project>]\n"
                 "       fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit> | --field <name>:bool|string]... [--root <project>]\n"
                 "                   (FW_HARDWARE: what an algorithm needs of the robot's hardware; its values come from robot://)\n"
                 "       fw scaffold <Type> --kind adapter --to <msg> [--root <project>]   (a TypeAdapter: the type crosses as the .msg)\n"
                 "       fw scaffold --spec <file | -> [--json] [--edits] [--stdin-files] [--root <project>]   (what a spec says; fw spec schema has what it may say)\n"
                 "       fw spec schema [--json]                  (fw_spec 1.3: each kind's keys; --json: its JSON Schema)\n"
                 "       fw spec check [--json] [--stdin-files] [--edit <file>[#<name>]] [--rename <old>=<new>]... [--root <project>]   (a spec on stdin: would fw scaffold write it; writes nothing)\n"
                 "       fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]   (its registrations as specs; read-only)\n"
                 "       fw spec list [--json] [--stdin-files] [--root <project>]   (the project's registrations and structs)\n"
                 "       fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]   (apply spec edits to an existing registration or struct)\n"
                 "       fw types [--json] [--stdin-files] [--root <project>]\n"
                 "       fw bt import <file.xml> <dir under graphs/> [--force] [--json]\n"
                 "       fw bt export <tree.yaml> [-o <file.xml>] [--json]\n"
                 "       fw bt trace <file.mcap> [--block <name>] [--at <seconds>] [--json]\n"
                 "       fw rec list|show|note|recover|rm|prune ...   (fw rec for its usage)\n"
                 "       fw params set [--runtime-dir <dir>] config://<file>#/<key> <value>   (YAML: 2.5, true, [1, 2], \"text\")\n"
                 "       fw params diff|commit|discard [--runtime-dir <dir>] [--group <g>] [config://<file>[#/<scope>]]\n"
                 "       fw data backups data://<file>\n"
                 "       fw data restore data://<file> --backup <n>   (n from fw data backups; the boxes using it are stopped)\n"
                 "         (options: --root <project>; default: the package.xml above this folder)\n",
                 fw::sim_protocol::host_assets_rel, fw::sim_protocol::robots_root);
    return 2;
}
}  // namespace fw_cli

using namespace fw_cli;  // main() as it was beside fw.cpp's anonymous namespace

int main(int argc, char** argv) {
#ifdef FW_WITH_ROS_WRITERS
    fw::ros::register_fs_writers();  // out://, state://
#endif
    if (argc < 2) return usage();
    if (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0) return print_command_help("");
    if (std::strcmp(argv[1], "--version") == 0) {
        std::printf("fw %s\n", FW_VERSION);
        return 0;
    }
    if (std::strcmp(argv[1], "help") == 0) return print_command_help(argc >= 3 ? argv[2] : "");
    // Subcommand --help / -h returns exit 0 for every command
    if (argc >= 3 && (std::strcmp(argv[2], "--help") == 0 || std::strcmp(argv[2], "-h") == 0))
        return print_command_help(argv[1]);
    if (std::strcmp(argv[1], "manifest") == 0) return argc == 2 ? merged() : manifest(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "packages") == 0) return packages(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "pack") == 0) return pack(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "check") == 0) return check(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "explain") == 0) return explain(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "launch") == 0) return launch(argc - 2, argv + 2);
#ifdef FW_WITH_ROS_WRITERS
    if (std::strcmp(argv[1], "sim") == 0 && argc >= 3 && std::strcmp(argv[2], "world") == 0)
        return sim_world(argc - 3, argv + 3);
#endif
    if (std::strcmp(argv[1], "new") == 0) return new_project(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "docs") == 0) {
        for (int i = 2; i < argc; ++i)
            if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
                return print_command_help("docs");
        return docs(argc - 2, argv + 2);
    }
    if (std::strcmp(argv[1], "doctor") == 0) {
        for (int i = 2; i < argc; ++i)
            if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
                return print_command_help("doctor");
        return doctor(argc - 2, argv + 2);
    }
    if (std::strcmp(argv[1], "completion") == 0) return completion(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "skill") == 0) return skill(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "robots") == 0) return robots(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "scaffold") == 0) return scaffold(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "types") == 0) return types(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "spec") == 0) return spec(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "params") == 0) return params(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "data") == 0) return data(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "bt") == 0) return bt(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "rec") == 0) return fw::rec::rec_command(argc - 2, argv + 2, project_root_from(fs::current_path()));
    std::fprintf(stderr, "fw: unknown command '%s'\n", argv[1]);
    return usage();
}
