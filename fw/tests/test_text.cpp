// The small text helpers the libraries and the tools share: strings, line ends, JSON strings, package.xml, file stamps,
// writing files
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../src/file_stamp.hpp"
#include "../src/package_xml.hpp"
#include "../src/text.hpp"
#include "../src/write_text.hpp"
#include "box_test.hpp"
#include "check.hpp"
#include "fw/package_deps.hpp"

using namespace fw::internal;
using Strings = std::vector<std::string>;

TEST_CASE(strings) {
    CHECK(trim("") == "" && trim(" \t\r\n") == "" && trim("  a b\r\n") == "a b");
    CHECK(split("", ',') == Strings{""} && split("a,,b", ',') == (Strings{"a", "", "b"}) &&
          split(",", ',') == (Strings{"", ""}));
    CHECK(joined({}, ", ") == "" && joined({"a"}, ", ") == "a" && joined({"a", "", "b"}, "/") == "a//b");
    CHECK(starts_with("abc", "ab") && !starts_with("a", "ab") && ends_with("abc", "bc") && !ends_with("c", "bc") &&
          starts_with("", "") && ends_with("", ""));
    for (const char* ok : {"a", "A_1", "left__arm"}) CHECK(plain_name(ok));
    for (const char* bad : {"", "1a", "_a", "a-b", "a b", "a.b", "é", "a/"}) CHECK(!plain_name(bad));
}

TEST_CASE(a_folder_is_one_text) {
    for (const char* same : {"/a/demo", "/a/demo/", "/a/demo/.", "/a/demo/./", "/a/demo/graphs/..", "/a/./demo//"})
        CHECK(folder_path(same) == "/a/demo" && folder_path(same).string() == "/a/demo");
    CHECK(folder_path("/").string() == "/" && folder_path("/a/..").string() == "/");
    CHECK(folder_path(".") == std::filesystem::current_path() && folder_path("x/") == folder_path("x"));
}

TEST_CASE(line_ends) {
    CHECK(!windows_line_ends("") && !windows_line_ends("a") && !windows_line_ends("a\n") && !windows_line_ends("\n"));
    CHECK(windows_line_ends("a\r\n") && windows_line_ends("\r\nb") && !windows_line_ends("a\r\nb\n"));
    CHECK(with_windows_line_ends("a\nb\r\n\n") == "a\r\nb\r\n\r\n" && with_windows_line_ends("a") == "a");
}

TEST_CASE(json_strings) {
    CHECK(json_string("") == "\"\"" && json_string("a\"b\\c\n\t\r") == R"("a\"b\\c\n\t\r")");
    CHECK(json_string(std::string_view("\x01\x1f\0", 3)) == R"("\u0001\u001f\u0000")");
    CHECK(json_string("機器人 é") == "\"機器人 é\"");  // UTF-8 as it is
    CHECK(strings_json({}) == "[]" && strings_json({"a", "\""}) == R"(["a","\""])");
}

TEST_CASE(prefixes) {
    const char* before = std::getenv("AMENT_PREFIX_PATH");
    const std::string kept = before ? before : "";
    ::setenv("AMENT_PREFIX_PATH", "/a::/b c:", 1);
    CHECK(ament_prefixes() == (Strings{"/a", "/b c"}));
    ::unsetenv("AMENT_PREFIX_PATH");
    CHECK(ament_prefixes().empty());
    if (before) ::setenv("AMENT_PREFIX_PATH", kept.c_str(), 1);
}

TEST_CASE(package_xml_as_people_write_it) {
    const fwtest::TempFolder dir("text_test");
    CHECK(package_xml(dir.root, "name").empty());  // no file
    dir.write("package.xml", R"(<?xml version="1.0"?>
<!-- <name>old_name</name> copied from <version>0.0.1</version> -->
<package format="3">
  <name>
    my_robot
  </name>
  <version compatibility="1.0.0">1.2.3</version>
  <maintainer email="a@b.c">A &amp; B</maintainer>
  <depend>sensor_msgs</depend><depend condition="$ROS_VERSION == 2">nav_msgs</depend>
  <!--<depend>not_this</depend>
  <depend>nor_this</depend>-->
  <exec_depend>tf2_ros</exec_depend>
  <run_depend>old_style</run_depend>
  <build_export_depend>eigen</build_export_depend>
  <build_depend>only_to_build</build_depend>
  <depends>not_a_tag_of_ros</depends>
</package>
)");
    CHECK(package_xml(dir.root, "name") == "my_robot" && package_xml(dir.root, "version") == "1.2.3");
    CHECK(package_xml(dir.root, "license").empty());
    const auto xml = fw::read_package_xml(dir.path("package.xml"));
    CHECK(xml && xml->name == "my_robot");
    CHECK(xml && xml->depends == (std::set<std::string>{"eigen", "nav_msgs", "old_style", "sensor_msgs", "tf2_ros"}));
    CHECK(xml_elements("<a>1</a><ab>2</ab><a x='1'>3</a><a>open", "a").size() == 2);
    CHECK(xml_elements("<a>R&amp;D &lt;b&gt; &amp;lt; &nbsp; &</a>", "a")[0].text == "R&D <b> &lt; &nbsp; &");
    CHECK(without_xml_comments("a<!--b-->c<!---->d<!--e") == "acd");
}

TEST_CASE(files_written_whole) {
    namespace fs = std::filesystem;
    const fwtest::TempFolder dir("write_text");
    const auto at = [&](const char* name) { return dir.root / name; };
    const auto now = [&](const char* name) {
        std::string text;
        return read_text(at(name), text) ? text : std::string("<none>");
    };
    const auto names = [&] {
        std::set<std::string> out;
        for (const auto& e : fs::directory_iterator(dir.root)) out.insert(e.path().filename().string());
        return out;
    };
    CHECK(write_text(at("a/b/new.txt"), "one\n").empty() && now("a/b/new.txt") == "one\n");
    // What is there: its permissions stay, and a symbolic link stays one
    CHECK(write_text(at("run.sh"), "old").empty());
    fs::permissions(at("run.sh"), fs::perms::owner_all);
    fs::create_symlink("run.sh", at("link"));
    CHECK(write_text(at("link"), "new").empty() && now("run.sh") == "new" && fs::is_symlink(at("link")) &&
          fs::status(at("run.sh")).permissions() == fs::perms::owner_all);
    CHECK(names() == (std::set<std::string>{"a", "link", "run.sh"}));  // and nothing else is left
    // Several files: one that cannot be written leaves the others as they were
    CHECK(write_text("/dev/full", "x") == "cannot write /dev/full: No space left on device");
    CHECK(write_texts({{at("run.sh"), "newer"}, {at("next"), "x"}, {"/dev/full", "x"}}) ==
          "cannot write /dev/full: No space left on device");
    CHECK(now("run.sh") == "new" && names() == (std::set<std::string>{"a", "link", "run.sh"}));
    CHECK(starts_with(write_text(at("run.sh/x"), "x"), "cannot write ") && now("run.sh") == "new");
    CHECK(write_texts({{at("run.sh"), "newer"}, {at("next"), "x"}}).empty() && now("run.sh") == "newer" &&
          now("next") == "x");
}

TEST_CASE(file_stamps) {
    const fwtest::TempFolder dir("stamp_test");
    const std::string file = dir.path("a.yaml");
    const auto none = file_stamp(file);
    CHECK(!none.exists);
    dir.write("a.yaml", "a: 1\n");
    const auto first = file_stamp(file);
    CHECK(first.exists && first.size == 5 && first == file_stamp(file) && first != none);
    dir.write("a.yaml", "a: 10\n");  // another size
    CHECK(file_stamp(file) != first);
    dir.write("b.yaml", "a: 1\n");  // replaced by a rename, as editors save
    std::filesystem::rename(dir.path("b.yaml"), file);
    CHECK(file_stamp(file) != first);
}

int main() { return fwtest::run_all(); }
