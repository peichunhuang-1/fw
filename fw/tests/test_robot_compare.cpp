// Two descriptions of a robot are the same when they are the same data: what counts and what does not, where a
// difference is, and the model file beside robot.yaml.
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include "../src/robot_compare.hpp"
#include "../src/sha256.hpp"
#include "check.hpp"

namespace fs = std::filesystem;
using fw::internal::differences_text;
using fw::internal::read_robot_content;
using fw::internal::robot_differences;
using fw::internal::RobotContent;

namespace {

const std::string kRover = R"(fw_robot: 1
name: rover
sensors:
  imu:    { kind: imu, frame: imu_link, rate: 200 }
  joints: { kind: joint_state, joints: [fl, fr] }
hardware:
  wheel_radius: { value: 60, unit: mm, doc: "to the tread" }
truth: [base_link]
)";

// Where the two differ: "path: ours | theirs", one a line
std::string differ(const std::string& ours, const std::string& theirs) {
    std::string why, out;
    for (const auto& d : robot_differences({ours, {}, ""}, {theirs, {}, ""}, why))
        out += d.path + ": " + d.ours + " | " + d.theirs + "\n";
    return why.empty() ? out : "why: " + why;
}

std::string with(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    CHECK(at != std::string::npos);
    return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

struct Folder {
    fs::path dir = fs::temp_directory_path() / ("fw_robot_compare_" + std::to_string(::getpid()));
    Folder() { fs::remove_all(dir); }
    ~Folder() { fs::remove_all(dir); }
    void write(const std::string& rel, const std::string& text) {
        fs::create_directories((dir / rel).parent_path());
        std::ofstream(dir / rel) << text;
    }
};

}  // namespace

TEST_CASE(comments_layout_and_the_order_of_keys_do_not_count) {
    CHECK(differ(kRover, kRover).empty());
    CHECK(differ(kRover, R"(# the same robot
truth:
  - base_link
hardware: {wheel_radius: {doc: 'to the tread', value: 6e1, unit: "mm"}}   # in millimetres
sensors:
    joints:
        joints:
            - fl
            - fr
        kind: joint_state
    imu:
        rate: 200.0
        frame: imu_link
        kind: imu
name: rover
fw_robot: 1
)")
              .empty());
}

TEST_CASE(a_value_a_level_and_the_order_of_a_list_count) {
    CHECK(differ(kRover, with(kRover, "rate: 200", "rate: 50")) == "sensors.imu.rate: 200 | 50\n");
    CHECK(differ(kRover, with(kRover, "[fl, fr]", "[fr, fl]")) == "sensors.joints.joints: [fl, fr] | [fr, fl]\n");
    CHECK(differ(kRover, with(kRover, "[fl, fr]", "[fl, fr, rl]")) ==
          "sensors.joints.joints: [fl, fr] | [fl, fr, rl]\n");
    // rate a level up: no longer the imu's
    CHECK(
        differ("sensors:\n  imu:\n    kind: imu\n    rate: 200\n", "sensors:\n  imu:\n    kind: imu\n  rate: 200\n") ==
        "sensors.imu.rate: 200 | \nsensors.rate:  | 200\n");
    CHECK(differ(kRover, with(kRover, ", doc: \"to the tread\"", "")) ==
          "hardware.wheel_radius.doc: to the tread | \n");
    // A whole entry, and a mapping where the other has a word
    CHECK(differ(with(kRover, "  imu:    { kind: imu, frame: imu_link, rate: 200 }\n", ""), kRover) ==
          "sensors.imu:  | {kind: imu, frame: imu_link, rate: 200}\n");
    CHECK(differ("noise: 0.1\n", "noise: { white: 0.1 }\n") == "noise: 0.1 | {white: 0.1}\n");
}

TEST_CASE(keys_fw_does_not_know_count_as_the_others) {
    CHECK(differ("name: r\nprim: /World/r\n", "name: r\nprim: /World/s\n") == "prim: /World/r | /World/s\n");
    // Lists of mappings are compared entry by entry
    CHECK(differ("cams: [{ w: 1, h: 2 }, { w: 3, h: 4 }]\n", "cams: [{ w: 1, h: 2 }, { h: 4, w: 5 }]\n") ==
          "cams[1].w: 3 | 5\n");
}

TEST_CASE(a_number_a_word_and_nothing_are_three_things) {
    CHECK(differ("a: 60\n", "a: \"60\"\n") == "a: 60 | \"60\"\n");
    CHECK(differ("a: true\n", "a: 'true'\n") == "a: true | \"true\"\n");
    CHECK(differ("a: true\n", "a: True\n").empty());
    CHECK(differ("a:\n", "a: ~\n").empty());
    CHECK(differ("a:\n", "a: ''\n") == "a: null | \"\"\n");
    CHECK(differ("a:\n", "{}\n") == "a: null | \n");
    CHECK(differ("a: mm\n", "a: 'mm'\n").empty());
    CHECK(differ("a: 0.1\n", "a: 1e-1\n").empty());
}

TEST_CASE(what_is_not_a_robot_file_is_told) {
    CHECK(differ("a: [1\n", kRover).rfind("why: ", 0) == 0);
    CHECK(differ(kRover, "- 1\n").rfind("why: robot.yaml is a YAML mapping", 0) == 0);
}

TEST_CASE(the_model_file_is_part_of_the_robot) {
    Folder f;
    const std::string text = "name: rover\nmodel: urdf/rover.urdf\n";
    std::string why;
    for (const char* side : {"a", "b"}) {
        f.write(std::string(side) + "/robot.yaml", text);
        f.write(std::string(side) + "/urdf/rover.urdf", "<robot name=\"rover\"/>\n");
    }
    auto a = read_robot_content(f.dir / "a", why), b = read_robot_content(f.dir / "b", why);
    CHECK(a && b && a->model == f.dir / "a" / "urdf/rover.urdf");
    if (!a || !b) return;
    CHECK(robot_differences(*a, *b, why).empty() && why.empty());

    // The other side as the world tells it: the text and the file's hash
    const std::string sha = fw::internal::sha256_hex("<robot name=\"rover\"/>\n");
    CHECK(robot_differences(*a, {text, {}, sha}, why).empty());
    const std::string other = fw::internal::sha256_hex("<robot name=\"other\"/>\n");
    auto d = robot_differences(*a, {text, {}, other}, why);
    CHECK(d.size() == 1 && d[0].path == "urdf/rover.urdf" && d[0].ours == "a file of sha256 " + sha.substr(0, 8) &&
          d[0].theirs == "a file of sha256 " + other.substr(0, 8));

    f.write("b/urdf/rover.urdf", "<robot name=\"other\"/>\n");  // as long as the first
    d = robot_differences(*a, *b, why);
    CHECK(d.size() == 1 && d[0].path == "urdf/rover.urdf");

    // Only one side has the file; neither has it
    fs::remove(f.dir / "b/urdf/rover.urdf");
    b = read_robot_content(f.dir / "b", why);
    d = b ? robot_differences(*a, *b, why) : std::vector<fw::internal::RobotDifference>{};
    CHECK(d.size() == 1 && !d[0].ours.empty() && d[0].theirs.empty());
    CHECK(robot_differences({text, {}, ""}, {text, {}, ""}, why).empty());

    // Another name for it is one difference, not two
    d = robot_differences(*a, {with(text, "rover.urdf", "other.urdf"), {}, other}, why);
    CHECK(d.size() == 1 && d[0].path == "model");

    CHECK(!read_robot_content(f.dir / "none", why) && why.find("robot.yaml cannot be read") != std::string::npos);
}

TEST_CASE(the_differences_as_a_sentence) {
    std::string why;
    const auto d = robot_differences({"a: 1\nb: 2\nc: 3\n", {}, ""}, {"a: 9\nc: 4\nd: 5\n", {}, ""}, why);
    CHECK(
        differences_text(d, "the file", "the world") ==
        "a is 1 in the file, 9 in the world; b is only in the file (2); c is 3 in the file, 4 in the world; d is only "
        "in the world (5)");
    CHECK(differences_text(d, "the file", "the world", 1) == "a is 1 in the file, 9 in the world; and 3 more");
    // A long value is cut short, and not inside a letter
    std::string list = "a: [", letters = "x";
    for (int i = 0; i < 60; ++i) letters += "é";
    for (int i = 0; i < 60; ++i) list += std::to_string(i) + ", ";
    const auto longer = robot_differences({list + "1]\nb: " + letters + "\n", {}, ""}, {"a: 1\nb: x\n", {}, ""}, why);
    CHECK(longer.size() == 2 && longer[0].ours.size() == 83 && longer[0].ours.substr(80) == "...");
    CHECK(longer.size() == 2 && longer[1].ours.size() == 82 && longer[1].ours.substr(77) == "é...");
}

int main() { return fwtest::run_all(); }
