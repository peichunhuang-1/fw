#include "fw/robot_file.hpp"

#include <fstream>
#include <regex>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "yaml_reader.hpp"

namespace fw {

std::string robot_kind_type(const std::string& kind, bool actuator, bool scan) {
    if (actuator) {
        if (kind == "joint_position" || kind == "joint_velocity" || kind == "joint_effort") return "sensor_msgs/msg/JointState";
        if (kind == "base_twist") return "geometry_msgs/msg/Twist";
        return {};
    }
    if (kind == "imu") return "sensor_msgs/msg/Imu";
    if (kind == "camera" || kind == "depth") return "sensor_msgs/msg/Image";
    if (kind == "camera_info") return "sensor_msgs/msg/CameraInfo";
    if (kind == "lidar") return scan ? "sensor_msgs/msg/LaserScan" : "sensor_msgs/msg/PointCloud2";
    if (kind == "joint_state") return "sensor_msgs/msg/JointState";
    if (kind == "odometry" || kind == "truth") return "nav_msgs/msg/Odometry";
    return {};
}

namespace {

class RobotReader : public internal::YamlReader {
public:
    explicit RobotReader(const std::string& path) : YamlReader(path, path) {}

    RobotFileResult run(const std::string& text) {
        RobotFileResult r;
        SimSpec s;
        s.robot = path_;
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
        if (!root["fw_robot"]) {
            error(root, "fw_robot is required (fw_robot: 1)");
        } else if (auto v = integer(root["fw_robot"], "fw_robot"); v && *v != 1) {
            error(root["fw_robot"], "fw_robot " + std::to_string(*v) + " is not supported; this fw reads fw_robot 1");
        }
        if (!root["name"]) error(root, "name is required: the robot's kind, e.g. name: rover");
        else if (auto n = scalar(root["name"], "name")) s.robot_name = *n;
        if (auto x = root["sensors"]) entries_of(x, "sensors", false, s);
        if (auto x = root["actuators"]) entries_of(x, "actuators", true, s);
        if (auto x = root["truth"]) {
            if (!x.IsSequence()) {
                error(x, "truth is a list of links, e.g. [base_link]");
            } else {
                for (const auto& l : x)
                    if (auto link = scalar(l, "truth")) add(l, s, "truth/" + *link, {"truth", robot_kind_type("truth", false), "truth/" + *link, false});
            }
        }
        return finish(std::move(r), std::move(s));
    }

private:
    void add(const YAML::Node& at, SimSpec& s, const std::string& name, SimSpec::Resource res) {
        if (!s.resources.emplace(name, std::move(res)).second)
            error(at, "'" + name + "' is named twice; the names of sensors, actuators and truth are unique in the file");
    }

    void entries_of(const YAML::Node& n, const std::string& what, bool actuator, SimSpec& s) {
        static const std::regex name_re("[a-z0-9_]+");
        if (!n.IsMap()) {
            error(n, what + " is a mapping: name -> { kind: ... }");
            return;
        }
        for (const auto& kv : n) {
            const std::string name = kv.first.Scalar();
            const std::string w = what + " '" + name + "'";
            const YAML::Node& e = kv.second;
            if (!std::regex_match(name, name_re)) {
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
                    error(e, w + ": a custom " + (actuator ? "actuator" : "sensor") + " names its message type (type: pkg/msg/Name)");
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
                    error(e["kind"], w + ": unknown " + (actuator ? "actuator" : "sensor") + " kind '" + *kind + "' (" +
                                         (actuator ? "joint_position, joint_velocity, joint_effort, base_twist or custom"
                                                   : "imu, camera, depth, lidar, joint_state, odometry or custom") + ")");
                    continue;
                }
            }
            add(kv.first, s, name, {*kind, type, actuator ? name + "/cmd" : name, actuator});
            if (!actuator && (*kind == "camera" || *kind == "depth"))
                add(kv.first, s, name + "/camera_info", {"camera_info", robot_kind_type("camera_info", false), name + "/camera_info", false});
        }
    }

    RobotFileResult finish(RobotFileResult r, std::optional<SimSpec> s) {
        r.errors = std::move(errors_);
        r.diagnostics = std::move(diagnostics_);
        if (r.errors.empty()) r.robot = std::move(s);
        return r;
    }
};

}  // namespace

RobotFileResult parse_robot_text(const std::string& text, const std::string& path) { return RobotReader(path).run(text); }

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
