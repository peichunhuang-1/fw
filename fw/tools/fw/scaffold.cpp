// fw scaffold of a block (algorithm, driver, device, bt_*): the file's text and the command.
//
//   fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
//               [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]... [--inout <port>[=<type>]]...
//               [--resource <port>[=<type>][:read|write]]... [--period <n>ns|us|ms|s] [--class] [--root <project>]
//               [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...
//       A block's source file with its registration (§4.9), under algorithms/<name>/ or drivers/<name>/; a file that
//       exists stays as it is. What it cannot know is written so that it does not compile; with every type known (fw
//       types: a header of this project's own types) and every role given, it compiles as it is (M6 / M8 supplement
//       B1). An input not given its role triggers when it is the only one or in a class. --period is an algorithm's
//       PERIOD when no input starts it, a class's ON_PERIOD, or a driver's loop. --class writes an algorithm as a
//       class: a handler per trigger input, one for the sync group and one for --period, each using every latest
//       input and resource. The bt_ kinds are BT leaves (§4.13): --input is latest, --inout is fw::InOut; a stateful
//       action is always a class. An algorithm with an :device output writes a device (an actuator, §4.7): it is a
//       class with an ON handler per trigger input, --emergency its ON_EMERGENCY, --watchdog a command port's
//       WATCHDOG, and a SAFE_STOP that EMITS its :device outputs (the stop values). A device (§4.7, devices/<name>/)
//       is a class: --output what it reads (ON_READ), each trigger --input what it writes (ON), :latest inputs its
//       parameters (ON_CONFIGURE opens it with them, ON_CLEANUP closes it); --period how often it reads outside a group.
#include "cli.hpp"

namespace fw_cli {
// ---- fw scaffold (§4.9): a block's source file, with the one copy of its template here as fw new's is ----
bool is_identifier(const std::string& s) {
    if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0]))) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}
namespace {
struct ScaffoldPort {
    std::string name, type;
    std::string role;  // an input's trigger / latest / sync, a resource's read / write; empty: not given
};
}  // namespace

// The file rosidl generates for a message: PoseStamped -> pose_stamped, TFMessage -> tf_message
std::string message_header(const std::string& name) {
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (std::isupper(c) && i > 0) {
            const auto before = static_cast<unsigned char>(name[i - 1]);
            const bool word_ends = std::isupper(before) && i + 1 < name.size() && std::islower(static_cast<unsigned char>(name[i + 1]));
            if (std::islower(before) || std::isdigit(before) || word_ends) out += '_';
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

const std::vector<FwMessages>& fw_messages() {
    static const std::vector<FwMessages> table = {
        {"std", "std_msgs",
         {"Empty", "Header", "Bool", "Byte", "Char", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64",
          "Float32", "Float64", "String", "ColorRGBA", "MultiArrayDimension", "MultiArrayLayout", "ByteMultiArray",
          "Int8MultiArray", "Int16MultiArray", "Int32MultiArray", "Int64MultiArray", "UInt8MultiArray", "UInt16MultiArray",
          "UInt32MultiArray", "UInt64MultiArray", "Float32MultiArray", "Float64MultiArray"}},
        {"geometry", "geometry_msgs",
         {"Vector3", "Vector3Stamped", "Point", "Point32", "PointStamped", "Quaternion", "QuaternionStamped", "Polygon",
          "PolygonStamped", "Pose", "Pose2D", "PoseArray", "PoseStamped", "PoseWithCovariance", "PoseWithCovarianceStamped",
          "Transform", "TransformStamped", "Twist", "TwistStamped", "TwistWithCovariance", "TwistWithCovarianceStamped",
          "Accel", "AccelStamped", "AccelWithCovariance", "AccelWithCovarianceStamped", "Wrench", "WrenchStamped", "Inertia",
          "InertiaStamped"}},
        {"sensor", "sensor_msgs",
         {"BatteryState", "RegionOfInterest", "CameraInfo", "ChannelFloat32", "CompressedImage", "FluidPressure", "Illuminance",
          "RelativeHumidity", "Temperature", "Imu", "JointState", "Joy", "JoyFeedback", "JoyFeedbackArray", "LaserEcho",
          "LaserScan", "MagneticField", "MultiDOFJointState", "MultiEchoLaserScan", "NavSatStatus", "NavSatFix", "PointCloud",
          "PointField", "PointCloud2", "Range", "TimeReference"}},
        {"nav", "nav_msgs", {"GridCells", "MapMetaData", "OccupancyGrid", "Odometry", "Path"}},
        {"image", "sensor_msgs", {"Image"}},
    };
    return table;
}
namespace {
// A resource's parameter and how it is used, as given (M6 / M8 supplement B1); not given, they do not compile
std::string resource_param(const ScaffoldPort& r, const std::string& t) {
    return (r.role == "read" ? "fw::Read<" : r.role == "write" ? "fw::Write<" : "TODO_Read_or_Write<") + t + "> " + r.name;
}
std::string resource_use(const ScaffoldPort& r) { return r.role.empty() ? "TODO_read_or_write" : r.role; }

// The file's first lines: it says that it stops the build only when it does
std::string scaffold_heading(const std::string& name, const std::string& rest) {
    return "// " + name + ": written by fw scaffold." +
           (rest.find("TODO_") != std::string::npos ? " Each TODO_ name stops the build until it is replaced." : "") + "\n";
}

std::string ros_needs(const ScaffoldTypes& types) {
    if (types.ros_packages.empty()) return {};
    std::string vars;
    for (const auto& p : types.ros_packages) vars += " ${" + p + "_TARGETS}";
    return "// CMakeLists.txt needs find_package() of " + joined(types.ros_packages, ", ") + " and fw_add_blocks(LIBRARIES fw::ros" +
           (types.image ? " fw::image" : "") + vars + ");\n// package.xml needs its <depend>.\n";
}

// period: a std::chrono expression (--period), empty when not given
std::string scaffold_text(const std::string& name, bool driver, bool as_class, const std::vector<ScaffoldPort>& inputs,
                          const std::vector<ScaffoldPort>& outputs, const std::vector<ScaffoldPort>& resources,
                          const std::string& period, ScaffoldTypes& types) {
    std::vector<std::string> clauses, outs;
    for (const auto& i : inputs) types.cpp(i.type);  // the headers in the order of the ports, inputs first
    for (const auto& o : outputs) outs.push_back("(\"" + o.name + "\", " + types.cpp(o.type) + ")");
    std::string body;
    bool chrono = driver || !period.empty();
    if (driver) {
        if (!inputs.empty()) clauses.push_back("PARAMS(" + types.cpp(inputs[0].type) + ")");
        clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string params = inputs.empty() ? "" : "    // Its parameters: ctx.params<" + types.cpp(inputs[0].type) + ">()\n";
        std::string send;
        for (const auto& o : outputs) send += "    // ctx.emit(\"" + o.name + "\", value, stamp);\n";
        body = "void " + name + "(fw::DriverContext& ctx) {\n" + params + send + "    while (ctx.sleep_period(" +
               (period.empty() ? "std::chrono::milliseconds(100)" : period) +
               ")) {\n        // TODO: read the source and send what it gives\n    }\n}\n";
    } else if (as_class) {
        // Every trigger input has its own handler, a sync group one, --period one. Which handler sends what is the
        // block's design, so each may send every output, as an Optional: a handler left as it is sends nothing rather
        // than a default-constructed value. Latest inputs and resources are used by every handler.
        std::vector<std::string> shared_args, ins, res, uses, emits, synced, synced_args;
        std::vector<const ScaffoldPort*> triggers;
        for (const auto& i : inputs) {
            const std::string t = types.cpp(i.type);
            if (i.role == "latest") {
                ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
                shared_args.push_back("const " + t + "& " + i.name);
                uses.push_back("\"" + i.name + "\"");
            } else if (i.role == "sync") {
                synced.push_back("(\"" + i.name + "\", " + t + ")");
                synced_args.push_back("const " + t + "& " + i.name);
            } else {
                triggers.push_back(&i);
            }
        }
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            shared_args.push_back(resource_param(r, t));
            res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
            uses.push_back("\"" + r.name + "\"");
        }
        for (const auto& o : outputs) {
            shared_args.push_back("fw::Optional<" + types.cpp(o.type) + ">& " + o.name);
            emits.push_back("\"" + o.name + "\"");
        }
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string tail;
        if (!uses.empty()) tail += ", USES(" + joined(uses, ", ") + ")";
        if (!emits.empty()) tail += ", EMITS(" + joined(emits, ", ") + ")";
        auto handler = [&](const std::string& fn, std::vector<std::string> args) {
            args.insert(args.end(), shared_args.begin(), shared_args.end());
            body += "    void " + fn + "(" + joined(args, ", ") + ") {\n        // TODO: the handler's work\n    }\n";
        };
        body = "class " + name + " {\n  public:\n"
               "    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.\n"
               "    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.\n";
        for (const auto* i : triggers) {
            const std::string t = types.cpp(i->type);
            handler("on_" + i->name, {"const " + t + "& " + i->name});
            clauses.push_back("ON((\"" + i->name + "\", " + t + ", trigger), &" + name + "::on_" + i->name + tail + ")");
        }
        if (!synced.empty()) {
            handler("on_synced", synced_args);
            clauses.push_back("ON_SYNC((" + joined(synced, ", ") + "), &" + name + "::on_synced" + tail + ")");
        }
        if (!period.empty()) {
            handler("on_period", {});
            clauses.push_back("ON_PERIOD(" + period + ", &" + name + "::on_period" + tail + ")");
        }
        body += "};\n";
    } else {
        std::vector<std::string> args, ins, res;
        bool started = false;  // by an input; none (all latest, or no input) is a PERIOD
        for (const auto& i : inputs) {
            // One input can only be what starts it; of several, which ones do is the block's design unless given
            const std::string role = !i.role.empty() ? i.role : inputs.size() == 1 ? "trigger" : "TODO_trigger_or_latest";
            if (role != "latest") started = true;
            const std::string t = types.cpp(i.type);
            args.push_back("const " + t + "& " + i.name);
            ins.push_back("(\"" + i.name + "\", " + t + ", " + role + ")");
        }
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            args.push_back(resource_param(r, t));
            res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        }
        for (const auto& o : outputs) args.push_back(types.cpp(o.type) + "& " + o.name);
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!started) clauses.push_back("PERIOD(" + (period.empty() ? std::string("TODO_period") : period) + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        body = "void " + name + "(" + joined(args, ", ") + ") {\n    // TODO: the block's work\n}\n";
    }
    std::string out = ros_needs(types);
    if (chrono) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    out += std::string(driver ? "FW_REGISTER_DRIVER(" : as_class ? "FW_REGISTER_ALGORITHM_CLASS(" : "FW_REGISTER_ALGORITHM(") + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// An algorithm that writes devices (an actuator, §4.7): a class with an ON handler per trigger input, ON_EMERGENCY,
// WATCHDOG, and SAFE_STOP, which EMITS the :device outputs (the stop values its devices are sent). Latest inputs and resources are used
// by every handler; SAFE_STOP takes the latest inputs as Optional (it may come before any value).
std::string actuator_scaffold_text(const std::string& name, const std::vector<ScaffoldPort>& inputs,
                                   const std::vector<ScaffoldPort>& outputs, const std::optional<ScaffoldPort>& emergency,
                                   const std::vector<std::pair<std::string, std::string>>& watchdogs,
                                   const std::vector<ScaffoldPort>& resources, ScaffoldTypes& types) {
    std::vector<std::string> clauses, shared, stop_args{"fw::StopReason why"}, ins, res, outs, uses, emits, out_args,
        stop_emits, stop_outs;
    std::vector<const ScaffoldPort*> commands;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        if (i.role == "latest") {
            ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
            shared.push_back("const " + t + "& " + i.name);
            stop_args.push_back("fw::Optional<const " + t + "&> " + i.name);
            uses.push_back("\"" + i.name + "\"");
        } else {
            commands.push_back(&i);
        }
    }
    for (const auto& r : resources) {
        const std::string t = types.cpp(r.type);
        shared.push_back(resource_param(r, t));
        stop_args.push_back(resource_param(r, t));
        res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        uses.push_back("\"" + r.name + "\"");
    }
    for (const auto& o : outputs) {
        const std::string t = types.cpp(o.type);
        outs.push_back("(\"" + o.name + "\", " + t + ")");
        out_args.push_back("fw::Optional<" + t + ">& " + o.name);
        emits.push_back("\"" + o.name + "\"");
        if (o.role == "device") {
            stop_outs.push_back("fw::Optional<" + t + ">& " + o.name);
            stop_emits.push_back("\"" + o.name + "\"");
        }
    }
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    const std::string use_tail = uses.empty() ? "" : ", USES(" + joined(uses, ", ") + ")";
    const std::string tail = use_tail + ", EMITS(" + joined(emits, ", ") + ")";
    auto with = [&](std::vector<std::string> args, bool out) {
        args.insert(args.end(), shared.begin(), shared.end());
        if (out) args.insert(args.end(), out_args.begin(), out_args.end());
        return joined(args, ", ");
    };
    std::string body = "class " + name + " {\n  public:\n"
                       "    // One handler of a block runs at a time, SAFE_STOP included, so members need no lock.\n";
    for (const auto* c : commands) {
        const std::string t = types.cpp(c->type);
        body += "    void on_" + c->name + "(" + with({"const " + t + "& " + c->name}, true) +
                ") {\n        // TODO: what to send the device for this command (limits, kinematics)\n";
        for (const auto& o : outputs) body += "        // " + o.name + " = ...;\n";
        body += "    }\n";
        clauses.push_back("ON((\"" + c->name + "\", " + t + ", trigger), &" + name + "::on_" + c->name + tail + ")");
    }
    if (emergency) {
        const std::string t = types.cpp(emergency->type);
        body += "    bool on_" + emergency->name + "(" + with({"const " + t + "& " + emergency->name}, false) +
                ") {\n        // TODO: true stops it (SAFE_STOP(emergency)); commands wait for the next activate\n"
                "        return false;\n    }\n";
        clauses.push_back("ON_EMERGENCY((\"" + emergency->name + "\", " + t + ", trigger), &" + name + "::on_" +
                          emergency->name + use_tail + ")");
    }
    std::vector<std::string> all_stop = stop_args;
    all_stop.insert(all_stop.end(), stop_outs.begin(), stop_outs.end());
    body += "    // Called whenever commands stop: deactivate, a handler that threw, the watchdog, an emergency, the end of the\n"
            "    // data (why says which), once each time. What it emits is written to the devices at once. It may come before\n"
            "    // any command: make it safe to call at any time.\n"
            "    void safe_stop(" + joined(all_stop, ", ") + ") {\n"
            "        // TODO: the stop values: zero speed, brake\n";
    for (const auto& o : outputs)
        if (o.role == "device") body += "        // " + o.name + " = ...;\n";
    body += "        (void)why;\n    }\n};\n";
    clauses.push_back("SAFE_STOP(&" + name + "::safe_stop" + use_tail + ", EMITS(" + joined(stop_emits, ", ") + "))");
    for (const auto& [port, period] : watchdogs) clauses.push_back("WATCHDOG(\"" + port + "\", " + period + ")");
    std::string out = ros_needs(types);
    if (!watchdogs.empty()) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_ALGORITHM_CLASS(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A device (§4.7): a class; ON_READ emits its outputs (what it reads), an ON handler per trigger input writes it,
// ON_CONFIGURE opens it with its latest inputs (its parameters), ON_CLEANUP closes it
std::string device_scaffold_text(const std::string& name, const std::vector<ScaffoldPort>& inputs,
                                 const std::vector<ScaffoldPort>& outputs, const std::string& period, ScaffoldTypes& types) {
    std::vector<std::string> clauses, params, ins, outs, uses;
    std::vector<const ScaffoldPort*> writes;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        if (i.role == "latest") {
            ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
            params.push_back("const " + t + "& " + i.name);
            uses.push_back("\"" + i.name + "\"");
        } else {
            writes.push_back(&i);
        }
    }
    for (const auto& o : outputs) outs.push_back("(\"" + o.name + "\", " + types.cpp(o.type) + ")");
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    std::string body = "class " + name + " {\n  public:\n"
                       "    // None of a device's calls overlap, so members need no lock. It is the only code that calls the\n"
                       "    // hardware; while the graph replays it is not opened at all.\n"
                       "    void open(" + joined(params, ", ") + ") {\n        // TODO: open the connection; throw if it cannot be\n";
    for (const auto& i : inputs)
        if (i.role == "latest") body += "        (void)" + i.name + ";\n";
    body += "    }\n    void close() {\n        // TODO: close the connection\n    }\n";
    if (!outputs.empty()) {
        body += "    void read(fw::ReadContext& ctx) {\n"
                "        // TODO: read once and send it; return soon: it is called again next cycle\n";
        for (const auto& o : outputs) body += "        // ctx.emit(\"" + o.name + "\", value, ctx.now());  // or the reading's own time\n";
        body += "        (void)ctx;\n    }\n";
        clauses.push_back("ON_READ(&" + name + "::read)");
    }
    for (const auto* w : writes) {
        const std::string t = types.cpp(w->type);
        body += "    void write_" + w->name + "(const " + t + "& " + w->name + ") {\n"
                "        // TODO: send it to the hardware\n        (void)" + w->name + ";\n    }\n";
        clauses.push_back("ON((\"" + w->name + "\", " + t + ", trigger), &" + name + "::write_" + w->name + ")");
    }
    body += "};\n";
    clauses.push_back("ON_CONFIGURE(&" + name + "::open" + (uses.empty() ? "" : ", USES(" + joined(uses, ", ") + ")") + ")");
    clauses.push_back("ON_CLEANUP(&" + name + "::close)");
    if (!period.empty()) clauses.push_back("PERIOD(" + period + ")");
    std::string out = ros_needs(types);
    if (!period.empty()) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_DEVICE(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A BT leaf (§4.13, M8 S5): action, stateful action or condition. Latest inputs are const T& (FAILURE without a value),
// inout ports fw::InOut<T>&; the stateful handlers send outputs as fw::Optional, so a handler that leaves one sends nothing.
std::string bt_scaffold_text(const std::string& name, const std::string& kind, bool as_class,
                             const std::vector<ScaffoldPort>& inputs, const std::vector<ScaffoldPort>& inouts,
                             const std::vector<ScaffoldPort>& outputs, const std::vector<ScaffoldPort>& resources,
                             ScaffoldTypes& types) {
    std::vector<std::string> ins, res, outs, uses, emits;
    std::vector<std::string> in_args, halted_args, res_args, out_args, opt_args;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
        in_args.push_back("const " + t + "& " + i.name);
        halted_args.push_back("fw::Optional<const " + t + "&> " + i.name);
        uses.push_back("\"" + i.name + "\"");
    }
    for (const auto& i : inouts) {
        const std::string t = types.cpp(i.type);
        ins.push_back("(\"" + i.name + "\", " + t + ", inout)");
        in_args.push_back("fw::InOut<" + t + ">& " + i.name);
        halted_args.push_back("fw::InOut<" + t + ">& " + i.name);
        uses.push_back("\"" + i.name + "\"");
    }
    std::vector<std::string> res_uses;
    for (const auto& r : resources) {
        const std::string t = types.cpp(r.type);
        res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        res_args.push_back(resource_param(r, t));
        res_uses.push_back("\"" + r.name + "\"");
    }
    for (const auto& o : outputs) {
        const std::string t = types.cpp(o.type);
        outs.push_back("(\"" + o.name + "\", " + t + ")");
        out_args.push_back(t + "& " + o.name);
        opt_args.push_back("fw::Optional<" + t + ">& " + o.name);
        emits.push_back("\"" + o.name + "\"");
    }
    auto cat = [](std::vector<std::string> a, const std::vector<std::string>& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    std::vector<std::string> clauses;
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    auto handler = [&](const std::string& clause, const std::string& fn, bool with_resources) {
        std::string h = clause + "(&" + name + "::" + fn;
        const auto u = with_resources ? cat(uses, res_uses) : uses;
        if (!u.empty()) h += ", USES(" + joined(u, ", ") + ")";
        if (!emits.empty()) h += ", EMITS(" + joined(emits, ", ") + ")";
        return h + ")";
    };
    const bool condition = kind == "bt_condition";
    const std::string what = condition ? "the condition" : "the action";
    std::string body;
    if (kind == "bt_stateful") {
        const auto args = cat(cat(in_args, res_args), opt_args);
        body = "class " + name + " {\n  public:\n"
               "    // A stateful action (§4.13): start on the first tick, running on the next ones until it is done, halted\n"
               "    // when its parent no longer needs it. One handler runs at a time, so members need no lock.\n"
               "    fw::bt::Status start(" + joined(args, ", ") + ") {\n"
               "        // TODO: begin the work\n        return fw::bt::Status::RUNNING;\n    }\n"
               "    fw::bt::Status running(" + joined(args, ", ") + ") {\n"
               "        // TODO: SUCCESS or FAILURE when done, RUNNING until then\n        return fw::bt::Status::SUCCESS;\n    }\n"
               "    void halted(" + joined(cat(halted_args, opt_args), ", ") + ") {\n"
               "        // TODO: stop the work (its inputs may have no value here)\n    }\n};\n";
        clauses.push_back(handler("ON_START", "start", true));
        clauses.push_back(handler("ON_RUNNING", "running", true));
        clauses.push_back(handler("ON_HALTED", "halted", false));
    } else if (as_class) {
        body = "class " + name + " {\n  public:\n"
               "    // One handler runs at a time, so members need no lock. Outputs are written whatever it returns.\n"
               "    fw::bt::Status tick(" + joined(cat(cat(in_args, res_args), out_args), ", ") + ") {\n"
               "        // TODO: " + what + "'s work\n        return fw::bt::Status::SUCCESS;\n    }\n};\n";
        clauses.push_back(handler("ON_TICK", "tick", true));
    } else {
        body = "fw::bt::Status " + name + "(" + joined(cat(cat(in_args, res_args), out_args), ", ") + ") {\n"
               "    // TODO: " + what + "'s work" + (outs.empty() ? "" : "; the outputs are written whatever it returns") +
               "\n    return fw::bt::Status::SUCCESS;\n}\n";
    }
    std::string out = "// A BT leaf: it runs in tree files only (graphs/trees/*.tree.yaml, §4.13).\n" + ros_needs(types);
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    const bool cls = as_class || kind == "bt_stateful";
    out += std::string(condition ? (cls ? "FW_REGISTER_BT_CONDITION_CLASS(" : "FW_REGISTER_BT_CONDITION(")
                                 : (cls ? "FW_REGISTER_BT_ACTION_CLASS(" : "FW_REGISTER_BT_ACTION(")) + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// --period: a whole number and its unit, as a std::chrono expression; empty when it is not one
std::string chrono_period(const std::string& v) {
    static const std::vector<std::pair<std::string, std::string>> units = {
        {"ns", "nanoseconds"}, {"us", "microseconds"}, {"ms", "milliseconds"}, {"s", "seconds"}};
    for (const auto& [unit, name] : units) {
        if (v.size() <= unit.size() || v.compare(v.size() - unit.size(), unit.size(), unit) != 0) continue;
        const std::string n = v.substr(0, v.size() - unit.size());
        if (!std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); })) continue;
        if (n.size() > 12 || std::stoll(n) == 0) return {};
        return "std::chrono::" + name + "(" + std::to_string(std::stoll(n)) + ")";
    }
    return {};
}
}  // namespace

int scaffold(int argc, char** argv) {
    for (int i = 0; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--kind") == 0 && (std::strcmp(argv[i + 1], "params") == 0 || std::strcmp(argv[i + 1], "type") == 0 ||
                                                     std::strcmp(argv[i + 1], "hardware") == 0))
            return scaffold_struct(argc, argv);
        else if (std::strcmp(argv[i], "--kind") == 0 && std::strcmp(argv[i + 1], "adapter") == 0)
            return scaffold_adapter(argc, argv);
    std::string name, kind, root, period_arg;
    std::vector<ScaffoldPort> inputs, outputs, resources, inouts, emergencies;
    std::vector<std::pair<std::string, std::string>> watchdog_args;  // port, duration as given
    bool as_class = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        std::vector<ScaffoldPort>* ports = a == "--input" ? &inputs : a == "--output" ? &outputs : a == "--resource" ? &resources
                                           : a == "--inout" ? &inouts : a == "--emergency" ? &emergencies : nullptr;
        if (ports && i + 1 < argc) {
            // <port>[=<type>][:<role>]: neither a port's name nor a type ID has a ':'; a C++ name's '::' is not a role
            const std::string v = argv[++i];
            auto colon = v.rfind(':');
            if (colon != std::string::npos && colon > 0 && v[colon - 1] == ':') colon = std::string::npos;
            const std::string head = v.substr(0, colon);
            const auto eq = head.find('=');
            ScaffoldPort port{head.substr(0, eq), eq == std::string::npos ? "" : head.substr(eq + 1),
                              colon == std::string::npos ? "" : v.substr(colon + 1)};
            if (!is_identifier(port.name)) {
                std::fprintf(stderr, "fw scaffold: '%s' cannot be a port's name: letters, digits and _, not starting with a digit\n", port.name.c_str());
                return 1;
            }
            const bool role_ok = colon == std::string::npos ||
                                 (ports == &inputs && (port.role == "trigger" || port.role == "latest" || port.role == "sync")) ||
                                 (ports == &outputs && port.role == "device") ||
                                 (ports == &resources && (port.role == "read" || port.role == "write"));
            if (!role_ok) {
                std::fprintf(stderr, "fw scaffold: '%s' of %s: %s\n", port.role.c_str(), port.name.c_str(),
                             ports == &inputs      ? "an input is trigger, latest or sync"
                             : ports == &resources ? "a resource is read or write"
                             : ports == &outputs   ? "an output is :device when it writes a device, else it says nothing"
                                                   : "only an input, an output or a resource says how it is used");
                return 1;
            }
            // Unique within the block, whatever their kind (register.hpp checks it too, in a harder message)
            for (const auto* list : {&inputs, &outputs, &resources, &inouts, &emergencies})
                if (std::any_of(list->begin(), list->end(), [&](const ScaffoldPort& p) { return p.name == port.name; })) {
                    std::fprintf(stderr, "fw scaffold: port '%s' is given twice: a block's ports have names of their own\n", port.name.c_str());
                    return 1;
                }
            ports->push_back(std::move(port));
        } else if (a == "--watchdog" && i + 1 < argc) {  // <port>=<duration>: of an algorithm that writes a device (§4.7)
            const std::string v = argv[++i];
            const auto eq = v.find('=');
            if (eq == std::string::npos || eq == 0) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s: give the command port and its time, as cmd=200ms\n", v.c_str());
                return 1;
            }
            watchdog_args.push_back({v.substr(0, eq), v.substr(eq + 1)});
        } else if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--period" && i + 1 < argc) {
            period_arg = argv[++i];
        } else if (a == "--class") {
            as_class = true;
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else {
            return usage();
        }
    }
    const bool bt = kind == "bt_action" || kind == "bt_stateful" || kind == "bt_condition";
    const bool device = kind == "device";
    // An algorithm that writes a device (an actuator, §4.7): one of its outputs is :device
    const bool actuator = std::any_of(outputs.begin(), outputs.end(), [](const ScaffoldPort& p) { return p.role == "device"; });
    if (name.empty() || (kind != "algorithm" && kind != "driver" && !device && !bt)) return usage();
    if (actuator && kind != "algorithm") {
        std::fprintf(stderr, "fw scaffold: :device is an algorithm's output, one that writes a device (§4.7)\n");
        return 1;
    }
    if (!is_identifier(name)) {
        std::fprintf(stderr, "fw scaffold: '%s' cannot be a block's name: it is a C++ name (letters, digits and _, not starting with a digit)\n", name.c_str());
        return 1;
    }
    const std::string period = period_arg.empty() ? "" : chrono_period(period_arg);
    if (!period_arg.empty() && period.empty()) {
        std::fprintf(stderr, "fw scaffold: --period %s: a whole number above 0 and ns, us, ms or s, as 100ms\n", period_arg.c_str());
        return 1;
    }
    if (!actuator && (!emergencies.empty() || !watchdog_args.empty())) {
        std::fprintf(stderr, "fw scaffold: --emergency and --watchdog stop what writes a device: give the output it writes "
                             "as --output <port>=<type>:device (§4.7)\n");
        return 1;
    }
    std::vector<std::pair<std::string, std::string>> watchdogs;  // port, std::chrono expression
    if (actuator) {
        if (!period.empty() || as_class) {
            std::fprintf(stderr, "fw scaffold: %s: an algorithm that writes a device is always a class, run by its commands (§4.7)\n",
                         !period.empty() ? "--period" : "--class");
            return 1;
        }
        if (emergencies.size() > 1) {
            std::fprintf(stderr, "fw scaffold: one --emergency port ('%s' is a second)\n", emergencies[1].name.c_str());
            return 1;
        }
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:sync: an algorithm that writes a device has trigger or latest inputs (§4.7)\n", w->name.c_str());
            return 1;
        }
        if (std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role != "latest"; })) {
            std::fprintf(stderr, "fw scaffold: an algorithm that writes a device needs a command: an --input that is not :latest\n");
            return 1;
        }
        for (const auto& [port, d] : watchdog_args) {
            const auto c = std::find_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.name == port; });
            if (c == inputs.end() || c->role == "latest") {
                std::fprintf(stderr, "fw scaffold: --watchdog %s: watches a command, an --input that is not :latest\n", port.c_str());
                return 1;
            }
            const std::string chrono = chrono_period(d);
            if (chrono.empty()) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s=%s: a whole number above 0 and ns, us, ms or s, as 200ms\n",
                             port.c_str(), d.c_str());
                return 1;
            }
            if (std::any_of(watchdogs.begin(), watchdogs.end(), [&](const auto& w) { return w.first == port; })) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s is given twice\n", port.c_str());
                return 1;
            }
            watchdogs.push_back({port, chrono});
        }
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each command has its handler
        for (auto& e : emergencies)
            if (!e.role.empty()) {
                std::fprintf(stderr, "fw scaffold: --emergency %s: it is a trigger port; give no role\n", e.name.c_str());
                return 1;
            }
    }
    if (device) {
        if (as_class) {
            std::fprintf(stderr, "fw scaffold: --class: a device is always a class (§4.7)\n");
            return 1;
        }
        if (!resources.empty()) {
            std::fprintf(stderr, "fw scaffold: a device has no resources ('%s'): it holds its connection itself (§4.7)\n",
                         resources[0].name.c_str());
            return 1;
        }
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:sync: what a device writes is a trigger input; its parameters are latest (§4.7)\n",
                         w->name.c_str());
            return 1;
        }
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each is something it writes
        if (outputs.empty() && std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "trigger"; })) {
            std::fprintf(stderr, "fw scaffold: a device reads (--output), writes (an --input that is not :latest), or both (§4.7)\n");
            return 1;
        }
        if (!period.empty() && outputs.empty()) {
            std::fprintf(stderr, "fw scaffold: --period is how often a device reads; it needs an --output (§4.7)\n");
            return 1;
        }
    }
    if (!bt && !inouts.empty()) {
        std::fprintf(stderr, "fw scaffold: --inout is a BT leaf's port (fw::InOut, §4.13); --kind bt_action or bt_stateful\n");
        return 1;
    }
    if (kind == "bt_condition" && (!outputs.empty() || !inouts.empty())) {
        std::fprintf(stderr, "fw scaffold: a condition writes nothing ('%s'); a leaf that writes is a bt_action\n",
                     (!outputs.empty() ? outputs : inouts)[0].name.c_str());
        return 1;
    }
    if (bt) {
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return !p.role.empty() && p.role != "latest"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:%s: a BT leaf's inputs are latest; its tree ticks it, not its data (§4.13)\n", w->name.c_str(), w->role.c_str());
            return 1;
        }
        if (!period.empty()) {
            std::fprintf(stderr, "fw scaffold: --period: a BT leaf is ticked by its tree (§4.13)\n");
            return 1;
        }
        if (const auto w = std::find_if(resources.begin(), resources.end(), [](const ScaffoldPort& p) { return p.role == "write"; });
            kind == "bt_condition" && w != resources.end()) {
            std::fprintf(stderr, "fw scaffold: a condition writes nothing ('%s'); a leaf that writes is a bt_action\n", w->name.c_str());
            return 1;
        }
    }
    for (const char* reserved : {"name", "child", "children"})
        for (const auto* list : {&inputs, &outputs, &inouts})
            if (bt && std::any_of(list->begin(), list->end(), [&](const ScaffoldPort& p) { return p.name == reserved; })) {
                std::fprintf(stderr, "fw scaffold: '%s' is a reserved word of tree files and cannot be a BT leaf's port\n", reserved);
                return 1;
            }
    const bool driver = kind == "driver";
    if (driver && as_class) {
        std::fprintf(stderr, "fw scaffold: a driver is a function; --class is for an algorithm\n");
        return 1;
    }
    if (driver && !resources.empty()) {
        std::fprintf(stderr, "fw scaffold: a driver has no resources ('%s')\n", resources[0].name.c_str());
        return 1;
    }
    if (driver && (inputs.size() > 1 || (inputs.size() == 1 && inputs[0].name != "params"))) {
        const auto wrong = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.name != "params"; });
        std::fprintf(stderr, "fw scaffold: a driver's only input is 'params', not '%s'\n", wrong->name.c_str());
        return 1;
    }
    if (driver && !inputs.empty() && !inputs[0].role.empty()) {
        std::fprintf(stderr, "fw scaffold: a driver's params are not trigger, latest or sync: it reads them when it wants\n");
        return 1;
    }
    if (kind == "algorithm" && !actuator) {  // one that writes a device was checked above: a class run by its commands
        // What starts it (§4.1): the registration's rules, said before a file is written
        auto count = [&](const char* role) {
            return std::count_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.role == role; });
        };
        const auto syncs = count("sync"), unset = count("");
        if (syncs == 1) {
            std::fprintf(stderr, "fw scaffold: a sync input is paired with another by time stamp: give two or more, or make it trigger\n");
            return 1;
        }
        // Not given: the only input triggers it; in a class each input does
        const auto triggers = count("trigger") + (as_class || inputs.size() == 1 ? unset : 0);
        const auto sources = triggers + (syncs > 0 ? 1 : 0) + (period.empty() ? 0 : 1);
        if (as_class && sources == 0) {
            std::fprintf(stderr, "fw scaffold: --class gives each --input a handler, and there is none to start it: a trigger or sync input, or --period\n");
            return 1;
        }
        if (!as_class && sources > 1) {
            std::fprintf(stderr, "fw scaffold: %ld things start it (trigger inputs, a sync group, --period): a function has one; --class gives each a handler\n",
                         static_cast<long>(sources));
            return 1;
        }
        if (!as_class && !period.empty() && unset > 0) {
            std::fprintf(stderr, "fw scaffold: --period starts an algorithm that no input starts: give its inputs :latest\n");
            return 1;
        }
        if (as_class) {
            for (const auto& [fn, taken] : {std::pair<const char*, bool>{"synced", syncs > 0}, {"period", !period.empty()}})
                if (const auto w = std::find_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) {
                        return p.name == fn && (p.role.empty() || p.role == "trigger"); });
                    taken && w != inputs.end()) {
                    std::fprintf(stderr, "fw scaffold: the handler on_%s is the %s's; the input '%s' needs another name\n", fn,
                                 syncs > 0 && std::string(fn) == "synced" ? "sync group" : "timer", w->name.c_str());
                    return 1;
                }
        }
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    // This project's own types (fw types): the header that declares one is included. What could not be read leaves
    // those types unknown, which does not compile, so it is not an error here.
    ScaffoldTypes types;
    std::vector<std::string> unread;
    for (const auto& r : collect_types(root, unread))
        if (r.source == "package" && !r.header.empty() && !r.cpp.empty()) types.own[r.id] = {r.cpp, r.header};
    const fs::path file =
        fs::path(root) / (driver ? "drivers" : device ? "devices" : "algorithms") / name / (name + ".cpp");
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    fs::create_directories(file.parent_path(), ec);
    const std::optional<ScaffoldPort> emergency = emergencies.empty() ? std::nullopt : std::optional<ScaffoldPort>(emergencies[0]);
    std::string text = bt         ? bt_scaffold_text(name, kind, as_class, inputs, inouts, outputs, resources, types)
                       : actuator ? actuator_scaffold_text(name, inputs, outputs, emergency, watchdogs, resources, types)
                       : device   ? device_scaffold_text(name, inputs, outputs, period, types)
                                  : scaffold_text(name, driver, as_class, inputs, outputs, resources, period, types);
    // The packages its types come from: added to the build's two files; the file says what it needs only when they
    // could not be
    BuildNeeds needs;
    if (!types.ros_packages.empty()) {
        needs = add_build_needs(root, types);
        if (needs.left.empty()) {
            const std::string said = ros_needs(types);
            if (const auto at = text.find(said); at != std::string::npos) text.erase(at, said.size());
        }
    }
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    if (device && !outputs.empty() && period.empty())
        std::printf("fw scaffold: it has no PERIOD: the graph says how often it reads (period:), or it runs in a group\n");
    for (const auto& a : needs.added) std::printf("fw scaffold: %s\n", a.c_str());
    for (const auto& l : needs.left) std::printf("fw scaffold: %s\n", l.c_str());
    return 0;
}
}  // namespace fw_cli
