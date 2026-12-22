// fw bt.
//
//   fw bt import <file.xml> <dir> [--force] [--json]
//   fw bt export <tree.yaml> [-o <file.xml>] [--json]
//       BT.CPP XML (BTCPP_format 4) to tree files under <dir> (in the project's graphs/), and a tree file with its
//       SubTrees to one XML document.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- fw bt: BT.CPP XML <-> tree files ----
fw::btxml::Catalog bt_catalog() {
    std::vector<std::string> manifests;
    for (const auto& p : fw::read_package_index().packages) manifests.push_back(p.json);
    return fw::btxml::catalog_from_manifests(manifests);
}

void print_notes(const char* prefix, const std::vector<fw::btxml::Note>& v) {
    for (const auto& n : v) {
        std::string where = n.file;
        if (!where.empty() && n.line > 0) where += ":" + std::to_string(n.line);
        std::fprintf(stderr, "%s%s%s\n", prefix, where.empty() ? "" : (where + ": ").c_str(), n.message.c_str());
    }
}

void print_report(const fw::btxml::Report& r) {
    print_notes("error: ", r.errors);
    print_notes("warning: ", r.warnings);
    print_notes("not carried over: ", r.dropped);
    for (const auto& [tree, keys] : r.candidates)
        std::fprintf(stderr,
                     "note: %s has no inputs: (BT.CPP trees have no interface); keys read and never written, which "
                     "may be its inputs (with mode and queue): %s\n",
                     tree.c_str(), joined(keys, ", ").c_str());
    if (!r.scaffold.empty()) {
        std::fprintf(stderr, "note: BT algorithms to write, e.g. with:\n");
        for (const auto& c : r.scaffold) std::fprintf(stderr, "  %s\n", c.c_str());
    }
}
}  // namespace

// The path of `p` relative to the project's graphs/ folder; empty (and a message) when it is not inside it
std::string under_graphs(const fs::path& p, std::string& graphs, const char* what, const char* tool) {
    std::error_code ec;
    const fs::path abs = fs::absolute(p, ec).lexically_normal();
    const std::string root = project_root_from(abs);
    if (root.empty()) {
        std::fprintf(stderr, "%s: no package.xml above %s; %s is in a project's graphs/ folder\n", tool,
                     abs.string().c_str(), what);
        return {};
    }
    graphs = (fs::path(root) / "graphs").string();
    std::string rel = abs.lexically_relative(fs::path(graphs)).generic_string();
    if (rel.empty() || rel == ".." || rel.rfind("../", 0) == 0) {
        // Installed package layout: share/<pkg>/trees/<rel>.tree.yaml (alongside share/<pkg>/fw_manifest.json)
        if (fs::is_regular_file(fs::path(root) / "fw_manifest.json", ec)) {
            const fs::path installed_trees = fs::path(root) / "trees";
            const std::string trel = abs.lexically_relative(installed_trees).generic_string();
            if (!trel.empty() && trel != ".." && trel.rfind("../", 0) != 0) {
                graphs = installed_trees.string();
                return trel;
            }
        }
        std::fprintf(stderr, "%s: %s is not under %s; %s is in the project's graphs/ folder\n", tool,
                     abs.string().c_str(), graphs.c_str(), what);
        return {};
    }
    return rel;
}

int bt(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "", command = "bt " + sub;
    if (sub == "trace") return fw::rec::bt_trace_command(argc - 1, argv + 1);
    if (sub != "import" && sub != "export")
        return bad_usage("bt",
                         argc > 0 ? "there is no '" + sub + "': import, export or trace" : "import, export or trace?");
    std::vector<std::string> args;
    bool force = false, json = false;
    std::string out;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--force" && sub == "import") force = true;
        else if (a == "--json") json = true;
        else if (a == "-o" && sub == "export" && i + 1 < argc) out = argv[++i];
        else if (!a.empty() && a[0] != '-' && args.size() < (sub == "import" ? 2 : 1)) args.push_back(a);
        else return bad_argument(command, a);
    }
    if (sub == "import") {
        if (args.size() != 2) return bad_usage(command, "name the XML file and the folder for its tree files");
        std::string graphs;
        std::string dir = under_graphs(args[1], graphs, "the folder for the tree files", "fw bt");
        if (dir.empty() && graphs.empty()) return 1;
        if (dir.empty()) {
            std::error_code ec;
            if (fs::absolute(args[1], ec).lexically_normal() != fs::path(graphs).lexically_normal()) return 1;
        }
        if (dir == ".") dir.clear();
        auto r = fw::btxml::import_xml(args[0], dir, bt_catalog());
        const auto written = fw::btxml::write_import(r, graphs, force);
        if (json) std::printf("%s\n", fw::btxml::report_json(r.report, written, nullptr).c_str());
        else {
            print_report(r.report);
            for (const auto& w : written)
                std::printf("fw bt import: wrote %s\n", (fs::path(graphs) / w).string().c_str());
        }
        return r.report.errors.empty() ? 0 : 1;
    }
    if (args.empty()) return bad_usage(command, "name the tree file");
    std::string graphs;
    const std::string tree = under_graphs(args[0], graphs, "a tree file", "fw bt");
    if (tree.empty()) return 1;
    auto r = fw::btxml::export_tree(graphs, tree, bt_catalog());
    std::vector<std::string> written;
    if (r.report.errors.empty() && !out.empty()) {
        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        f << r.xml;
        if (!f.flush()) r.report.errors.push_back({"", 0, "cannot write " + out});
        else written.push_back(out);
    }
    if (json) {
        std::printf("%s\n", fw::btxml::report_json(r.report, written, out.empty() ? &r.xml : nullptr).c_str());
    } else {
        print_report(r.report);
        if (r.report.errors.empty() && out.empty()) std::fputs(r.xml.c_str(), stdout);
        for (const auto& w : written) std::fprintf(stderr, "fw bt export: wrote %s\n", w.c_str());
    }
    return r.report.errors.empty() ? 0 : 1;
}
}  // namespace fw_cli
