// fw_spec 1.0 (block editor plan, docs/plans/2026-11-30-plan-block-editor-spec.md): what fw scaffold makes, read
// from its flags or from a spec into one request, which one generator writes from (BE4). What this fw cannot write
// yet is refused when the spec is read, never dropped (BE2).
#pragma once

#include <array>

#include "cli.hpp"

namespace fw_cli {
// A port as fw scaffold writes it. role: an input's trigger / latest / sync, an output's device, a resource's read /
// write; empty when it was not given. path: where a spec has it (a JSON pointer), empty from flags.
struct ScaffoldPort {
    std::string name, type;
    std::string role;
    std::string path;
};

// A block (algorithm, driver, device, bt_*), from fw scaffold's flags or from a spec
struct BlockRequest {
    bool from_spec = false;
    std::string name, kind, root;
    std::string period_arg;   // --period as given (100ms); empty: none
    std::string period_cpp;   // a spec's period (or a driver's hints.loop_period) as a std::chrono expression
    std::string period_path;
    std::vector<ScaffoldPort> inputs, outputs, resources, inouts, emergencies;
    std::vector<std::array<std::string, 3>> watchdogs;  // port; flags: the duration as given, a spec: its std::chrono
                                                        // expression; path
    bool as_class = false;    // --class, or a spec's form: class
    std::string form;         // a spec's form as written; empty when it was not given
    std::string file;         // a spec's file as written: it must be where fw writes it (spec §7.12)
};

// A struct (params, type, hardware), from fw scaffold's flags or from a spec
struct StructField {
    std::string name, type;  // type as the flags name it: bool, int, double or string
    std::string value;       // its default (params) or first value (type) as a C++ literal; empty: none
    std::string unit;        // hardware: a number's unit
    std::string path;
};
struct StructRequest {
    bool from_spec = false;
    std::string name, kind, root;
    std::string to, to_path;  // a type's .msg: --to, or a spec's wire
    std::vector<StructField> fields;
    std::string ns, id, file;  // a spec's namespace, ID and file as written: each must be what fw writes
};

// What checking a request found, and what fw derives from it (fw spec check). A request that cannot be written has
// a problem: where in the spec, and why.
struct SpecResult {
    std::string path, problem;
    std::string file;                   // the file it writes, relative to the project
    std::vector<std::string> packages;  // the ROS packages it needs
    bool actuator = false;              // it writes a device (§4.7)
    std::string forced_by;              // why it is a class, when a rule makes it one
};

// printf into a string
std::string fmt(const char* format, ...) __attribute__((format(printf, 1, 2)));

// scaffold.cpp: a block's checks and file. write: false only checks, for fw spec check.
std::string chrono_period(const std::string& v);
int scaffold_block(BlockRequest& r, bool write, SpecResult& out);

// scaffold_struct.cpp
std::string field_literal(const std::string& type, const std::string& v, std::string& why);
int scaffold_struct_request(StructRequest& r, bool write, SpecResult& out);

// spec.cpp
std::string chrono_of_ns(long long ns);
int scaffold_spec(int argc, char** argv);
int spec(int argc, char** argv);
}  // namespace fw_cli
