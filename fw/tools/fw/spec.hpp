// fw_spec 1.4 (docs/plans/2026-11-30-plan-block-editor-spec.md): what fw scaffold makes, read
// from its flags or from a spec into one request, which one generator writes from. What this fw cannot write
// yet is refused when the spec is read, never dropped.
#pragma once

#include <array>
#include <set>

#include "cli.hpp"
#include "source_text.hpp"

namespace fw_cli {
// A port as fw scaffold writes it. role: an input's trigger / latest / sync, an output's device, a resource's read /
// write; empty when it was not given. path: where a spec has it (a JSON pointer), empty from flags.
struct ScaffoldPort {
    std::string name, type;
    std::string cpp;  // a spec's spelling of the type ({"cpp"}), written as it is; empty: fw's
    std::string role;
    std::string path;
    // Its options, written in its tuple as given: QUEUE(n, policy), MAX_WAIT(t) (a std::chrono
    // expression, fw::unbounded or C++), INIT(v) (C++), STREAM(n), a read resource's NONBLOCKING
    std::string queue_depth, queue_policy, max_wait, init, stream;
    bool nonblocking = false;
    // A latest input that the one handler of a function or of operator() takes as fw::Optional
    bool optional = false;
    // A filesystem plugin's write port's COALESCE, its output's GUARANTEED
    bool coalesce = false, guaranteed = false;
};
// A port with no options (an aggregate's missing members would be a -Wextra warning)
inline ScaffoldPort scaffold_port(std::string name, std::string type, std::string role, std::string path) {
    ScaffoldPort p;
    p.name = std::move(name);
    p.type = std::move(type);
    p.role = std::move(role);
    p.path = std::move(path);
    return p;
}

// A call port (CALLS) or a serve port (SERVES), as fw scaffold writes it. srv: the service's
// type ID, a .srv's (<package>/srv/<Name>); max_inflight and timeout (a call's): as written, empty when not given
struct CallPort {
    std::string name, srv;
    std::string srv_cpp;  // a spec's spelling of it: a service struct of the project's own has no ID
    std::string max_inflight, timeout;
    std::string path;
};
// A block's OPTIONS(...): each as written, empty or false when not given
struct SpecOptions {
    std::string threads, sync_slop,
        max_wait;  // THREADS(n), SYNC_SLOP(t), MAX_WAIT(t): a number, C++ (std::chrono, fw::unbounded)
    bool reentrant = false, restart_process = false, sync_exact = false;
    bool given = false;
    bool any() const {
        return !threads.empty() || !sync_slop.empty() || !max_wait.empty() || reentrant || restart_process ||
               sync_exact;
    }
};

// A spec as fw reads it or derives it, in the parts this fw reads: fw spec check's spec and
// fw spec show's, written by spec_json, so that the two can be compared
struct ViewType {
    std::string id, cpp;  // cpp: the file's spelling, when it is not the one fw writes for id
};
struct ViewPort {
    std::string name;
    ViewType type;
    std::string role;      // an input's trigger / latest / sync / inout, a resource's read / write; empty: not given
    bool device = false;   // an output SAFE_STOP sends
    std::string watchdog;  // a command's WATCHDOG: a std::chrono expression, or C++ as written
    // Its options, as on ScaffoldPort
    std::string queue_depth, queue_policy, max_wait, init, stream;
    bool nonblocking = false, optional = false;
    bool coalesce = false, guaranteed = false;  // a filesystem plugin's
};
// A port a handler uses: a latest input (optional: its parameter is fw::Optional<const T&>), an inout port, a resource
struct ViewUse {
    std::string port;
    bool optional = false;
    bool has_optional = false;  // a spec's: it says optional
    std::string path;
};
struct ViewHandler {
    std::string kind, method;
    std::vector<std::string> triggers, emits;
    std::vector<ViewUse> uses;
    std::string period;     // a period handler's: a std::chrono expression, or C++ as written
    bool catchup = false;   // a period handler's catchup: a missed period is run, not skipped
    std::string timeout;    // a sync_timeout handler's SYNC_TIMEOUT(t, ...)
    std::string sync_slop;  // a sync handler's own SYNC_SLOP(t) and SYNC_EXACT; neither: the block's OPTIONS
    bool sync_exact = false;
    std::string max_wait;     // a data, sync, reply or serve handler's MAX_WAIT(t): std::chrono, fw::unbounded or C++
    std::string call, serve;  // a reply handler's call port, a serve handler's serve port
    // A spec's handler: what it leaves out is none, but a method it does not name is fw's, and a sync handler with no
    // triggers pairs every sync input that no other one names
    bool has_method = false, has_triggers = false;
    std::string path;
};
struct ViewField {
    std::string name;
    ViewType type;      // id: a FieldType (int32, float64[9], ekf_nav/Pose); cpp: the file's spelling
    std::string value;  // the default (params) or first value (type): a C++ initializer; empty: none
    std::string unit;
    // A parameter's options: RANGE(min, max) as JSON numbers, DESC's and KEY's text, its GROUP
    std::string min, max, desc, key, group;
};
// A .msg's constant: `type NAME=value`; value as JSON writes it (a number, true / false, a
// string)
struct MsgConstant {
    std::string name, type, value;
    std::string path;
};
// A FW_PARAMS GROUP's name and options
struct ViewGroup {
    std::string name;
    std::string persist = "ask";   // PERSIST(ask | never)
    bool apply_immediate = false;  // APPLY(immediate)
    std::string path;
};
struct ViewCall {
    std::string name;
    ViewType srv;
    std::string max_inflight, timeout;  // a call's
};
struct SpecView {
    std::string kind, name, file, form, ns, id;
    std::vector<ViewPort> inputs, outputs, resources;
    std::vector<ViewCall> calls, serves;
    SpecOptions options;
    ViewType srv;          // a ROS service's
    std::string on_error;  // ROS_SERVICE_IN's function for a call that does not end ok
    std::string prefix;    // a filesystem plugin's; its PARAMS(T) is params
    bool one_instance = false;
    std::string function;  // a file validator's
    std::vector<ViewHandler> handlers;
    bool handlers_given = false;      // the spec has the key, if only for none
    std::string period, loop_period;  // std::chrono expressions, or C++ as written
    bool period_catchup = false;
    ViewType params, wire;
    std::vector<ViewField> fields;
    std::vector<ViewField> request, response;  // a service's nested Request and Response structs
    std::vector<ViewGroup> groups;             // a params struct's
    // A type's VIEW(msg, &fn), FW_COW_TYPE, FW_TILE_TYPE (checked) or FW_TILE_UNCHECKED, fw_save / fw_load; an enum's
    // values
    ViewType view_msg;
    std::string view_fn, tile;
    bool cow = false, store = false;
    std::vector<std::string> values;
    std::vector<MsgConstant> constants;  // a msg's; its fields' types are as .msg writes them
};

// A block (algorithm, driver, device, bt_*), from fw scaffold's flags or from a spec
struct BlockRequest {
    bool from_spec = false;
    std::string name, kind, root;
    std::string period_arg;  // --period as given (100ms); empty: none
    std::string period_cpp;  // a spec's period (or a driver's hints.loop_period) as a std::chrono expression
    std::string period_path;
    bool period_catchup = false;  // a spec's PERIOD(t, catchup), or its period handler's
    std::vector<ScaffoldPort> inputs, outputs, resources, inouts, emergencies;
    std::vector<CallPort> calls, serves;  // a spec's
    std::string srv, srv_path, on_error;  // a ROS service's .srv, and ROS_SERVICE_IN's function for a call that fails
    // A filesystem plugin's PREFIX, ONE_INSTANCE and PARAMS(T); its inputs are its write ports
    std::string prefix, prefix_path, plugin_params, plugin_params_cpp, plugin_params_path;
    bool one_instance = false;
    SpecOptions options;
    std::string options_path;
    std::vector<std::array<std::string, 3>> watchdogs;  // port; flags: the duration as given, a spec: its std::chrono
                                                        // expression; path
    bool as_class = false;                              // --class, or a spec's form: class
    std::string form;                                   // a spec's form as written; empty when it was not given
    std::string file;                                   // a spec's file as written: it must be where fw writes it
    // A spec's handlers as given; scaffold_block puts in their place the ones fw writes: these, and fw's own for each
    // start source none of them takes
    std::vector<ViewHandler> handlers;
    bool handlers_given = false;
    bool handlers_resolved = false;  // handlers holds the ones fw writes: set by scaffold_block
    bool call_operator = false;      // a class whose one handler is operator(): set by scaffold_block
    bool json_out = false;  // fw scaffold --spec --json: silence stdout prose and fill SpecResult::wrote/added/left
    bool edit_mode =
        false;  // fw spec check --edit / fw spec apply: allow existing target file and files with several registrations
    std::string edit_file;                             // target relative file path when edit_mode is true
    std::map<std::string, std::string> unsaved_files;  // fw spec check --stdin-files
};

// A struct (params, type, hardware), from fw scaffold's flags or from a spec
struct StructField {
    std::string name;
    std::string type;   // a FieldType: int32, float64[9], ekf_nav/Pose; the flags give bool, int32, float64, string
    std::string cpp;    // a spec's spelling of it, written as it is: double[9] (a C array); empty: fw's
    std::string value;  // its default (params) or first value (type) as a C++ initializer; empty: none
    std::string unit;   // a number's unit (hardware: one of fw/units.hpp)
    std::string path;
    // RANGE(min, max) as JSON numbers, DESC's and KEY's text, its GROUP's name
    std::string min, max, desc, key, group;
};
struct StructRequest {
    bool from_spec = false;
    std::string name, kind, root;
    std::string to, to_path;  // a type's .msg: --to, or a spec's wire
    std::vector<StructField> fields;
    std::vector<StructField> request, response;  // a service's Request and Response structs
    std::string ns, id, file;       // a spec's namespace, ID and file as written: each must be what fw writes
    std::string function;           // a file validator's
    std::vector<ViewGroup> groups;  // a params struct's GROUPs as given; scaffold_struct_request lists each
    // A type's view (its .msg's ID, and its function: as given, then ns::fn), cow, tile, store; an enum's values
    std::string view_msg, view_fn, view_path, tile;
    bool cow = false, store = false;
    std::vector<std::string> values;
    std::vector<MsgConstant> constants;  // a msg's
    bool json_out = false;               // fw scaffold --spec --json
    bool edit_mode = false;              // fw spec check --edit / fw spec apply: allow existing target file
    std::string edit_file;               // target relative file path when edit_mode is true
    std::map<std::string, std::string> unsaved_files;  // fw spec check --stdin-files
};

// What checking a request found, and what fw derives from it (fw spec check). A request that cannot be written has
// a problem: where in the spec, and why.
struct SpecResult {
    std::string path, problem;
    std::string file;                     // the file it writes, relative to the project
    std::vector<std::string> more_files;  // and the others: a type's .cpp for its view and store
    std::vector<std::string> packages;    // the ROS packages it needs
    std::vector<std::pair<std::string, std::string>> fw_packages;  // and the fw packages: {cmake_package, cmake_target}
    bool actuator = false;                                         // it writes a device
    std::string forced_by;                                         // why it is a class, when a rule makes it one
    // Each function or member function fw writes: its name and its signature as written
    std::vector<std::pair<std::string, std::string>> signatures;
    // What may not build: a type fw cannot name or find the header of. Where, and why.
    std::vector<std::pair<std::string, std::string>> warnings;
    // Generated file texts ({relative path, content}) for derived.files preview
    std::vector<std::pair<std::string, std::string>> files;
    // Written relative files and build changes, for fw scaffold --spec --json
    std::vector<std::string> wrote, added, left;
    // What the scaffolded block links besides its packages' targets (for --edits): fw::ros, fw's own libraries
    bool ros_build = false;
    std::vector<std::string> fw_libraries;
};

// A FieldType: bool, string, int8..int64, uint8..uint64, float32, float64, a type ID; then [] (a list) or
// [N] (N of them), applied left to right: float64[3][] is a list of 3 float64s
struct FieldShape {
    std::string base;
    std::vector<std::string> dims;  // "" for [], "N" for [N]
    bool number() const;            // the base is a number
    bool scalar() const;            // the base is a number, bool or string
};
bool field_shape(const std::string& type, FieldShape& out, std::string& why);
// Its C++ as fw writes it: int, std::vector<std::array<double, 3>>; a type ID through types (its header, its package)
std::string field_cpp(const FieldShape& f, ScaffoldTypes& types);
// A member's declaration: double cov[9] for a C array's spelling (double[9]), else <cpp> <name>
std::string member_declaration(const std::string& cpp, const std::string& name);
// The FieldType of a C++ spelling, as fw spec show and check read one: int -> int32, std::vector<float> -> float32[],
// double[9] -> float64[9]; a type through id_of; empty when it has none (long, std::size_t: only C++)
std::string field_type_of(const std::string& spelling, const std::function<std::string(const std::string&)>& id_of);
// A .msg's grammar (rosidl's rules): a field's type (bool .. uint64, string, string<=N,
// <Name> of this package or <package>/<Name>, then [], [N] or [<=N]); the package another message comes from
// (empty: none, or this one); a field's, a constant's and a message's name
bool msg_field_type(const std::string& type, const std::string& own, std::string& package, std::string& why);
bool msg_field_name(const std::string& name);
bool msg_constant_name(const std::string& name);
bool msg_name(const std::string& name);
// A primitive type a constant may have, and its value as a .msg writes it (a JSON literal: its text); empty and why
// when it is not one
std::string msg_constant_value(const std::string& type, const std::string& json, bool quoted, std::string& why);
// A JSON number's text (RANGE's bounds)
bool json_number(const std::string& v);
// The first value fw gives a member that has none: 0, false, {} for N of them; none for the rest
std::string zero_value(const StructField& f);

// printf into a string
std::string fmt(const char* format, ...) __attribute__((format(printf, 1, 2)));

// scaffold_block.cpp: a block's checks and file. write: false only checks, for fw spec check.
// A .msg type ID fw types does not list: fw writes its C++ name and #include all the same, and only the build finds
// out whether its package has it (a misspelled name, a package not built). This project's own message in msg/ is
// not one: rosidl builds it
bool unlisted_message(const std::string& id, const std::set<std::string>& listed, const std::string& root);
// A scaffold's warnings on stderr, as it writes: a spec's with the JSON pointer of what they are about; the flags'
// without it (their ports have no pointer, and each message names its type or port)
void print_warnings(const SpecResult& out, bool from_spec);
// Why a request cannot be written: said to the flags in their words, or to a spec at its place in it and in its own
// (message empty: the flags'). Returns false
bool refuse(bool from_spec, bool write, SpecResult& out, const std::string& path, const std::string& flag,
            const std::string& message);
std::string chrono_period(const std::string& v);
int scaffold_block(BlockRequest& r, bool write, SpecResult& out);

// scaffold_struct.cpp
std::string field_literal(const std::string& type, const std::string& v, std::string& why);
int scaffold_struct_request(StructRequest& r, bool write, SpecResult& out);

// spec.cpp
bool is_block_kind(const std::string& kind);  // it registers a block; the others are structures, messages, validators
bool is_bt_kind(const std::string& kind);     // a leaf of a behavior tree
std::string chrono_of_ns(long long ns);
// The handlers a block of this kind may have (register.hpp, device.hpp), in fw's order; actuator: it writes a device
std::vector<std::string> handler_kinds(const std::string& block_kind, bool actuator);
// Whether a handler of this kind may use a call port
bool may_call(const std::string& handler_kind);
// Whether the two are for the same thing: of one kind and, where a block may have several, of the same port
bool same_source(const ViewHandler& a, const ViewHandler& b);
// The handlers fw writes for a block of its own: one per trigger input, one for the sync inputs that no handler of r
// pairs, the period's, a device's read, write, open and close, an actuator's emergency and SAFE_STOP, a BT leaf's tick
// or start / running / halted
std::vector<ViewHandler> derived_handlers(const BlockRequest& r, bool actuator, const std::string& period);
// A handler's member function when a spec does not name it, as derived_handlers names it. one_group: the block has one
// sync group; the handlers of several are named after their inputs
std::string handler_method(const std::string& block_kind, const ViewHandler& h, bool one_group = true);
// The sync inputs that no sync handler of r names, in their order
std::vector<std::string> unpaired_syncs(const BlockRequest& r);
// What operator() does, as a handler with the name fw gives one: its start, every use and every output
ViewHandler operator_as_handler(const SpecView& v);
SpecView block_view(const BlockRequest& r, const SpecResult& out);
SpecView struct_view(const StructRequest& r, const SpecResult& out, const std::string& pkg);
std::string spec_json(const SpecView& v);
std::string handler_json(const ViewHandler& h);  // one of its handlers
// A std::chrono expression or literal (20ms) in ns; otherwise {"cpp": ...}
std::string duration_json(const std::string& chrono);
int scaffold_spec(int argc, char** argv);
int spec(int argc, char** argv);

// spec_show.cpp: a spec from the source (fw spec show, fw spec list). files: the unsaved
// text of a file, by its path from the project's root
struct ClauseSpan {
    std::string word;
    SourceSpan span;
    std::vector<SourceSpan> args;
};
struct Shown {
    std::string kind, name, file;
    int line = 0, col = 0;
    bool readable = false;
    int built = -1;    // fw spec list: a block in the project's manifest (1) or not (0); -1: not a block
    std::string spec;  // JSON, when readable
    SpecView view;     // structured view, when readable
    std::string why;
    std::vector<std::pair<std::string, std::pair<int, int>>> where;  // a path in the spec, and its line and column
    SourceSpan reg_span;                      // whole registration macro (or .msg file) byte span
    SourceSpan second_reg_span;               // second macro span for service (Response)
    std::vector<ClauseSpan> clauses;          // top-level registration clauses in file order
    std::map<std::string, SourceSpan> spans;  // JSON pointer -> exact byte span in source
};
std::vector<Shown> show_file(const std::string& root, const std::string& rel, const std::string& text,
                             const std::map<std::string, std::string>& unsaved = {});
std::vector<Shown> list_project(const std::string& root, const std::map<std::string, std::string>& files);
std::string shown_json(const Shown& s, bool with_spec);
// fw spec show <file>[#<name>] and fw spec list: what they print (spec() reads their options)
int spec_show(const std::string& target, bool json, bool stdin_files, const std::string& root);
int spec_list(bool json, bool stdin_files, const std::string& root);

// spec_apply.cpp: which kind of edit a changed spec is, and the partial rewrite of its source
struct RenamePair {
    std::string from, to;
};
struct TextEdit {
    std::string file;
    TextPos start, end;
    std::string text;
};
struct FileCreate {
    std::string file, text;
};
struct ApplyTodo {
    std::string file;
    int line = 0;
    std::string message;
};
struct ApplyProblem {
    std::string severity = "error";
    std::string path, message;
};
struct EditPlan {
    std::string level = "auto";  // "auto" | "listed" | "refused"
    std::vector<TextEdit> edits;
    std::vector<FileCreate> creates;
    std::vector<RenamePair> port_renames, field_renames;
    // Per-graph matching instance names (and fs_plugin prefix) for editor *.graph.layout.json sync
    std::map<std::string, std::vector<std::string>> rename_instances;
    std::string rename_prefix;
    std::vector<ApplyTodo> todo;
    std::vector<std::string> added;
    std::vector<std::string> unmodified_notes;
    std::vector<ApplyProblem> problems;
};
// A refused plan has no edits, only problems: where in the spec, and why
void refuse(EditPlan& plan, const std::string& path, const std::string& message);
// Adds the edits of one file, whose text this is; false: the plan is refused, for they overlap
bool add_edits(EditPlan& plan, const std::string& rel, const std::string& text, std::vector<RawEdit>& edits);
// One edit for what is between the common start and the common end of the two texts
TextEdit diff_to_edit(const std::string& rel, const std::string& before, const std::string& after);
// Resolve <file>[#<name>] against project root + unsaved files and load its single Shown registration.
bool load_edit_target(const std::string& root, const std::string& target,
                      const std::map<std::string, std::string>& unsaved, Shown& out, std::string& rel_file,
                      std::string& file_text, std::string& why);
// The request is of what rel_file has (shown): checked and written there. What it does not name keeps its name.
void edit_in_place(const Shown& shown, const std::string& rel_file, BlockRequest& block, StructRequest& structure);
// Classify an edit (old_shown -> new_view): auto, listed or refused; is_noop: both say the same.
void classify_edit(const Shown& old_shown, const std::string& file_text, const SpecView& new_view,
                   const std::vector<RenamePair>& renames, EditPlan& plan, bool& is_noop);
// The edits of fw spec apply: none for a spec that says the same, a refusal, or partial rewrites and renames
EditPlan plan_spec_apply(const std::string& root, const Shown& old_shown, const std::string& file_text,
                         const SpecView& new_view, const std::vector<RenamePair>& renames,
                         const std::map<std::string, std::string>& unsaved);
// spec_rename.cpp: renames a port or a field in every *.graph.yaml, *.tree.yaml and config:// file that names it
bool validate_and_record_renames(const SpecView& old_v, const SpecView& new_view,
                                 const std::vector<RenamePair>& renames, EditPlan& plan);
void plan_cross_file_renames(const std::string& root, const Shown& old_shown, const SpecView& new_view,
                             const std::map<std::string, std::string>& unsaved, EditPlan& plan);
std::string apply_plan_json(const EditPlan& plan);
std::string todos_json(const std::vector<ApplyTodo>& todos);
// Shared spec parser helper (spec.cpp -> spec_apply.cpp)
bool parse_spec_node(const Json& doc, BlockRequest& block, StructRequest& structure, bool& is_block, SpecResult& out);
int spec_apply(const std::string& target, bool json, bool stdin_files, bool edits_only,
               const std::vector<RenamePair>& cli_renames, const std::string& root);
}  // namespace fw_cli
