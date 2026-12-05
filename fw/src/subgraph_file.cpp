#include "fw/subgraph_file.hpp"

#include <filesystem>

#include "fw/package_index.hpp"

namespace fw {

namespace fs = std::filesystem;

namespace {
const std::string kExt = ".subgraph.yaml";

bool ends_with_ext(const std::string& p) {
    return p.size() > kExt.size() && p.compare(p.size() - kExt.size(), kExt.size(), kExt) == 0;
}
}  // namespace

std::string subgraph_path_problem(const std::string& ref) {
    if (ref.rfind("pkg://", 0) == 0) {
        const std::string rest = ref.substr(6);
        const auto slash = rest.find('/');
        if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size() || rest.find("..") != std::string::npos ||
            rest.find('\\') != std::string::npos)
            return "a pkg:// sub-graph has the form pkg://<package>/<rel>.subgraph.yaml, without ..";
        if (!ends_with_ext(ref)) return "a sub-graph file's name ends with .subgraph.yaml";
        return {};
    }
    if (ref.empty() || ref.front() == '/' || ref.find("..") != std::string::npos || ref.find('\\') != std::string::npos ||
        ref.find("://") != std::string::npos)
        return "a sub-graph file is named relative to the project's graphs/ folder (subgraphs/drive.subgraph.yaml) or "
               "pkg://<package>/<rel>.subgraph.yaml, without .. or a leading /";
    if (!ends_with_ext(ref)) return "a sub-graph file's name ends with .subgraph.yaml";
    return {};
}

std::optional<std::string> resolve_subgraph_path(const std::string& ref, const std::string& graphs_dir,
                                                 const std::string& including_dir, std::optional<PackageIndex>& index,
                                                 std::string& error) {
    std::error_code ec;
    if (ref.rfind("pkg://", 0) == 0) {
        if (!index) index = read_package_index();
        return resolve_pkg_uri(*index, ref, "subgraphs", error);
    }
    std::vector<fs::path> tried;
    if (!including_dir.empty()) tried.push_back(fs::path(including_dir) / ref);
    if (!graphs_dir.empty()) {
        tried.push_back(fs::path(graphs_dir) / ref);
        tried.push_back(fs::path(graphs_dir) / "subgraphs" / ref);
        // An installed package: share/<pkg>/graphs/<root graph> places share/<pkg>/subgraphs/<rel>
        const std::string sub = "subgraphs/";
        const std::string rel = ref.rfind(sub, 0) == 0 ? ref.substr(sub.size()) : ref;
        tried.push_back(fs::path(graphs_dir).parent_path() / "subgraphs" / rel);
    }
    for (const auto& p : tried)
        if (fs::is_regular_file(p, ec)) return p.lexically_normal().string();
    error = "no sub-graph file '" + ref + "' (looked in";
    for (std::size_t i = 0; i < tried.size(); ++i) error += (i ? ", " : " ") + tried[i].lexically_normal().string();
    error += ")";
    return std::nullopt;
}

}  // namespace fw
