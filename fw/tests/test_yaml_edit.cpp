// Writing values back into YAML text (fw params commit): only the value's text changes; comments and layout stay
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/yaml_edit.hpp"

namespace {

std::string windows(std::string text) {
    for (std::size_t at = 0; (at = text.find('\n', at)) != std::string::npos; at += 2) text.insert(at, "\r");
    return text;
}

// The edited text. Saved by a Windows editor (\r\n, a byte order mark) the same file has the same edit, and keeps both
std::string edit(const std::string& text, const std::vector<fw::YamlEdit>& e,
                 std::vector<std::string>* notes = nullptr) {
    const std::string mark = "\xEF\xBB\xBF";
    const std::string out = fw::edit_yaml(text, e, "f.yaml", notes);
    CHECK(fw::edit_yaml(mark + text, e, "f.yaml") == mark + out);
    if (text.find('\n') == std::string::npos) return out;  // no line end to follow
    CHECK(fw::edit_yaml(windows(text), e, "f.yaml") == windows(out));
    CHECK(fw::edit_yaml(mark + windows(text), e, "f.yaml") == mark + windows(out));
    return out;
}

std::string error_of(const std::string& text, const std::vector<fw::YamlEdit>& e) {
    try {
        edit(text, e);
    } catch (const std::runtime_error& x) { return x.what(); }
    return "(no error)";
}

bool same(const std::string& got, const std::string& want) {
    if (got == want) return true;
    std::printf("  want:\n%s\n  got:\n%s\n", want.c_str(), got.c_str());
    return false;
}

}  // namespace

TEST_CASE(scalars_in_place_keep_comments) {
    const std::string in = "# camera\nfx: 600    # focal length\nname: \"cam left\" # quoted\nflag: true\n";
    CHECK(same(edit(in, {{"/fx", "612.5"}}),
               "# camera\nfx: 612.5    # focal length\nname: \"cam left\" # quoted\nflag: true\n"));
    CHECK(same(edit(in, {{"/name", "\"cam #2\""}}),
               "# camera\nfx: 600    # focal length\nname: \"cam #2\" # quoted\nflag: true\n"));
    CHECK(same(edit(in, {{"/flag", "false"}, {"/fx", "1"}}),
               "# camera\nfx: 1    # focal length\nname: \"cam left\" # quoted\nflag: false\n"));
}

TEST_CASE(nested_maps_and_flow) {
    const std::string in = "lens:\n  k1: 0.1   # radial\n  k2: 0\nother: {a: 1, b: [1, 2]}  # flow\n";
    CHECK(same(edit(in, {{"/lens/k1", "0.25"}}),
               "lens:\n  k1: 0.25   # radial\n  k2: 0\nother: {a: 1, b: [1, 2]}  # flow\n"));
    CHECK(same(edit(in, {{"/other/a", "7"}}),
               "lens:\n  k1: 0.1   # radial\n  k2: 0\nother: {a: 7, b: [1, 2]}  # flow\n"));
    CHECK(same(edit(in, {{"/other/b", "[3, 4, 5]"}}),
               "lens:\n  k1: 0.1   # radial\n  k2: 0\nother: {a: 1, b: [3, 4, 5]}  # flow\n"));
    CHECK(same(edit(in, {{"/other/b/1", "9"}}),
               "lens:\n  k1: 0.1   # radial\n  k2: 0\nother: {a: 1, b: [1, 9]}  # flow\n"));
}

TEST_CASE(block_lists_become_flow) {
    const std::string in = "t:   # translation\n  - 0.1  # x\n  - 0.2\n  - 0.3\nnext: 1\n";
    std::vector<std::string> notes;
    CHECK(same(edit(in, {{"/t", "[1, 2, 3]"}}, &notes), "t: [1, 2, 3]   # translation\nnext: 1\n"));
    CHECK(notes.size() == 1 &&
          notes[0].find("/t: the list is now written on one line; its comments are gone: # x") == 0);
    // compact form (items at the key's indent), one element of a block list
    const std::string compact = "t:\n- 1\n- 2\nnext: 1\n";
    CHECK(same(edit(compact, {{"/t", "[5]"}}), "t: [5]\nnext: 1\n"));
    CHECK(same(edit(compact, {{"/t/1", "8"}}), "t:\n- 1\n- 8\nnext: 1\n"));
}

TEST_CASE(missing_keys_are_added) {
    // top level: after the last content line
    CHECK(same(edit("a: 1\nb: 2   # c\n\n# end\n", {{"/z", "3"}}), "a: 1\nb: 2   # c\nz: 3\n\n# end\n"));
    // in a nested block map, indented as its keys
    CHECK(same(edit("lens:\n  k1: 1\n  # note\nz: 2\n", {{"/lens/k2", "3"}}),
               "lens:\n  k1: 1\n  k2: 3\n  # note\nz: 2\n"));
    // maps on the way are added
    CHECK(same(edit("x: 1\n", {{"/a/b", "1"}}), "x: 1\na:\n  b: 1\n"));
    // in a flow map
    CHECK(same(edit("lens: {k1: 1}\n", {{"/lens/k2", "2"}}), "lens: {k1: 1, k2: 2}\n"));
    CHECK(same(edit("lens: {}\n", {{"/lens/k2", "2"}}), "lens: {k2: 2}\n"));
    // an empty document, an empty value
    CHECK(same(edit("", {{"/k", "5"}}), "k: 5\n"));
    CHECK(same(edit("# nothing yet\n", {{"/k", "5"}}), "# nothing yet\nk: 5\n"));
    CHECK(same(edit("k:\nz: 1\n", {{"/k", "5"}}), "k: 5\nz: 1\n"));
}

TEST_CASE(what_cannot_be_edited_is_refused) {
    CHECK(error_of("s: |\n  text\n", {{"/s", "\"x\""}}) ==
          "f.yaml: /s: a block scalar (| or >) cannot be edited in place");
    CHECK(error_of("m:\n  a: 1\n", {{"/m", "{a: 2}"}}) == "f.yaml: /m is a map: set its keys one by one" ||
          error_of("m:\n  a: 1\n", {{"/m", "{a: 2}"}}) == "f.yaml: /m: /m is a map: set its keys one by one");
    CHECK(error_of("a: 1\n", {{"/b", "[1"}}).find("f.yaml: /b: not a YAML value") == 0);
    CHECK(error_of("l: [1, 2]\n", {{"/l/x", "1"}}).find("its parent is not a map") != std::string::npos);
    CHECK(error_of("a: 1\n", {{"", "1"}}).find("the whole document cannot be set") != std::string::npos);
}

int main() { return fwtest::run_all(); }
