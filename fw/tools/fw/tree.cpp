// fw tree: a behavior tree's file changed from a terminal, a script or the editor (tree_edit.hpp).
#include "cli.hpp"
#include "tree_edit.hpp"

namespace fw_cli {
namespace {

// The ports of a node that take a resource: of a block, from the packages' manifests; of a SubTree, the resources: of
// the tree file it runs, under the graphs/ of the project of `file` or in an installed package (pkg://). Each is read
// once, and only when an operation asks; none: it is not there, or cannot be read
tree_edit::ResourcePorts resource_ports(const std::string& file) {
    using Ports = std::vector<std::string>;
    struct Known {
        std::optional<fw::PackageIndex> index;
        std::optional<std::map<std::string, Ports>> blocks;
        std::map<std::string, std::optional<Ports>> trees;
    };
    const auto known = std::make_shared<Known>();
    const auto index = [known]() -> const fw::PackageIndex& {
        if (!known->index) known->index = fw::read_package_index();
        return *known->index;
    };
    return [known, index, file](const std::string& kind, const std::string& tree) -> std::optional<Ports> {
        if (kind != "SubTree") {
            if (!known->blocks) {
                known->blocks.emplace();
                for (const auto& package : index().packages)
                    if (const auto manifest = parse_json(package.json))
                        for (const auto& block : list_of(*manifest, "blocks")) {
                            Ports& ports = (*known->blocks)[str_or(block, "name")];
                            for (const auto& port : list_of(block, "resources")) ports.push_back(str_or(port, "name"));
                        }
            }
            const auto it = known->blocks->find(kind);
            return it == known->blocks->end() ? std::nullopt : std::optional(it->second);
        }
        if (const auto it = known->trees.find(tree); it != known->trees.end()) return it->second;
        auto& out = known->trees[tree];
        std::string path, text, why;
        if (starts_with(tree, "pkg://")) {
            path = fw::resolve_pkg_uri(index(), tree, "trees", why).value_or("");
        } else if (const auto root = project_root_from(fs::absolute(file)); !root.empty() && !tree.empty()) {
            path = (fs::path(root) / "graphs" / tree).string();
        }
        if (path.empty() || !read_text(path, text)) return out;
        try {
            const yaml_text::Doc d(text, yaml_text::File::tree);
            out.emplace();
            if (const auto* resources = yaml_text::value_of(d.root(), "resources"))
                for (const auto& r : resources->pairs) out->push_back(r.name());
        } catch (const EditError&) {  // its own check says what is wrong with it
        }
        return out;
    };
}

}  // namespace

int tree(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "";
    if (sub != "new" && sub != "edit" && sub != "operations")
        return bad_usage("tree", argc > 0 ? "there is no '" + sub + "'" : "new, edit or operations?");
    const std::string command = "tree " + sub;
    std::string file, ops;
    std::vector<std::string> args;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json" && sub != "new") json = true;
        else if (a == "--ops" && sub == "edit" && i + 1 < argc) ops = argv[++i];
        else if (a.empty() || a[0] == '-' || sub == "operations") return bad_argument(command, a);
        else if (file.empty()) file = a;
        else if (sub == "edit") args.push_back(a);
        else return bad_argument(command, a);
    }
    if (sub == "operations") {
        std::fputs(operation_list(tree_edit::operations({}), json).c_str(), stdout);
        return 0;
    }
    if (file.empty()) return bad_usage(command, "name the tree file");
    if (sub == "new") {
        if (!ends_with(file, ".tree.yaml")) return bad_usage(command, "a tree's file is named <name>.tree.yaml");
        return new_file(command, file, tree_edit::empty_tree());
    }
    if (json ? !args.empty() || !ops.empty() : args.empty() == ops.empty())
        return bad_usage(command,
                         json ? "--json takes the operations on stdin" : "one operation, or --ops with a list");
    const auto ports = resource_ports(file);
    return edit_file("tree", file, args, ops, json, tree_edit::operations(ports),
                     [&](const std::string& t, const Json& o) { return tree_edit::edit(t, o, ports); });
}
}  // namespace fw_cli
