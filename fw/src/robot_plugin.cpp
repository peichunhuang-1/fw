// robot://: see fw/robot_hardware.hpp
#include "fw/robot_hardware.hpp"

#include <algorithm>
#include <mutex>
#include <optional>
#include <stdexcept>

#include "fw/param_file.hpp"
#include "fw/params.hpp"
#include "fw/plugin.hpp"
#include "fw/registry.hpp"
#include "fw/robot_file.hpp"
#include "fw/sim_protocol.hpp"
#include "fw/units.hpp"
#include "text.hpp"

namespace fw {

namespace {

std::mutex world_mu;
std::map<std::string, Hardware> world_hw;

std::string number_text(double v) { return detail::param_text(v); }

// The robot's entry nearest a name, for "closest: ...": by edit distance, within half the name's length (a robot's
// names are its author's, often far from the algorithm's: max_speed / max_wheel)
std::string closest(const std::string& name, const std::vector<std::string>& names) {
    std::string best;
    std::size_t best_d = std::max<std::size_t>(2, name.size() / 2) + 1;
    for (const auto& n : names) {
        std::vector<std::size_t> prev(n.size() + 1), cur(n.size() + 1);
        for (std::size_t j = 0; j <= n.size(); ++j) prev[j] = j;
        for (std::size_t i = 1; i <= name.size(); ++i) {
            cur[0] = i;
            for (std::size_t j = 1; j <= n.size(); ++j)
                cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (name[i - 1] == n[j - 1] ? 0 : 1)});
            std::swap(prev, cur);
        }
        if (prev[n.size()] < best_d) best_d = prev[n.size()], best = n;
    }
    return best;
}

std::string entry_text(const HardwareEntry& e) {
    switch (e.kind) {
        case HardwareEntry::Kind::number: return number_text(e.numbers[0]) + " " + e.unit;
        case HardwareEntry::Kind::numbers: {
            std::string s = "[";
            for (std::size_t i = 0; i < e.numbers.size(); ++i) s += (i ? ", " : "") + number_text(e.numbers[i]);
            return s + "] " + e.unit;
        }
        case HardwareEntry::Kind::boolean: return e.boolean ? "true" : "false";
        case HardwareEntry::Kind::string: return "\"" + e.string + "\"";
    }
    return {};
}

// An entry's value as the field takes it: YAML text, a number in the field's unit. nullopt when it does not fit:
// of another kind (kind_ok false), or in a unit that does not convert to the field's (why says why)
std::optional<std::string> value_for(const ParamFieldInfo& f, const HardwareEntry& e, bool& kind_ok, std::string& why) {
    kind_ok = true;
    const bool want_number = !f.unit.empty();
    const bool is_number = e.kind == HardwareEntry::Kind::number || e.kind == HardwareEntry::Kind::numbers;
    if (want_number && is_number) {
        std::vector<double> out;
        for (double v : e.numbers) {
            auto c = convert_unit(v, e.unit, f.unit, why);
            if (!c) return std::nullopt;
            out.push_back(*c);
        }
        if (e.kind == HardwareEntry::Kind::number) return number_text(out[0]);
        std::string text = "[";
        for (std::size_t i = 0; i < out.size(); ++i) text += (i ? ", " : "") + number_text(out[i]);
        return text + "]";
    }
    if (!want_number && f.type == "bool" && e.kind == HardwareEntry::Kind::boolean)
        return std::string(e.boolean ? "true" : "false");
    if (!want_number && f.type == "string" && e.kind == HardwareEntry::Kind::string) {
        std::string q = "\"";
        for (char c : e.string) q += (c == '"' || c == '\\') ? std::string("\\") + c : std::string(1, c);
        return q + "\"";
    }
    kind_ok = false;
    return std::nullopt;
}

// "speed/hw?max_speed=max_wheel,track=track_width" -> the map
std::map<std::string, std::string> map_of(const std::string& fragment) {
    std::map<std::string, std::string> m;
    const auto q = fragment.find('?');
    if (q == std::string::npos) return m;
    std::string rest = fragment.substr(q + 1);
    for (std::size_t i = 0; i <= rest.size();) {
        const auto j = rest.find(',', i);
        const std::string kv = rest.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (const auto eq = kv.find('='); eq != std::string::npos) m[kv.substr(0, eq)] = kv.substr(eq + 1);
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return m;
}
std::string port_of(const std::string& fragment) {
    std::string p = fragment.substr(0, fragment.find('?'));
    if (const auto s = p.find('/'); s != std::string::npos) p[s] = '.';
    return p;
}

// The robot's hardware: the world's (sim, once connected) or the robot.yaml's. path "": a robot named only, under
// the real target; world_hardware_path(<robot>): named only, under the sim target
bool hardware_of(const std::string& path, Hardware& out, std::string& robot, std::vector<std::string>& errors,
                 bool offline) {
    if (path.empty()) {
        errors.push_back(
            std::string("the robot is named only (no robots: path): under the real target its hardware is read "
                        "from its robot.yaml; give the robot its path (robots: <name>: { kind, path: ") +
            sim_protocol::robots_root + "/<kind> })");
        return false;
    }
    if (const auto world = world_hardware_robot(path); !world.empty()) {
        robot = world;
        std::lock_guard<std::mutex> lk(world_mu);
        auto it = world_hw.find(robot);
        if (it == world_hw.end()) {
            if (offline) return false;  // fw check: the world says, when a box connects
            errors.push_back("robot '" + robot + "': the world sent no hardware for it");
            return false;
        }
        out = it->second;
        return true;
    }
    auto r = parse_robot_file(path);
    if (!r.robot) {
        errors.insert(errors.end(), r.errors.begin(), r.errors.end());
        return false;
    }
    if (robot.empty()) robot = r.robot->name;
    out = r.robot->hardware;
    return true;
}

class RobotSource final : public PluginInstance {
public:
    void call(HandlerKind kind, PluginContext& ctx) override {
        if (kind != HandlerKind::configure) return;
        const ParamsSchema& schema = *ctx.descriptor().outputs[0].params;
        std::vector<std::string> errors;
        std::string robot = robot_name(ctx.uri());
        Hardware hw;
        if (!hardware_of(ctx.path(), hw, robot, errors, false))
            throw std::runtime_error(internal::joined(errors, "; "));
        // The sim target: the world's, compared with the robot's own file when the graph names it
        {
            std::lock_guard<std::mutex> lk(world_mu);
            if (auto it = world_hw.find(robot); it != world_hw.end() && world_hardware_robot(ctx.path()).empty()) {
                const auto diff = hardware_differences(hw, it->second);
                if (!diff.empty())
                    throw std::runtime_error("robot '" + robot + "': the world's hardware is not " + ctx.path() +
                                             "'s: " + internal::joined(diff, "; "));
            }
        }
        auto v = hardware_value(schema, hw, map_of(ctx.fragment()), port_of(ctx.fragment()), robot, errors);
        if (!v) throw std::runtime_error(internal::joined(errors, "; "));
        ctx.emit_payload(0, std::move(v));
    }

    static std::string robot_name(const std::string& uri) {  // robot://<name>/hardware#...
        const auto a = uri.find("://");
        if (a == std::string::npos) return {};
        const auto b = uri.find('/', a + 3);
        return uri.substr(a + 3, b == std::string::npos ? std::string::npos : b - a - 3);
    }
};

std::vector<std::string> check(const BlockDescriptor& d, const std::string& path, const std::string& fragment) {
    std::vector<std::string> errors;
    Hardware hw;
    std::string robot;
    if (!hardware_of(path, hw, robot, errors, true)) return errors;
    hardware_value(*d.outputs[0].params, hw, map_of(fragment), port_of(fragment), robot, errors);
    return errors;
}

BlockDescriptor make(const InputPortDesc& target, std::string& error) {
    if (!target.params || !target.params->hardware) {
        error = "robot:// feeds hardware ports (a FW_HARDWARE structure); '" + target.name + "' takes " +
                std::string(target.type) + (target.params ? ", parameters: connect config:// to it" : "");
        return {};
    }
    BlockDescriptor d;
    OutputPortDesc o;
    o.name = "value";
    o.type = target.type;
    o.guaranteed = true;
    o.params = target.params;
    d.outputs.push_back(o);
    d.create_plugin = [] { return std::unique_ptr<PluginInstance>(new RobotSource); };
    d.check_source = &check;
    return d;
}

}  // namespace

void register_robot_source() { Registry::instance().add_source_factory("robot", &make); }

void set_world_hardware(const std::string& robot, Hardware hardware) {
    std::lock_guard<std::mutex> lk(world_mu);
    world_hw[robot] = std::move(hardware);
}
void clear_world_hardware() {
    std::lock_guard<std::mutex> lk(world_mu);
    world_hw.clear();
}

std::shared_ptr<void> hardware_value(const ParamsSchema& schema, const Hardware& hw,
                                     const std::map<std::string, std::string>& map, const std::string& what,
                                     const std::string& robot, std::vector<std::string>& errors) {
    std::vector<std::string> names;
    for (const auto& [n, e] : hw) names.push_back(n);
    const std::size_t before = errors.size();
    for (const auto& [field, entry] : map) {
        if (std::none_of(schema.fields.begin(), schema.fields.end(),
                         [&](const ParamFieldInfo& f) { return f.key == field; })) {
            std::vector<std::string> fields;
            for (const auto& f : schema.fields) fields.push_back(f.key);
            const auto hint = detail::closest_name(field, fields);
            errors.push_back(what + ": hardware: '" + field + "' is no field of " + std::string(schema.type) +
                             (hint.empty() ? "" : " (did you mean '" + hint + "'?)"));
        }
    }
    std::string yaml = "{";
    for (const auto& f : schema.fields) {
        const auto m = map.find(f.key);
        const std::string name = m == map.end() ? f.key : m->second;
        const std::string field = what + ": " + std::string(schema.type) + "." + f.key;
        auto it = hw.find(name);
        if (it == hw.end()) {
            const auto hint = closest(name, names);
            if (m != map.end())
                errors.push_back(what + ": hardware: " + f.key + ": robot '" + robot + "' has no '" + name + "'" +
                                 (hint.empty() ? "" : " (closest: " + hint + ")"));
            else
                errors.push_back(field + ": robot '" + robot + "' has no '" + name + "'" +
                                 (hint.empty() ? "" : " (closest: " + hint + ")") +
                                 "; map it: <block>: { hardware: { " + f.key + ": <entry> } }");
            continue;
        }
        const HardwareEntry& e = it->second;
        bool kind_ok = true;
        std::string why;
        const auto text = value_for(f, e, kind_ok, why);
        if (!text && kind_ok) {
            errors.push_back(field + ": robot '" + robot + "' has '" + name + "' in " + e.unit + "; the field is in " +
                             f.unit + " (" + why + ")");
            continue;
        }
        if (!text) {
            errors.push_back(field + " is " + f.type + (f.unit.empty() ? "" : " in " + f.unit) + ", and robot '" +
                             robot + "' has '" + name + "' = " + entry_text(e));
            continue;
        }
        yaml += (yaml.size() > 1 ? ", " : "") + f.key + ": " + *text;
    }
    if (errors.size() != before) return nullptr;
    ParamDecoder dec("robot '" + robot + "' hardware");
    auto v = schema.decode(parse_param_yaml(yaml + "}", "robot '" + robot + "' hardware"), dec);
    for (const auto& e : dec.errors()) errors.push_back(what + ": " + e);
    return errors.size() == before ? v : nullptr;
}

std::vector<HardwareFieldView> hardware_fields(const ParamsSchema& schema, const Hardware& hw,
                                               const std::map<std::string, std::string>& map) {
    std::vector<HardwareFieldView> out;
    for (const auto& f : schema.fields) {
        HardwareFieldView v;
        v.field = f.key;
        v.unit = f.unit;
        const auto m = map.find(f.key);
        v.mapped = m != map.end();
        v.entry = v.mapped ? m->second : f.key;
        std::vector<std::string> fit;
        for (const auto& [name, e] : hw) {
            bool kind_ok = true;
            std::string why;
            if (auto text = value_for(f, e, kind_ok, why)) {
                v.fits.push_back({name, *text});
                fit.push_back(name);
            }
        }
        auto it = hw.find(v.entry);
        if (it == hw.end()) {
            v.problem = "the robot has no '" + v.entry + "'";
            v.closest = closest(v.entry, fit);  // one that would fill the field: taking it is the whole fix
        } else {
            bool kind_ok = true;
            std::string why;
            if (auto text = value_for(f, it->second, kind_ok, why)) v.value = *text;
            else if (kind_ok)
                v.problem = "'" + v.entry + "' is in " + it->second.unit + ", the field in " + f.unit + " (" + why +
                            ")";
            else
                v.problem = "'" + v.entry + "' is " + entry_text(it->second) + ", the field " + f.type +
                            (f.unit.empty() ? "" : " in " + f.unit);
        }
        out.push_back(std::move(v));
    }
    return out;
}

std::vector<std::string> hardware_differences(const Hardware& file, const Hardware& world) {
    std::vector<std::string> out;
    for (const auto& [n, e] : file) {
        auto it = world.find(n);
        if (it == world.end())
            out.push_back("'" + n + "' is " + entry_text(e) + " in the file, and the world has none");
        else if (it->second != e)
            out.push_back("'" + n + "' is " + entry_text(e) + " in the file, " + entry_text(it->second) +
                          " in the world");
    }
    for (const auto& [n, e] : world)
        if (!file.count(n)) out.push_back("'" + n + "' is " + entry_text(e) + " in the world, and the file has none");
    return out;
}

}  // namespace fw
