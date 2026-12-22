// Every reader of a file a person or another program writes, given that file with damage: it answers with what the
// file says or with an error at a place in it, and never throws, crashes or takes long.
//
// usage: test_damaged_files <fw's source folder> [rounds] [seed]
// The damage comes from the seed: a failure names the round, and the same seed gives it again.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "../src/bt_xml.hpp"
#include "../src/rec.hpp"
#include "box_test.hpp"
#include "check.hpp"
#include "fw/graph_file.hpp"
#include "fw/param_file.hpp"
#include "fw/robot_file.hpp"
#include "fw/tree_file.hpp"
#include "fw/yaml_edit.hpp"

namespace fs = std::filesystem;

namespace {

fs::path source;
int rounds = 300;
std::uint64_t seed = 1;

struct Damage {
    std::mt19937_64 rng;

    explicit Damage(std::uint64_t s) : rng(s) {}
    std::size_t below(std::size_t n) { return n ? static_cast<std::size_t>(rng() % n) : 0; }

    // What people and broken writers leave in a file: signs of YAML and XML, odd values, bytes that are no UTF-8
    std::string bit() {
        static const std::vector<std::string> bits = {"{",         "}",
                                                      "[",         "]",
                                                      ":",         ": ",
                                                      ",",         "#",
                                                      "&a ",       "*a",
                                                      "!",         "|",
                                                      ">",         "'",
                                                      "\"",        "%",
                                                      "@",         "`",
                                                      "- ",        "?",
                                                      "---\n",     "\t",
                                                      "\r",        "\n",
                                                      "  ",        "null",
                                                      "~",         "{}",
                                                      "[]",        "true",
                                                      "0",         "-1",
                                                      "1e999",     ".nan",
                                                      "0x10",      "1_000",
                                                      "->",        ".",
                                                      "/",         "..",
                                                      "é",         "\xff",
                                                      "\xe4",      "\xEF\xBB\xBF",
                                                      "a: b: c",   "<",
                                                      "</",        "/>",
                                                      "<!--",      "]]>",
                                                      "&amp;",     "&#0;",
                                                      "<a>",       "99999999999999999999",
                                                      "10ms",      "-5ms",
                                                      "config://", "pkg://x/",
                                                      "robot://"};
        if (below(40) == 0) return std::string(1, '\0');
        return bits[below(bits.size())];
    }

    std::string damaged(std::string text) {
        for (std::size_t n = 1 + below(3); n > 0; --n) {
            const std::size_t at = below(text.size() + 1);
            const std::size_t line = text.rfind('\n', at ? at - 1 : 0) == std::string::npos
                                         ? 0
                                         : text.rfind('\n', at ? at - 1 : 0) + 1;
            const std::size_t end = std::min(text.find('\n', at), text.size());
            switch (below(9)) {
                case 0: text.insert(at, bit()); break;
                case 1: text.erase(at, 1 + below(8)); break;
                case 2: text.erase(at); break;                                           // cut off
                case 3: text.erase(line, end - line); break;                             // a line gone
                case 4: text.insert(line, text.substr(line, end - line) + "\n"); break;  // twice
                case 5: text.insert(line, std::string(1 + below(5), ' ')); break;
                case 6: {  // a value replaced
                    const auto colon = text.find(": ", at);
                    if (colon != std::string::npos)
                        text.replace(colon + 2,
                                     std::min(text.find_first_of("\n,}]", colon + 2), text.size()) - colon - 2, bit());
                    break;
                }
                case 7: {  // a part moved
                    const std::string part = text.substr(at, 1 + below(60));
                    text.erase(at, part.size());
                    text.insert(below(text.size() + 1), part);
                    break;
                }
                default:
                    if (!text.empty()) text[below(text.size())] = static_cast<char>(rng());
            }
        }
        return text;
    }
};

std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

std::vector<fs::path> files(const fs::path& folder, const std::string& suffix) {
    std::vector<fs::path> out;
    for (const auto& e : fs::recursive_directory_iterator(folder)) {
        const std::string name = e.path().filename().string();
        if (e.is_regular_file() && name.size() >= suffix.size() &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
            out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    CHECK(!out.empty());
    return out;
}

// Each file, damaged rounds times. The reader returns what is wrong with its answer, empty when nothing is
void each_damaged(const char* what, const std::vector<std::string>& texts,
                  const std::function<std::string(const std::string&, Damage&)>& reader) {
    int answered = 0;
    for (std::size_t t = 0; t < texts.size(); ++t) {
        for (int round = 0; round < rounds; ++round) {
            Damage damage(seed * 1000003 + t * 100003 + static_cast<std::uint64_t>(round));
            const std::string text = round == 0 ? texts[t] : damage.damaged(texts[t]);
            const auto start = std::chrono::steady_clock::now();
            std::string wrong;
            try {
                wrong = reader(text, damage);
            } catch (const std::exception& e) { wrong = std::string("threw ") + e.what(); }
            const auto took = std::chrono::steady_clock::now() - start;
            if (wrong.empty() && took > std::chrono::seconds(5)) wrong = "took more than 5 s";
            ++answered;
            if (wrong.empty()) continue;
            CHECK(!"a damaged file is not answered as it should be");
            std::printf("    %s %zu, round %d, seed %llu: %s\n----\n%s\n----\n", what, t, round,
                        static_cast<unsigned long long>(seed), wrong.c_str(), text.c_str());
            if (fwtest::failures() > 5) return;
        }
    }
    std::printf("  %s: %d answers\n", what, answered);
}

std::vector<std::string> texts_of(const std::vector<fs::path>& paths) {
    std::vector<std::string> out;
    for (const auto& p : paths) out.push_back(read(p));
    return out;
}

// A result is there exactly when there is no error, and each error is at a line of the file or at none
template <class Result>
std::string sound(bool has_result, const Result& r, const std::string& text) {
    if (has_result != r.errors.empty())
        return has_result ? "a result besides errors: " + r.errors[0] : "no result and no error";
    const auto lines = static_cast<int>(std::count(text.begin(), text.end(), '\n')) + 2;
    for (const auto& d : r.diagnostics) {
        if (d.message.empty()) return "a diagnostic without a message";
        if (d.file.empty() && (d.line < 0 || d.line > lines)) return "at line " + std::to_string(d.line);
    }
    return {};
}

// The ekf_nav project of the tests' fixtures: graphs, sub-graphs' and trees' files are where a graph looks for them
struct Project : fwtest::TempFolder {
    Project() : TempFolder("damaged") {
        fs::copy(source / "tests/fixtures/ekf_nav", root / "ekf_nav", fs::copy_options::recursive);
        fs::create_directories(nav() / "robots");
        fs::copy(source / "tests/fixtures/rules/rover", nav() / "robots/rover", fs::copy_options::recursive);
    }
    fs::path nav() const { return root / "ekf_nav"; }
    std::string graphs() const { return (nav() / "graphs").string(); }
};

}  // namespace

TEST_CASE(graphs) {
    const Project p;
    each_damaged("graph", texts_of(files(p.nav(), ".graph.yaml")), [&](const std::string& text, Damage&) {
        const auto r = fw::parse_graph_text(text, p.graphs() + "/damaged.graph.yaml");
        return sound(r.graph.has_value(), r, text);
    });
}

TEST_CASE(trees) {
    const Project p;
    each_damaged("tree", texts_of(files(p.nav(), ".tree.yaml")), [&](const std::string& text, Damage&) {
        const auto r = fw::parse_tree_text(text, p.graphs(), "trees/damaged.tree.yaml");
        return sound(r.tree != nullptr, r, text);
    });
}

TEST_CASE(robots) {
    const Project p;
    each_damaged("robot", texts_of(files(p.nav(), "robot.yaml")), [&](const std::string& text, Damage&) {
        const auto r = fw::parse_robot_text(text, "robot.yaml");
        return sound(r.robot.has_value(), r, text);
    });
}

// A config file: refused, or read; what is read is written as text that reads the same, and a value set in it is there
TEST_CASE(configs) {
    const Project p;
    each_damaged("config", texts_of(files(p.nav() / "config", ".yaml")), [&](const std::string& text, Damage& damage) {
        fw::ParamNode n;
        try {
            n = fw::parse_param_yaml(text, "damaged.yaml");
        } catch (const std::runtime_error& e) {
            return std::string(e.what()).rfind("damaged.yaml:", 0) == 0 ? std::string()
                                                                        : std::string("no place: ") + e.what();
        }
        if (fw::param_canonical(fw::parse_param_yaml(fw::param_flow(n), "flow")) != fw::param_canonical(n))
            return "written and read again it is another value: " + fw::param_flow(n);
        if (n.kind != fw::ParamNode::Kind::map || n.keys.empty()) return std::string();
        const std::string name = n.keys[damage.below(n.keys.size())].name, key = "/" + name;
        const auto times = std::count_if(n.keys.begin(), n.keys.end(), [&](const auto& k) { return k.name == name; });
        if (times != 1 || name.find_first_of("/~") != std::string::npos) return std::string();
        std::string edited;
        try {
            edited = fw::edit_yaml(text, {{key, "[1, two]"}}, "damaged.yaml");
        } catch (const std::runtime_error&) { return std::string(); }  // said, and nothing written
        std::string error;
        const auto again = fw::parse_param_yaml(edited, "edited");
        const auto* at = fw::param_pointer(again, key, error);
        return at && fw::param_flow(*at) == "[1, two]" ? std::string()
                                                       : "the value set at " + key + " is not there: " + edited;
    });
}

// BT.CPP's XML: refused with a reason, or its trees are ones fw reads
TEST_CASE(behavior_tree_xml) {
    const Project p;
    fs::create_directories(p.root / "xml");
    each_damaged("xml", texts_of(files(source / "tests/bt_cpp_examples", ".xml")),
                 [&](const std::string& text, Damage&) {
                     p.write("xml/damaged.xml", text);
                     const auto r = fw::btxml::import_xml(p.path("xml/damaged.xml"), "trees/imported", {});
                     if (!r.report.errors.empty())
                         return r.files.empty() ? std::string() : std::string("trees besides errors");
                     // A SubTree of another XML: the user imports that one too
                     const auto& told = r.report.warnings;
                     const bool elsewhere = std::any_of(told.begin(), told.end(), [](const auto& w) {
                         return w.message.find("is not in this XML") != std::string::npos;
                     });
                     std::string wrong;
                     fw::TreeTexts texts;
                     for (const auto& [file, tree] : r.files) texts[file] = tree;
                     for (const auto& [file, tree] : r.files)
                         for (const auto& e : fw::parse_tree_file(p.graphs(), file, texts).errors)
                             if (!elsewhere || e.find(": cannot read ") == std::string::npos)
                                 wrong += e + "\n" + tree + "\n";
                     return wrong;
                 });
}

// A recording cut off anywhere or with wrong bytes: said, or read as far as it goes; recovered, it is whole
TEST_CASE(recordings) {
    const Project p;
    const int all = rounds;
    rounds = std::max(20, rounds / 3);
    each_damaged("recording", texts_of(files(source / "viewer/test/fixtures", ".mcap")),
                 [&](const std::string& bytes, Damage&) {
                     const std::string file = p.path("rec/box-0123abcd.mcap");
                     p.write("rec/box-0123abcd.mcap", bytes);
                     const auto info = fw::rec::read_file(file, true);
                     std::string error;
                     const auto trees = fw::rec::trace_at(file, "", std::nullopt, &error);
                     if (trees.empty() && error.empty()) return std::string("no trace and no reason");
                     fs::rename(file, file + ".partial");
                     const auto r = fw::rec::recover(file + ".partial");
                     std::string wrong;
                     if (r.error.empty()) {
                         const auto again = fw::rec::read_file(r.out, true);
                         if (!again.error.empty() || again.messages != r.messages)
                             wrong = "recovered, it is not whole: " + again.error;
                     }
                     fs::remove_all(p.root / "rec");
                     return wrong;
                 });
    rounds = all;
}

// Nested deeper than any reader's own stack would hold
TEST_CASE(deep_nesting) {
    const Project p;
    const auto repeat = [](const std::string& s, int n) {
        std::string out;
        for (int i = 0; i < n; ++i) out += s;
        return out;
    };
    std::string steps;  // block style, one deeper each line
    for (int i = 0; i < 2000; ++i) steps += std::string(static_cast<std::size_t>(i), ' ') + "a:\n";
    for (const std::string& text :
         {repeat("[", 100000), repeat("{a: ", 100000), repeat("[", 5000) + repeat("]", 5000), steps}) {
        const auto g = fw::parse_graph_text(text, p.graphs() + "/deep.graph.yaml");
        const auto t = fw::parse_tree_text(text, p.graphs(), "trees/deep.tree.yaml");
        CHECK(!g.graph && !g.errors.empty() && !t.tree && !t.errors.empty());
        CHECK(!fw::parse_robot_text(text, "robot.yaml").robot);
        try {
            fw::parse_param_yaml(text, "deep.yaml");
        } catch (const std::runtime_error&) {}
    }
    // A tree of 3000 levels, each legal
    std::string tree = "fw_tree: 1\nroot:\n";
    std::string at = "  ";
    for (int i = 0; i < 3000; ++i) {
        tree += at + "Inverter:\n";
        at += "  ";
    }
    fw::parse_tree_text(tree + at + "AlwaysSuccess: {}\n", p.graphs(), "trees/deep.tree.yaml");
    p.write("deep.xml", "<root BTCPP_format=\"4\"><BehaviorTree ID=\"A\">" + repeat("<Inverter>", 20000));
    CHECK(!fw::btxml::import_xml(p.path("deep.xml"), "", {}).report.errors.empty());
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_damaged_files <fw's source folder> [rounds] [seed]\n");
        return 2;
    }
    source = argv[1];
    if (argc > 2) rounds = std::atoi(argv[2]);
    if (argc > 3) seed = std::strtoull(argv[3], nullptr, 10);
    return fwtest::run_all();
}
