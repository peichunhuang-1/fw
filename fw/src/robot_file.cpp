#include "fw/robot_file.hpp"

#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "fw/sim_protocol.hpp"
#include "fw/units.hpp"
#include "number_text.hpp"
#include "yaml_reader.hpp"

namespace fw {

std::string robot_kind_type(const std::string& kind, bool actuator, bool scan) {
    if (actuator) {
        if (kind == "joint_position" || kind == "joint_velocity" || kind == "joint_effort")
            return "sensor_msgs/msg/JointState";
        if (kind == "base_twist") return "geometry_msgs/msg/Twist";
        return {};
    }
    if (kind == "imu") return "sensor_msgs/msg/Imu";
    if (kind == "camera" || kind == "depth") return "sensor_msgs/msg/Image";
    if (kind == "camera_info") return "sensor_msgs/msg/CameraInfo";
    if (kind == "lidar") return scan ? "sensor_msgs/msg/LaserScan" : "sensor_msgs/msg/PointCloud2";
    if (kind == "joint_state") return "sensor_msgs/msg/JointState";
    if (kind == "odometry" || kind == "truth") return "nav_msgs/msg/Odometry";
    if (kind == "gps") return "sensor_msgs/msg/NavSatFix";
    return {};
}

namespace {

class RobotReader : public internal::YamlReader {
public:
    explicit RobotReader(const std::string& path) : YamlReader(path, path) {}

    RobotFileResult run(const std::string& text) {
        RobotFileResult r;
        RobotDescription s;
        YAML::Node root;
        try {
            root = YAML::Load(text);
        } catch (const YAML::ParserException& e) {
            error_at(e.mark, e.msg);
            return finish(std::move(r), std::nullopt);
        }
        if (!root.IsMap()) {
            error(root, "robot.yaml is a YAML mapping (fw_robot, name, model, sensors, actuators, truth)");
            return finish(std::move(r), std::nullopt);
        }
        const std::string oldest = std::to_string(sim_protocol::fw_robot_oldest);
        if (!root["fw_robot"]) {
            error(root, "fw_robot is required (fw_robot: " + oldest + ")");
        } else if (auto v = integer(root["fw_robot"], "fw_robot");
                   v && (*v < sim_protocol::fw_robot_oldest || *v > sim_protocol::fw_robot)) {
            error(root["fw_robot"], "fw_robot " + std::to_string(*v) + " is not supported; this fw reads fw_robot " +
                                        oldest + " to " + std::to_string(sim_protocol::fw_robot));
        }
        if (!root["name"]) {
            error(root, "name is required: the robot's kind, e.g. name: rover");
        } else if (auto n = scalar(root["name"], "name")) {
            s.name = *n;
            if (!is_robot_name(*n))
                error(root["name"], "name '" + *n + "': a robot's name uses only a-z, 0-9 and _ (its folder under " +
                                        sim_protocol::robots_root + " is named so too)");
        }
        if (auto x = root["sensors"]) entries_of(x, "sensors", false, s);
        if (auto x = root["actuators"]) entries_of(x, "actuators", true, s);
        if (auto x = root["hardware"]) hardware_of(x, s);
        if (auto x = root["truth"]) {
            if (!x.IsSequence()) {
                error(x, "truth is a list of links, e.g. [base_link]");
            } else {
                for (const auto& l : x)
                    if (auto link = scalar(l, "truth"))
                        add(l, s, "truth/" + *link,
                            {"truth", robot_kind_type("truth", false), "truth/" + *link, false});
            }
        }
        return finish(std::move(r), std::move(s));
    }

private:
    std::set<std::string> skipped_;  // entries of a kind not known here: their names are taken all the same

    void add(const YAML::Node& at, RobotDescription& s, const std::string& name, RobotDescription::Resource res) {
        if (skipped_.count(name) || !s.resources.emplace(name, std::move(res)).second)
            error(at,
                  "'" + name + "' is named twice; the names of sensors, actuators and truth are unique in the file");
    }

    // hardware:: name -> { value, unit, doc }. A number (or a list of numbers, one unit for it
    // all) names a unit of fw/units.hpp; a bool or a string has none.
    void hardware_of(const YAML::Node& n, RobotDescription& s) {
        static const std::regex name_re("[A-Za-z_][A-Za-z0-9_]*");
        if (!n.IsMap()) {
            error(n, "hardware is a mapping: name -> { value: 0.06, unit: m, doc: \"...\" }");
            return;
        }
        auto number = [](const YAML::Node& v, double& out) {
            if (!v.IsScalar() || v.Tag() == "!") return false;
            const auto x = detail::decimal(v.Scalar());
            if (x) out = *x;
            return x.has_value();
        };
        for (const auto& kv : n) {
            const std::string name = kv.first.Scalar();
            const std::string w = "hardware '" + name + "'";
            const YAML::Node& e = kv.second;
            if (!std::regex_match(name, name_re)) {
                error(kv.first, w + ": a name uses letters, digits and _, and does not start with a digit");
                continue;
            }
            if (!e.IsMap() || !e["value"]) {
                error(e, w + " needs its value, e.g. { value: 0.06, unit: m }");
                continue;
            }
            bool ok = true;
            for (const auto& k : e)
                if (k.first.Scalar() != "value" && k.first.Scalar() != "unit" && k.first.Scalar() != "doc") {
                    error(k.first, w + ": unknown key '" + k.first.Scalar() + "' (value, unit, doc)");
                    ok = false;
                }
            HardwareEntry h;
            const YAML::Node& v = e["value"];
            double d = 0;
            if (v.IsSequence()) {
                h.kind = HardwareEntry::Kind::numbers;
                for (const auto& item : v) {
                    if (!number(item, d)) {
                        error(item, w + ": a list's items are numbers");
                        ok = false;
                        break;
                    }
                    h.numbers.push_back(d);
                }
            } else if (number(v, d)) {
                h.kind = HardwareEntry::Kind::number;
                h.numbers = {d};
            } else if (v.IsScalar() && v.Tag() != "!" && (v.Scalar() == "true" || v.Scalar() == "false")) {
                h.kind = HardwareEntry::Kind::boolean;
                h.boolean = v.Scalar() == "true";
            } else if (v.IsScalar()) {
                h.kind = HardwareEntry::Kind::string;
                h.string = v.Scalar();
            } else {
                error(v, w + ": a value is a number, a list of numbers, true / false or a string");
                ok = false;
            }
            const bool numeric = h.kind == HardwareEntry::Kind::number || h.kind == HardwareEntry::Kind::numbers;
            if (e["unit"]) {
                if (auto u = scalar(e["unit"], w + " unit")) {
                    if (!numeric) {
                        error(e["unit"], w + ": a " +
                                             std::string(h.kind == HardwareEntry::Kind::boolean ? "bool" : "string") +
                                             " has no unit");
                        ok = false;
                    } else if (!find_unit(*u)) {
                        error(e["unit"], w + ": unknown unit '" + *u + "' (" + unit_names() + ")");
                        ok = false;
                    } else {
                        h.unit = *u;
                    }
                }
            } else if (numeric && ok) {
                error(e, w + ": a number names its unit, e.g. unit: m (" + unit_names() + ")");
                ok = false;
            }
            if (e["doc"])
                if (auto t = scalar(e["doc"], w + " doc")) h.doc = *t;
            if (ok) s.hardware.emplace(name, std::move(h));
        }
    }

    void entries_of(const YAML::Node& n, const std::string& what, bool actuator, RobotDescription& s) {
        if (!n.IsMap()) {
            error(n, what + " is a mapping: name -> { kind: ... }");
            return;
        }
        for (const auto& kv : n) {
            const std::string name = kv.first.Scalar();
            const std::string w = what + " '" + name + "'";
            const YAML::Node& e = kv.second;
            if (!is_robot_name(name)) {  // the same rule as the robot's names (sim-protocol.md)
                error(kv.first, w + ": a name uses only a-z, 0-9 and _");
                continue;
            }
            if (!e.IsMap() || !e["kind"]) {
                error(e, w + " needs a kind, e.g. { kind: " + std::string(actuator ? "joint_velocity" : "imu") + " }");
                continue;
            }
            auto kind = scalar(e["kind"], w + " kind");
            if (!kind) continue;
            std::string type;
            if (*kind == "custom") {
                if (!e["type"]) {
                    error(e, w + ": a custom " + (actuator ? "actuator" : "sensor") +
                                 " names its message type (type: pkg/msg/Name)");
                    continue;
                }
                if (auto t = scalar(e["type"], w + " type")) type = *t;
                if (type.find("/msg/") == std::string::npos) {
                    error(e["type"], w + " type is a message type pkg/msg/Name, not '" + type + "'");
                    continue;
                }
            } else {
                bool scan = false;
                if (e["scan"]) scan = boolean(e["scan"], w + " scan").value_or(false);
                type = robot_kind_type(*kind, actuator, scan);
                if (type.empty()) {
                    // A robot written for a newer fw still drives what this one knows (sim-protocol.md, fw_robot 2)
                    warning(e["kind"],
                            w + " is skipped: this fw does not know the " + (actuator ? "actuator" : "sensor") +
                                " kind '" + *kind + "' (" +
                                (actuator ? "joint_position, joint_velocity, joint_effort, base_twist or custom"
                                          : "imu, camera, depth, lidar, joint_state, odometry, gps or custom") +
                                ")");
                    if (s.resources.count(name) || !skipped_.insert(name).second)
                        error(kv.first, "'" + name +
                                            "' is named twice; the names of sensors, actuators and truth are "
                                            "unique in the file");
                    continue;
                }
            }
            add(kv.first, s, name, {*kind, type, actuator ? name + "/cmd" : name, actuator});
            if (!actuator && (*kind == "camera" || *kind == "depth"))
                add(kv.first, s, name + "/camera_info",
                    {"camera_info", robot_kind_type("camera_info", false), name + "/camera_info", false});
        }
    }

    RobotFileResult finish(RobotFileResult r, std::optional<RobotDescription> s) {
        r.errors = std::move(errors_);
        r.diagnostics = std::move(diagnostics_);
        if (r.errors.empty()) r.robot = std::move(s);
        return r;
    }
};

}  // namespace

bool is_robot_name(const std::string& name) {
    static const std::regex re("[a-z0-9_]+");
    return std::regex_match(name, re);
}

RobotFileResult parse_robot_text(const std::string& text, const std::string& path) {
    return RobotReader(path).run(text);
}

RobotFileResult parse_robot_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        RobotFileResult r;
        r.errors.push_back(path + ": cannot read the robot description");
        Diagnostic d;
        d.message = r.errors.back();
        d.file = path;
        r.diagnostics.push_back(std::move(d));
        return r;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    return parse_robot_text(ss.str(), path);
}

}  // namespace fw
