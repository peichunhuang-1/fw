// fw graph: a graph file changed from a terminal, a script or the editor (graph_edit.hpp).
#include "graph_edit.hpp"

#include "cli.hpp"

namespace fw_cli {
namespace {

const char* const kSubgraph = ".subgraph.yaml";

// "block.port" -> "resource", "call" or "serve", for the ports of these blocks that are one, from the manifests
std::map<std::string, std::string> port_roles(const std::string& text, const std::vector<std::string>& blocks) {
    std::map<std::string, std::string> types;
    const yaml_text::Doc d(text);
    const auto look = [&](const yaml_text::Node* of) {  // a box, or a sub-graph file, whose blocks are at its top
        for (const auto& name : blocks)
            if (const auto* b = yaml_text::value_of(yaml_text::value_of(of, "blocks"), name))
                for (const char* kind : {"algorithm", "driver", "device", "transport"})
                    if (const auto type = yaml_text::scalar_string(yaml_text::value_of(b, kind))) types[name] = *type;
    };
    look(d.root());
    if (const auto* boxes = yaml_text::value_of(d.root(), "boxes"))
        for (const auto& box : boxes->pairs) look(&box.value);
    std::map<std::string, std::string> out;
    const auto index = parse_json(fw::merged_manifest(fw::read_package_index()));
    if (!index) return out;
    for (const auto& package : list_of(*index, "packages"))
        for (const auto& block : list_of(package, "blocks"))
            for (const auto& [name, type] : types)
                if (str_or(block, "name") == type)
                    for (const auto& [list, role] : std::map<std::string, std::string>{
                             {"resources", "resource"}, {"calls", "call"}, {"serves", "serve"}})
                        for (const auto& port : list_of(block, list)) out[name + "." + str_or(port, "name")] = role;
    return out;
}

int extract(const std::string& file, const std::vector<std::string>& blocks, const std::string& name,
            const std::string& description, bool json) {
    const bool subgraph = ends_with(file, kSubgraph);
    try {
        if (json) {
            const auto in = parse_json(all_of_stdin());
            if (!in || !member(*in, "text").is_string())
                return edit_answer(Json{
                    {"error", "stdin is {\"text\", \"blocks\", \"instance\", \"ref\", \"roles\", \"description\"}"}});
            std::map<std::string, std::string> roles;
            if (const auto& r = member(*in, "roles"); r.is_object())
                for (const auto& [port, role] : r.items())
                    if (role.is_string()) roles[port] = role.get<std::string>();
            const auto out = graph_edit::extract(need_str(*in, "text"), strings_of(*in, "blocks"),
                                                 need_str(*in, "instance"), need_str(*in, "ref"), roles,
                                                 str_or(*in, "description"), subgraph);
            return edit_answer(Json{{"text", out.graph}, {"subgraph", out.subgraph}});
        }
        std::string text;
        if (!read_text(file, text)) return edit_failed("graph extract", "cannot read " + file);
        std::string graphs;
        if (under_graphs(fs::absolute(file), graphs, "graph", "fw graph extract").empty()) return 1;
        const std::string ref = "subgraphs/" + name + kSubgraph;
        const fs::path to = fs::path(graphs) / ref;
        if (fs::exists(to)) return edit_failed("graph extract", to.string() + " is there already");
        const auto out = graph_edit::extract(text, blocks, name, ref, port_roles(text, blocks), description, subgraph);
        if (const auto why = write_texts({{to, out.subgraph}, {file, out.graph}}); !why.empty())
            return edit_failed("graph extract", why);
        std::printf("wrote %s\n%s: changed\n", to.string().c_str(), file.c_str());
        return 0;
    } catch (const std::exception& e) {
        if (json) return edit_answer(Json{{"error", e.what()}});
        return edit_failed("graph extract", e.what());
    }
}

}  // namespace

int graph(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "";
    if (sub != "new" && sub != "edit" && sub != "extract" && sub != "operations")
        return bad_usage("graph", argc > 0 ? "there is no '" + sub + "'" : "new, edit, extract or operations?");
    const std::string command = "graph " + sub;
    std::string file, ops, name, description, distro;
    std::vector<std::string> args, blocks;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool value = i + 1 < argc;
        if (a == "--json" && sub != "new") json = true;
        else if (a == "--ops" && sub == "edit" && value) ops = argv[++i];
        else if (a == "--blocks" && sub == "extract" && value) blocks = split(argv[++i], ',');
        else if (a == "--name" && sub == "extract" && value) name = argv[++i];
        else if (a == "--description" && sub == "extract" && value) description = argv[++i];
        else if (a == "--ros-distro" && sub == "new" && value) distro = argv[++i];
        else if (a.empty() || a[0] == '-' || sub == "operations") return bad_argument(command, a);
        else if (file.empty()) file = a;
        else if (sub == "edit") args.push_back(a);
        else return bad_argument(command, a);
    }
    if (sub == "operations") {
        std::fputs(operation_list(graph_edit::operations(), json).c_str(), stdout);
        return 0;
    }
    if (file.empty()) return bad_usage(command, "name the graph file");
    if (sub == "new") {
        if (!ends_with(file, ".graph.yaml")) return bad_usage(command, "a graph's file is named <name>.graph.yaml");
        if (distro.empty()) {
            const char* env = std::getenv("ROS_DISTRO");
            distro = env ? env : "";
        }
        if (distro.empty()) return bad_usage(command, "ROS_DISTRO is not set: give --ros-distro");
        return new_file(command, file, graph_edit::empty_graph(distro));
    }
    if (sub == "extract") {
        if (!json && (blocks.empty() || name.empty())) return bad_usage(command, "--blocks and --name are needed");
        return extract(file, blocks, name, description, json);
    }
    if (json ? !args.empty() || !ops.empty() : args.empty() == ops.empty())
        return bad_usage(command,
                         json ? "--json takes the operations on stdin" : "one operation, or --ops with a list");
    const bool subgraph = ends_with(file, kSubgraph);
    return edit_file("graph", file, args, ops, json, graph_edit::operations(),
                     [&](const std::string& t, const Json& o) { return graph_edit::edit(t, o, subgraph); });
}
}  // namespace fw_cli
