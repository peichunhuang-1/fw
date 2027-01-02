// The commands of fw: main() runs them from this table, and fw help, what is said about a wrong argument and the shell
// completion read it. fw/tests/check_commands_doc.py compares its usage with what each command reads and with
// docs/reference/commands.md.
#include <regex>

#include "spec.hpp"
#include "../../src/cli_usage.hpp"

namespace fw_cli {

namespace {

const char* const kCore = "Core Commands";
const char* const kDocs = "Documentation & Diagnostics";
const char* const kRuntime = "Runtime, Parameters, Data & Behavior Trees";

int help(int argc, char** argv) {
    if (argc > 1) return bad_argument("help", argv[1]);
    return print_command_help(argc ? argv[0] : "");
}

int rec(int argc, char** argv) { return fw::rec::rec_command(argc, argv, project_root_from(fs::current_path())); }

const std::vector<Command>& commands() {
    static const std::vector<Command> all = {
        {"new", kCore, "<name> [--path <dir>]", "Create a new fw project", new_project,
         "fw new <name> [--path <dir>]\n",
         "Writes a ROS 2 package <name> in <dir> (default: this folder) with an example graph, its block and tests.\n"},
        {"check", kCore, "[options] <graph>", "Validate a graph or behavior tree (--tree)", check,
         "fw check [--explain] [--profile dev|prod] [--target real|sim] <graph>\n"
         "fw check --json [--stdin | --stdin-files] [--profile dev|prod] [--target real|sim] <graph>\n"
         "fw check --json [--stdin-files] --tree <tree.yaml>\n",
         "--explain adds each problem's cause and fix. For editors: --json prints the result as JSON, --stdin reads the\n"
         "graph's text, --stdin-files the texts of several files.\n"},
        {"explain", kCore, "<code> | --list [--json]", "Explain a fw check diagnostic code and how to fix it", explain,
         "fw explain <code> [--json]\n"
         "fw explain --list [--json]\n",
         "What a diagnostic's code in fw check --json means (R1, type_mismatch, subgraph_port, ...), when it\n"
         "happens, and the smallest change that fixes it. --list lists every code.\n"},
        {"launch", kCore, "[options] <graph>", "Launch a graph (real or sim target)", launch,
         "fw launch <graph> [--profile dev|prod] [--target real|sim] [--instance <name>]\n"
         "          [--runtime-dir <dir>] [-o <file>] [--no-run] [--for-install]\n",
         "-o writes the launch file there, --no-run only writes it; --for-install writes the one a .deb has.\n"},
        {"build", kCore, "", "Build this project's package with colcon", build,
         "fw build [--root <project>] [--workspace <dir>]\n",
         "Runs colcon build --packages-select <package> in the workspace: the nearest folder above the project that\n"
         "has install/setup.bash, else the project itself. Source install/setup.bash afterwards, as after colcon.\n"},
        {"manifest", kCore, "[...]", "Build or inspect merged fw package manifests", manifest,
         "fw manifest [--all] [--json]\n"
         "fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]\n"
         "            [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...\n",
         "Without --package, the manifests of every package found, merged; fw_add_blocks() runs the other form.\n"},
        {"packages", kCore, "[--json]", "Show AMENT_PREFIX_PATH overlay order, shadowed packages & ABI", packages,
         "fw packages [--json]\n",
         "Lists AMENT_PREFIX_PATH search order, discovered fw packages, active prefix,\n"
         "shadowed lower-priority prefixes, ABI compatibility status, and exported asset counts.\n"},
        {"pack", kCore, "[...]", "Export this project as an installable .deb package", pack,
         "fw pack [--root <project>] [-o <out-dir>] [--prefix <dir>] [--version <ver>] [--no-build] [--allow-todo]\n"
         "        [--verify]\n",
         "Builds and packages an fw project into a reproducible Debian package (.deb) installing under\n"
         "/opt/ros/<ROS_DISTRO> (--prefix: elsewhere), complete with headers, libraries, subgraphs, trees, launch\n"
         "files, and docs.\n"},
        {"types", kCore, "[--json] [--root <project>]", "List port types and services", types,
         "fw types [--json] [--stdin-files] [--root <project>]\n", ""},
        {"scaffold", kCore, "[...]", "Scaffold blocks, params, hardware, types, or adapters", scaffold,
         "fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition\n"
         "            [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]...\n"
         "            [--inout <port>[=<type>]]... [--resource <port>[=<type>][:read|write]]... [--period <n>ns|us|ms|s]\n"
         "            [--class] [--root <project>] [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...\n"
         "fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>]\n"
         "            [--root <project>]\n"
         "fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit> | --field <name>:bool|string]...\n"
         "            [--root <project>]\n"
         "fw scaffold <Type> --kind adapter --to <msg> [--root <project>]\n"
         "fw scaffold --spec <file | -> [--json] [--edits] [--stdin-files] [--root <project>]\n",
         "hardware: FW_HARDWARE, what an algorithm needs of the robot's hardware; its values come from robot://.\n"
         "adapter: a TypeAdapter, the type crosses as the .msg. --spec: what a spec says (fw spec schema).\n"},
        {"spec", kCore, "schema|check|show|list|apply", "Inspect and edit block/type specs", spec,
         "fw spec schema [--json]\n"
         "fw spec check [--json] [--stdin-files] [--edit <file>[#<name>]] [--rename <old>=<new>]... [--root <project>]\n"
         "fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]\n"
         "fw spec list [--json] [--stdin-files] [--root <project>]\n"
         "fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]\n",
         "schema: each kind's keys (--json: the JSON Schema); check: a spec on stdin, would fw scaffold write it;\n"
         "show: a file's registrations as specs; list: the project's registrations and structs; apply: a spec's\n"
         "changes to an existing registration or struct.\n"},

        {"docs", kDocs, "[--path] | generate|list|show", "The documentation of fw, and of a project's types (Doxygen)",
         docs,
         "fw docs [--path]\n"
         "fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]\n"
         "fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]\n"
         "fw docs show <id-or-name> [--expand] [--root <project>] [--json]\n",
         "(default) / --path   Print the directory containing this fw version's user documentation.\n"
         "generate             Run Doxygen + fw registration analysis on a project's types/ and params/.\n"
         "list                 List documented types/blocks across this project, AMENT_PREFIX_PATH, and built-in fw.\n"
         "show <id-or-name>    Display a type's ROS Message Wiki definition (use --expand for recursive fields).\n"},
        {"doctor", kDocs, "[--json] [--root <project>]", "Verify ROS 2, AMENT_PREFIX_PATH, doxygen, and packages",
         doctor, "fw doctor [--root <project>] [--json]\n",
         "Checks the local fw environment: ROS_DISTRO, AMENT_PREFIX_PATH, doxygen availability,\n"
         "user and API documentation paths, discovered fw packages, and current project health.\n"},
        {"completion", kDocs, "bash|zsh", "Print shell completion script", completion, "fw completion bash|zsh\n",
         "Prints a shell completion script to stdout. Example:\n"
         "  eval \"$(fw completion bash)\"\n"},
        {"skill", kDocs, "[--update]", "Print or update the Claude Code skill file", skill,
         "fw skill\n"
         "fw skill --update [--root <project>]\n",
         ""},
        {"help", kDocs, "[<command>]", "Show this list, or a command's options", help,
         "fw help [<command>]   (or --help / -h on any command; fw --version)\n", ""},

        {"graph", kCore, "new|edit|extract|operations", "Change a graph file, as the editor's canvas does", graph,
         "fw graph new <graph> [--ros-distro <distro>]\n"
         "fw graph edit <graph> <operation> [<name>=<value>]...\n"
         "fw graph edit <graph> --ops <file | ->\n"
         "fw graph edit <graph> --json\n"
         "fw graph extract <graph> --blocks <a,b,...> --name <name> [--description <text>] [--json]\n"
         "fw graph operations [--json]\n",
         "edit changes only the lines the operation is about; comments stay. fw graph operations lists the operations\n"
         "and what each takes. An empty value (policy=) takes the setting out. --ops: a JSON list, all of it or nothing.\n"
         "extract moves blocks into graphs/subgraphs/<name>.subgraph.yaml. --json, for editors: the text and what to do\n"
         "come on stdin, the new text goes to stdout, and no file is read or written.\n"},
        {"tree", kCore, "new|edit|operations", "Change a behavior tree's file, as the tree editor does", tree,
         "fw tree new <tree>\n"
         "fw tree edit <tree> <operation> [<name>=<value>]...\n"
         "fw tree edit <tree> --ops <file | ->\n"
         "fw tree edit <tree> --json\n"
         "fw tree operations [--json]\n",
         "As fw graph edit, for a *.tree.yaml. A node is named by its name in the tree, or by where it is: . the root,\n"
         "0.2 the third child of its first. fw tree operations lists the operations and what each takes.\n"},

        {"ps", kRuntime, "[--json]", "List the graphs that run on this machine, and their boxes", ps,
         "fw ps [--json]\n", ""},
        {"stop", kRuntime, "[<graph>]", "Stop a running graph, as Ctrl-C at its fw launch does", stop,
         "fw stop [<graph>] [--timeout <s>] [--no-wait]\n",
         "Returns once every box has stopped, or fails after --timeout (60 s). Without a graph: the only one running.\n"},
        {"stats", kRuntime, "[<graph>]", "Rates, counts and losses of a running graph's ports and topics", stats,
         "fw stats [<graph>] [--box <box>] [--json]\n",
         "Two samples a second apart. --json: both, as the boxes send them.\n"},
        {"tap", kRuntime, "[<graph>] [...]", "List or switch the taps of a running graph", tap,
         "fw tap [<graph>]\n"
         "fw tap [<graph>] --output <block.port> | --trace <tree> | --key <tree>/<key> | --resource <name>\n"
         "       [--record on|off] [--publish on|off] [--period <n>ms|s]\n",
         "The first lists what can be tapped. A switch that is not named stays; the graph file is not changed.\n"
         "--period: how often a resource is sampled.\n"},
        {"crashes", kRuntime, "[<graph>]", "The latest crashes of boxes, or --clear them", crashes,
         "fw crashes [<graph>] [--json]\n"
         "fw crashes <graph> --clear\n",
         ""},
        {"params", kRuntime, "set|diff|commit|discard|edit", "Try, commit and write parameters", params,
         "fw params set [--runtime-dir <dir>] [--root <project>] [<instance>:]config://<file>#/<key> <value>\n"
         "fw params diff|commit|discard [--runtime-dir <dir>] [--group <g>] [--root <project>]\n"
         "          [config://<file>[#/<scope>]]\n"
         "fw params edit [--runtime-dir <dir>] [--root <project>] config://<file>[#/<scope>] <key>=<value>...\n"
         "fw params edit --json                           for editors: the text and the edits on stdin\n",
         "The value is YAML: 2.5, true, [1, 2], \"text\". set changes what runs, and commit writes it into the file;\n"
         "edit writes into the file, whether anything runs or not. A key in a map is <map>/<key>. An empty value\n"
         "(<key>=) takes the key out of the file, so that its DEFAULT holds.\n"},
        {"data", kRuntime, "backups|restore", "Manage data:// backups", data,
         "fw data backups data://<file> [--json] [--root <project>]\n"
         "fw data restore data://<file> --backup <n> [--root <project>]\n",
         "n comes from fw data backups; the boxes using the file are stopped.\n"},
        {"bt", kRuntime, "import|export|trace", "Import/export BT.CPP XML or inspect BT MCAP traces", bt,
         std::string("fw bt import <file.xml> <dir under graphs/> [--force] [--json]\n"
                     "fw bt export <tree.yaml> [-o <file.xml>] [--json]\n") +
             fw::rec::kTraceUsage,
         ""},
        {"rec", kRuntime, "list|show|topics|recover|...", "Manage MCAP recordings", rec, fw::rec::kRecUsage,
         "time: 2026-11-10, 2026-11-10T08:00, or back from now: 30m, 2h, 3d, 1w. session: its name or a unique prefix.\n"
         "Recordings are looked for in the project's out/runs, FW_RUNTIME_DIR's and ~/.local/share/fw/<package>'s\n"
         "(--all: every package's there); --runtime-dir <dir>: only that folder's.\n"},
        {"robots", kRuntime, "root|list|diff|sync|migrate", "The shared robots, and the project's own against them",
         robots,
         "fw robots root [--json] [--root <project>]\n"
         "fw robots list [--json] [--root <project>]\n"
         "fw robots diff [<robot>] [--json] [--root <project>]\n"
         "fw robots sync <robot> --to-shared|--from-shared [--dry-run] [--force] [--json] [--root <project>]\n"
         "fw robots migrate [--root <project>]\n",
         std::string("Shared robot repositories live on the host at ~/") + fw::sim_protocol::host_assets_rel +
             "/robots (managed by fw_sim)\nand are mounted at " + fw::sim_protocol::robots_root +
             " in fw's dev container; the simulated world reads them there too.\n"
             "diff: whether the project's robot (robots/<name>/) is the shared one of its name, and where not; exits 1 "
             "when\none of them is not. sync copies the robot's folder, one way or the other: it deletes nothing, and "
             "stops before it\nwrites over what is committed nowhere, unless --force.\n"},
        {"sim", kRuntime, "world [...]", "Inspect simulated world state", sim,
         "fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]\n",
         "The simulated world on this ROS domain, and whether the graph may run in it; starts nothing.\n"},
    };
    return all;
}

}  // namespace

const Command* find_command(const std::string& name) {
    for (const auto& c : commands())
        if (name == c.name) return &c;
    return nullptr;
}

std::string command_list() {
    std::string out;
    const char* group = nullptr;
    for (const auto& c : commands()) {
        if (c.group != group) out += std::string(group ? "\n" : "") + c.group + ":\n";
        group = c.group;
        std::string left = std::string("  ") + c.name + " " + c.arguments;
        left.resize(std::max<std::size_t>(left.size(), 38), ' ');
        out += left + " " + c.summary + "\n";
    }
    return out + "\nRun `fw <command> --help` or `fw help <command>` for detailed options.\n";
}

int print_command_help(const std::string& name) {
    if (name.empty()) {
        std::printf("fw %s - C++17 / ROS 2 robotics framework CLI\n\nUsage: fw <command> [options]\n\n%s", FW_VERSION,
                    command_list().c_str());
        return 0;
    }
    const Command* c = find_command(name);
    if (!c) {
        std::fprintf(stderr, "fw help: unknown command '%s' (fw help lists them)\n", name.c_str());
        return 2;
    }
    std::printf("%s%s%s", fw::internal::usage_lines(c->usage, name).c_str(), c->about.empty() ? "" : "\n",
                c->about.c_str());
    return 0;
}

int bad_usage(const std::string& command, const std::string& why) {
    return fw::internal::bad_usage(find_command(command.substr(0, command.find(' ')))->usage, command, why);
}

int bad_argument(const std::string& command, const std::string& arg) {
    return fw::internal::bad_argument(find_command(command.substr(0, command.find(' ')))->usage, command, arg);
}

// ---- fw completion: the commands, and each one's subcommands and options as its usage has them ----
namespace {

struct Words {
    std::set<std::string> subcommands, options;
};

Words words_of(const Command& c) {
    static const std::regex option("(^|[^A-Za-z0-9<-])(--?[a-z][a-z-]*)"), word("[a-z]+");
    Words w;
    const std::string usage = c.usage;
    for (std::sregex_iterator m(usage.begin(), usage.end(), option), end; m != end; ++m) w.options.insert((*m)[2]);
    for (const auto& line : split(usage, '\n')) {
        const std::string head = std::string("fw ") + c.name + " ";
        if (!starts_with(line, head)) continue;
        for (const auto& s : split(line.substr(head.size(), line.find(' ', head.size()) - head.size()), '|'))
            if (std::regex_match(s, word)) w.subcommands.insert(s);
    }
    return w;
}

std::string spaced(const std::set<std::string>& words) {
    return joined(std::vector<std::string>(words.begin(), words.end()), " ");
}

}  // namespace

int completion(int argc, char** argv) {
    if (argc != 1) return bad_usage("completion", "name the shell: bash or zsh");
    const std::string shell = argv[0];
    if (shell != "bash" && shell != "zsh")
        return bad_usage("completion", "unsupported shell '" + shell + "' (expected bash or zsh)");
    std::string names, described, words;
    for (const auto& c : commands()) {
        const Words w = words_of(c);
        names += std::string(names.empty() ? "" : " ") + c.name;
        described += std::string("    \"") + c.name + ":" + c.summary + "\"\n";  // a summary has 's, and no " or $
        words += std::string("    ") + c.name + ") subs=\"" + spaced(w.subcommands) + "\" options=\"" +
                 spaced(w.options) + "\" ;;\n";
    }
    if (shell == "bash")
        std::printf(R"sh(# bash completion for fw
_fw_complete() {
  local cur="${COMP_WORDS[COMP_CWORD]}" cmd="${COMP_WORDS[1]:-}" subs="" options="" words=""
  local cmds="%s"
  case "$cmd" in
%s  esac
  if [[ $COMP_CWORD -eq 1 ]]; then words="$cmds --help --version"
  elif [[ "$cur" == -* ]]; then words="$options --help"
  elif [[ $COMP_CWORD -eq 2 && -n "$subs" ]]; then words="$subs"
  elif [[ $COMP_CWORD -eq 2 && "$cmd" == help ]]; then words="$cmds"
  elif [[ $COMP_CWORD -eq 2 && "$cmd" == explain ]]; then words="$(fw explain --list 2>/dev/null | awk '{print $1}')"
  elif [[ $COMP_CWORD -eq 3 && "$cmd ${COMP_WORDS[2]}" == "docs show" ]]; then
    words="$(fw docs list --types 2>/dev/null | awk '{print $1}')"
  fi
  COMPREPLY=( $(compgen -W "$words" -- "$cur") )
}
complete -o default -F _fw_complete fw
)sh",
                    names.c_str(), words.c_str());
    else
        std::printf(R"sh(#compdef fw
_fw() {
  local subs options
  local -a cmds
  cmds=(
%s  )
  case $words[2] in
%s  esac
  if (( CURRENT == 2 )); then _describe 'command' cmds
  elif [[ $words[CURRENT] == -* ]]; then compadd -- ${=options} --help
  elif (( CURRENT == 3 )) && [[ -n $subs ]]; then compadd -- ${=subs}
  elif (( CURRENT == 3 )) && [[ $words[2] == help ]]; then _describe 'command' cmds
  else _files
  fi
}
compdef _fw fw
)sh",
                    described.c_str(), words.c_str());
    return 0;
}

}  // namespace fw_cli
