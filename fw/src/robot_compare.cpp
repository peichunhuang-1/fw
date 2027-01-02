#include "robot_compare.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>

#include "number_text.hpp"
#include "robots_root.hpp"
#include "sha256.hpp"
#include "text.hpp"

namespace fs = std::filesystem;

namespace fw::internal {
namespace {

enum class Kind { null, boolean, number, string };

struct Scalar {
    Kind kind = Kind::string;
    bool boolean = false;
    double number = 0;
};

// What a scalar is, as YAML 1.2's core schema reads it; one in quotes is a string
Scalar scalar_of(const YAML::Node& n) {
    if (n.IsNull()) return {Kind::null, false, 0};
    const std::string& s = n.Scalar();
    if (n.Tag() == "!" || n.Tag() == "tag:yaml.org,2002:str") return {};
    if (s == "true" || s == "True" || s == "TRUE") return {Kind::boolean, true, 0};
    if (s == "false" || s == "False" || s == "FALSE") return {Kind::boolean, false, 0};
    if (const auto d = detail::decimal(s)) return {Kind::number, false, *d};
    return {};
}

bool is_scalar(const YAML::Node& n) { return n.IsScalar() || n.IsNull(); }

bool same_scalar(const YAML::Node& a, const YAML::Node& b) {
    const Scalar x = scalar_of(a), y = scalar_of(b);
    if (x.kind != y.kind) return false;
    switch (x.kind) {
        case Kind::null: return true;
        case Kind::boolean: return x.boolean == y.boolean;
        case Kind::number: return x.number == y.number;
        case Kind::string: break;
    }
    return a.Scalar() == b.Scalar();
}

// A key as it is compared and shown: robot.yaml's are words; a key that is a list or a mapping is its text
std::string one_line(const YAML::Node& n);
std::string key_text(const YAML::Node& k) { return k.IsScalar() ? k.Scalar() : one_line(k); }

std::string one_line(const YAML::Node& n) {
    if (n.IsNull()) return "null";
    if (n.IsScalar()) {
        // In quotes only where the same letters without them would be something else
        const YAML::Node bare(n.Scalar());
        return scalar_of(n).kind == Kind::string && (n.Scalar().empty() || scalar_of(bare).kind != Kind::string)
                   ? "\"" + n.Scalar() + "\""
                   : n.Scalar();
    }
    std::string out;
    for (const auto& x : n) {
        if (!out.empty()) out += ", ";
        out += n.IsMap() ? key_text(x.first) + ": " + one_line(x.second) : one_line(x);
    }
    return n.IsMap() ? "{" + out + "}" : "[" + out + "]";
}

std::string short_line(const YAML::Node& n) {
    constexpr std::size_t kMost = 80;
    std::string s = one_line(n);
    std::replace(s.begin(), s.end(), '\n', ' ');
    if (s.size() <= kMost) return s;
    std::size_t end = kMost;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;  // not inside a letter
    return s.substr(0, end) + "...";
}

// The value of a mapping's key, found by its text: YAML::Node's [] would make a missing one
std::optional<YAML::Node> value_of(const YAML::Node& map, const std::string& key) {
    for (const auto& kv : map)
        if (key_text(kv.first) == key) return kv.second;
    return std::nullopt;
}

bool all_scalars(const YAML::Node& list) {
    return std::all_of(list.begin(), list.end(), [](const auto& x) { return is_scalar(x); });
}

void compare(const YAML::Node& a, const YAML::Node& b, const std::string& path, std::vector<RobotDifference>& out) {
    if (is_scalar(a) && is_scalar(b)) {
        if (!same_scalar(a, b)) out.push_back({path, short_line(a), short_line(b)});
        return;
    }
    if (a.IsMap() && b.IsMap()) {
        const std::string under = path.empty() ? "" : path + ".";
        for (const auto& kv : a) {
            const std::string key = key_text(kv.first);
            if (const auto other = value_of(b, key)) compare(kv.second, *other, under + key, out);
            else out.push_back({under + key, short_line(kv.second), ""});
        }
        for (const auto& kv : b) {
            const std::string key = key_text(kv.first);
            if (!value_of(a, key)) out.push_back({under + key, "", short_line(kv.second)});
        }
        return;
    }
    if (a.IsSequence() && b.IsSequence()) {
        // A list of words or numbers is shown whole: [fl, fr] against [fr, fl] says more than two entries of it do
        if (a.size() == b.size() && !(all_scalars(a) && all_scalars(b))) {
            for (std::size_t i = 0; i < a.size(); ++i) compare(a[i], b[i], path + "[" + std::to_string(i) + "]", out);
            return;
        }
        bool same = a.size() == b.size();
        for (std::size_t i = 0; same && i < a.size(); ++i) same = same_scalar(a[i], b[i]);
        if (same) return;
    }
    out.push_back({path, short_line(a), short_line(b)});
}

std::optional<YAML::Node> load(const std::string& text, std::string& why) {
    try {
        YAML::Node n = YAML::Load(text);
        if (n.IsMap()) return n;
        why = "robot.yaml is a YAML mapping (fw_robot, name, model, sensors, actuators, truth)";
    } catch (const YAML::Exception& e) { why = e.what(); }
    return std::nullopt;
}

std::string model_of(const YAML::Node& robot) {
    const auto m = value_of(robot, "model");
    return m && m->IsScalar() ? m->Scalar() : std::string();
}

bool has_model(const RobotContent& c) { return !c.model.empty() || !c.model_sha256.empty(); }

std::string sha_of(const RobotContent& c) {
    if (!c.model_sha256.empty() || c.model.empty()) return c.model_sha256;
    std::string bytes;
    return read_text(c.model, bytes) ? sha256_hex(bytes) : std::string();
}

bool same_model(const RobotContent& a, const RobotContent& b) {
    if (has_model(a) != has_model(b)) return false;
    if (a.model.empty() || b.model.empty()) return sha_of(a) == sha_of(b);
    std::error_code ec;
    if (fs::file_size(a.model, ec) != fs::file_size(b.model, ec)) return false;
    std::string x, y;
    return read_text(a.model, x) && read_text(b.model, y) && x == y;
}

}  // namespace

std::optional<RobotContent> read_robot_content(const fs::path& folder, std::string& why) {
    RobotContent c;
    const fs::path file = folder / "robot.yaml";
    if (!read_text(file, c.yaml)) {
        why = file.string() + " cannot be read";
        return std::nullopt;
    }
    std::string not_yaml;  // told when it is compared
    if (const auto n = load(c.yaml, not_yaml)) {
        std::error_code ec;
        if (const std::string m = model_of(*n); !m.empty() && fs::is_regular_file(folder / m, ec)) c.model = folder / m;
    }
    return c;
}

std::vector<RobotDifference> robot_differences(const RobotContent& ours, const RobotContent& theirs, std::string& why) {
    std::vector<RobotDifference> out;
    why.clear();
    const auto a = load(ours.yaml, why);
    if (!a) return out;
    const auto b = load(theirs.yaml, why);
    if (!b) return out;
    compare(*a, *b, "", out);
    const std::string model = model_of(*a);
    if (!model.empty() && model == model_of(*b) && !same_model(ours, theirs)) {
        auto text = [](const RobotContent& c) {
            return has_model(c) ? "a file of sha256 " + sha_of(c).substr(0, 8) : std::string();
        };
        out.push_back({model, text(ours), text(theirs)});
    }
    return out;
}

std::string differences_text(const std::vector<RobotDifference>& differences, const std::string& ours,
                             const std::string& theirs, std::size_t most) {
    std::string out;
    for (std::size_t i = 0; i < differences.size() && i < most; ++i) {
        const auto& d = differences[i];
        out += (i ? "; " : "") + d.path;
        if (d.theirs.empty()) out += " is only in " + ours + " (" + d.ours + ")";
        else if (d.ours.empty()) out += " is only in " + theirs + " (" + d.theirs + ")";
        else out += " is " + d.ours + " in " + ours + ", " + d.theirs + " in " + theirs;
    }
    if (differences.size() > most) out += "; and " + std::to_string(differences.size() - most) + " more";
    return out;
}

SharedRobot compare_with_shared(const fs::path& folder, const std::string& name) {
    SharedRobot out;
    const auto root = resolve_robots_root();
    out.folder = root.dir / name;
    if (!root.available) {
        out.why = root.in_container && root.status == "unmounted"
                      ? root.dir.string() + " is not mounted in this container"
                      : "there is no robots folder at " + root.dir.string();
        return out;
    }
    std::error_code ec;
    if (!fs::exists(out.folder / "robot.yaml", ec)) {
        out.state = SharedRobot::State::not_shared;
        return out;
    }
    if (fs::equivalent(folder, out.folder, ec)) {
        out.state = SharedRobot::State::shared;
        return out;
    }
    const auto ours = read_robot_content(folder, out.why);
    const auto theirs = ours ? read_robot_content(out.folder, out.why) : std::nullopt;
    if (!theirs) return out;
    out.differences = robot_differences(*ours, *theirs, out.why);
    if (out.why.empty()) out.state = out.differences.empty() ? SharedRobot::State::same : SharedRobot::State::different;
    return out;
}

const char* to_string(SharedRobot::State s) {
    switch (s) {
        case SharedRobot::State::shared: return "shared";
        case SharedRobot::State::same: return "same";
        case SharedRobot::State::different: return "different";
        case SharedRobot::State::not_shared: return "not_shared";
        case SharedRobot::State::unknown: break;
    }
    return "unknown";
}

}  // namespace fw::internal
