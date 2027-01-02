// The keys the readers of graph and tree files know (src/file_keys.hpp) are those of fixtures/graph_keys.yaml and
// fixtures/tree_keys.yaml, which say of each how fw writes it: a key that is added has to say that too.
//
// usage: test_file_keys <fw's source folder>

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <iterator>
#include <set>
#include <string>

#include "../src/file_keys.hpp"
#include "check.hpp"

namespace {

std::string fixtures;

void same(const fw::internal::FileKeys& readers, const std::string& name) {
    std::set<std::string> known, said;  // <place>: <key>
    for (const auto& [place, keys] : readers)
        for (const auto& key : keys) known.insert(place + ": " + key);
    for (const auto& place : YAML::LoadFile(fixtures + name))
        for (const auto& key : place.second["keys"]) said.insert(place.first.Scalar() + ": " + key.first.Scalar());
    std::set<std::string> differ;
    std::set_symmetric_difference(known.begin(), known.end(), said.begin(), said.end(),
                                  std::inserter(differ, differ.end()));
    for (const auto& key : differ)
        std::printf("  %s %s %s\n", key.c_str(), known.count(key) ? "is not in" : "is only in", name.c_str());
    CHECK(differ.empty());
}

TEST_CASE(graph_files) { same(fw::internal::graph_file_keys(), "graph_keys.yaml"); }
TEST_CASE(tree_files) { same(fw::internal::tree_file_keys(), "tree_keys.yaml"); }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_file_keys <fw's source folder>\n");
        return 2;
    }
    fixtures = std::string(argv[1]) + "/tests/fixtures/";
    return fwtest::run_all();
}
