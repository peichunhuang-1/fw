// URI connections: each (URI, box) becomes a filesystem plugin instance in that box, and the connection
// then starts at one of its outputs, or ends at one of its write ports (a connection into the URI) or serve ports
// (a call into it). Done once when the container is created, so validation, configure and fw check
// all see the same graph.
#include <algorithm>
#include <deque>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "fw/data_file.hpp"
#include "fw/registry.hpp"
#include "fw/robot_hardware.hpp"
#include "fw/subgraph_file.hpp"
#include "fw/runtime_dir.hpp"
#include "model.hpp"

namespace fw::internal {

namespace fs = std::filesystem;

namespace {

struct Uri {
    std::string prefix, path, fragment, port;
    std::string text() const { return prefix + "://" + path + (fragment.empty() ? "" : "#" + fragment); }
};

// prefix://path[#fragment][:port]; why it is not one, or empty
std::string parse_uri(const std::string& s, Uri& u) {
    const auto sep = s.find("://");
    u.prefix = s.substr(0, sep);
    std::string rest = s.substr(sep + 3);
    if (const auto c = rest.rfind(':'); c != std::string::npos) {
        u.port = rest.substr(c + 1);
        rest = rest.substr(0, c);
        if (u.port.empty()) return "nothing after ':' (uri:port names a port of the plugin)";
        if (rest.find(':') != std::string::npos) return "a URI path cannot contain ':' (':' names a port: uri:port)";
    }
    if (const auto h = rest.find('#'); h != std::string::npos) {
        u.fragment = rest.substr(h + 1);
        rest = rest.substr(0, h);
    }
    u.path = rest;
    if (u.path.empty()) return "no path after " + u.prefix + "://";
    if (u.path[0] == '/') return "the path is relative to " + u.prefix + "/ in the project; remove the leading /";
    for (std::size_t i = 0; i <= u.path.size();) {
        const auto j = u.path.find('/', i);
        const auto seg = u.path.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (seg == "..") return "'..' would leave " + u.prefix + "/; a URI names a file under its prefix's folder";
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return {};
}

const InputPortDesc* input_of(const BlockDescriptor& d, const std::string& name) {
    const auto i = find_input(d, name);
    return i ? &d.inputs[*i] : nullptr;
}

// Where a URI of a connection resolves: the connection's sub-graph scope, kept for
// the instance's own prefixes (out, state, data) or an installed package's files; empty: the graph's own
UriScope scope_of(const Uri& u, const GraphSpec::Edge& e) {
    UriScope s;
    // config:// is the instance's own when its config pin is connected: the overrides are merged on top
    if (uri_prefix_per_instance(u.prefix) || (u.prefix == "config" && !e.scope.overrides.empty()))
        s.instance = e.scope.instance;
    s.package_root = e.scope.package_root;
    if (u.prefix == "config") s.overrides = e.scope.overrides;
    return s;
}

// JSON Pointer token: ~ and / escaped
std::string pointer_token(std::string k) {
    for (std::size_t p = 0; (p = k.find_first_of("~/", p)) != std::string::npos; p += 2)
        k.replace(p, 1, k[p] == '~' ? "~0" : "~1");
    return k;
}

// A plugin instance's name for a URI in a scope: the URI; <instance>:<URI> when it is an instance's own (its
// instance path with '__', as its blocks are named); <package>:<URI> for an installed package's shared file
std::string scoped_name(const Uri& u, const UriScope& s) {
    if (!s.instance.empty()) return flattened_name(s.instance) + ":" + u.text();
    if (!s.package_root.empty()) return fs::path(s.package_root).filename().string() + ":" + u.text();
    return u.text();
}

// What tells one file from another: its path with symlinks followed
std::string real_path(std::string p) {
    if (p.size() > 1 && p.back() == '/') p.pop_back();
    std::error_code ec;
    const auto real = fs::weakly_canonical(fs::path(p), ec);
    return ec ? fs::path(p).lexically_normal().string() : real.string();
}

// The URI connections of a graph turned into plugin instances and connections between block ports
class SourceExpansion {
public:
    SourceExpansion(GraphSpec& g, LoadReport& report) : g_(g), report_(report) {
        std::vector<const BlockDescriptor*> descs;
        for (const auto& b : g.blocks) descs.push_back(descriptor_of(b));
        type_vars_ = resolve_type_vars(g, descs, nullptr);
    }

    void run() {
        refuse_input_queues();
        for (std::size_t e = 0; e < g_.edges.size(); ++e) read_connection(e);
        use_the_writers_descriptor();
        for (std::size_t e : uri_to_uri_) feed_params(e);
        make_instances();
        check_one_instance();
        check_one_writer();
        // Tap recordings go to out://runs/<session>/<box>-<run>.mcap: one name per box, process and configure
        for (const auto& [name, box] : g_.boxes)
            if (box.tap_record && g_.root.empty())
                report_.error(at_box(name),
                              "box '" + name + "': the graph has no project root to record taps under (out/runs/)");
        remove_dropped();
    }

private:
    using Edge = GraphSpec::Edge;

    // A connection whose URI end is known: the plugin that reads or writes it
    struct Use {
        std::size_t edge;
        Uri uri;
        std::string box;
        const BlockDescriptor* plugin;
        const InputPortDesc* target;  // a source: the input it feeds
        bool write = false;           // a connection into the URI
        bool call = false;            // ... from a call port: into a serve port
    };
    // A parameter source into a plugin's PARAMS port: the connection, and the instance it feeds
    struct ParamsEdge {
        std::size_t edge;
        std::string uri, box, port;
    };

    static bool is_uri(const std::string& ref) { return ref.find("://") != std::string::npos; }
    static std::string named(const Edge& e) { return "connection '" + e.from + " -> " + e.to + "'"; }

    // Why a connection cannot be made
    std::nullopt_t error(const Edge& e, const std::string& why) {
        report_.error(at_edge(e.from, e.to), named(e) + ": " + why);
        return std::nullopt;
    }

    const GraphSpec::Block* block_named(const std::string& name) const {
        const GraphSpec::Block* found = nullptr;
        for (const auto& b : g_.blocks)
            if (b.name == name) found = &b;
        return found;
    }

    const GraphSpec::Robot* robot_named(const std::string& name) const {
        for (const auto& r : g_.robots)
            if (r.name == name) return &r;
        return nullptr;
    }

    // The name of the plugin instance a use is served by
    std::string instance_name(const Use& u) const { return scoped_name(u.uri, scope_of(u.uri, g_.edges[u.edge])); }

    // A queue belongs to a connection into a URI (a block's inputs: its queue:)
    void refuse_input_queues() {
        for (auto& edge : g_.edges)
            if (edge.queue && !is_uri(edge.to)) {
                error(edge,
                      "queue applies to a connection into a URI (a plugin's write port); set a block's input queue in "
                      "the block's queue:");
                edge.queue.reset();
            }
    }

    void read_connection(std::size_t e) {
        const auto& edge = g_.edges[e];
        const bool from = is_uri(edge.from), into = is_uri(edge.to);
        if (!from && !into) return;
        if (from && into) {  // once the plugins of both are known: feed_params
            uri_to_uri_.push_back(e);
            dropped_.push_back(e);
            return;
        }
        Uri u;
        std::optional<Use> use;
        if (auto why = parse_uri(into ? edge.to : edge.from, u); !why.empty()) error(edge, why);
        else use = into ? write_into(e, u) : read_from(e, u);
        if (use) uses_.push_back(std::move(*use));
        else dropped_.push_back(e);
    }

    std::string no_root(const Uri& u) const {
        return "the graph has no project root to resolve " + u.prefix + ":// against";
    }

    // block.port -> URI: a write, or a call, into a plugin
    std::optional<Use> write_into(std::size_t e, const Uri& u) {
        const auto& edge = g_.edges[e];
        if (u.prefix == "robot")  // hardware is the robot's, read-only
            return error(edge, "robot:// is read-only: a robot's hardware is written in its robot.yaml");
        if (g_.root.empty()) return error(edge, no_root(u));
        std::string block, port;
        const GraphSpec::Block* b = split_port_ref(edge.from, block, port) ? block_named(block) : nullptr;
        const BlockDescriptor* d = b ? descriptor_of(*b) : nullptr;
        const auto o = d ? find_output(*d, port) : std::nullopt;
        const auto c = d ? find_call(*d, port) : std::nullopt;
        if (!o && !c) return error(edge, "'" + edge.from + "' is not an output or call port of a block in the graph");
        const OutputPortDesc* out = o ? &d->outputs[*o] : nullptr;
        const CallPortDesc* call = c ? &d->calls[*c] : nullptr;
        if (out && out->generic) {
            const auto& t = type_of_generic(*b);
            if (!t) return error(edge, unknown_type(*b));
            auto& p = resolved_out_.emplace_back(*out);
            take_type(p, *t);
            p.view = t->view;
            p.view_codec = t->view_codec;
            out = &p;
        }
        // The type written: the output's, or a WriteFile<T> call's T
        TypeId type = out ? out->type : call->request;
        if (call && call->request.substr(0, 13) == "fw/WriteFile/") type = call->request.substr(13);
        else if (call && Registry::instance().writer_factory(u.prefix))
            return error(edge, "a call into " + u.prefix + ":// is fw::WriteFile<T> (write confirmation)");
        std::string why;
        const BlockDescriptor* plugin = Registry::instance().writer_plugin(u.prefix, type, why, out);
        if (!plugin) return error(edge, why);
        return Use{e, u, box_of(*b), plugin, nullptr, true, call != nullptr};
    }

    // URI -> block.port: a plugin's output feeds an input
    std::optional<Use> read_from(std::size_t e, Uri u) {
        const auto& edge = g_.edges[e];
        if (u.prefix == "bags")
            return error(edge, "bags:// is the data of an mcap driver (its file key), not a source to connect");
        if (g_.root.empty()) return error(edge, no_root(u));
        std::string block, port;
        const GraphSpec::Block* b = split_port_ref(edge.to, block, port) ? block_named(block) : nullptr;
        const BlockDescriptor* d = b ? descriptor_of(*b) : nullptr;
        const InputPortDesc* target = d ? input_of(*d, port) : nullptr;
        if (!target) return error(edge, "'" + edge.to + "' is not an input of a block in the graph");
        if (target->generic) {
            const auto& t = type_of_generic(*b);
            if (!t) return error(edge, unknown_type(*b));
            auto& p = resolved_in_.emplace_back(*target);
            take_type(p, *t);
            target = &p;
        }
        std::string why;
        const BlockDescriptor* plugin = Registry::instance().plugin(u.prefix, *target, why);
        if (!plugin) return error(edge, why);
        if (u.prefix == "robot" && !name_robot_port(edge, *b, port, u)) return std::nullopt;
        return Use{e, u, box_of(*b), plugin, target};
    }

    // robot://<robot>/hardware: one instance per port it feeds, with that block's names
    bool name_robot_port(const Edge& edge, const GraphSpec::Block& b, const std::string& port, Uri& u) {
        const auto slash = u.path.find('/');
        const std::string robot = u.path.substr(0, slash);
        if (slash == std::string::npos || u.path.substr(slash + 1) != "hardware" || !u.fragment.empty() ||
            !u.port.empty()) {
            error(edge, "a robot's hardware is robot://<robot>/hardware");
            return false;
        }
        if (!robot_named(robot)) {
            std::vector<std::string> names;
            for (const auto& r : g_.robots) names.push_back(r.name);
            error(edge,
                  "the graph has no robot '" + robot + "' (robots: " + (names.empty() ? "none" : join(names)) + ")");
            return false;
        }
        if (!b.robot.empty() && b.robot != robot) error(edge, "'" + b.name + "' belongs to the robot " + b.robot);
        u.fragment = robot_fragment(b.name, port, b.hardware);
        return true;
    }

    // A generic port connected to a URI: the plugin is made for the type the block's other connections give it
    const std::optional<ResolvedType>& type_of_generic(const GraphSpec::Block& b) const {
        return type_vars_[static_cast<std::size_t>(&b - g_.blocks.data())];
    }
    static std::string unknown_type(const GraphSpec::Block& b) {
        return "the type T of '" + b.name + "' is not known; connect it to a port of a concrete type";
    }
    template <class Port>
    static void take_type(Port& p, const ResolvedType& t) {
        p.type = t.type;
        p.wire = t.wire;
        p.stamped = t.stamped;
        p.codec = t.codec;
    }

    // A URI read and written in one box is one instance: the readers take the writer's descriptor (config:// with a
    // proposal port), which must give them the same structure
    void use_the_writers_descriptor() {
        std::map<std::pair<std::string, std::string>, const Use*> writer_of;
        for (const auto& u : uses_)
            if (u.write && !u.call && !u.plugin->outputs.empty()) writer_of.emplace(std::pair(u.uri.text(), u.box), &u);
        for (auto& u : uses_) {
            if (u.write) continue;
            const auto it = writer_of.find({u.uri.text(), u.box});
            if (it == writer_of.end() || it->second->plugin == u.plugin) continue;
            const Use& w = *it->second;
            if (u.plugin->outputs.empty() || u.plugin->outputs[0].type != w.plugin->outputs[0].type)
                error(g_.edges[w.edge], "it writes " + std::string(w.plugin->outputs[0].type) + " into " +
                                            u.uri.text() + ", which '" + g_.edges[u.edge].to + "' reads as " +
                                            std::string(u.target->type) + "; propose the structure that is read");
            else u.plugin = w.plugin;
        }
    }

    // URI -> URI: a parameter source into a plugin's PARAMS port (config://ws.yaml -> maps://site/:params). It feeds
    // every instance of that URI, one per box where it is used (a parameter source is one per box)
    void feed_params(std::size_t e) {
        const auto edge = g_.edges[e];
        Uri from, to;
        std::string why = parse_uri(edge.from, from);
        if (why.empty()) why = parse_uri(edge.to, to);
        if (!why.empty()) {
            error(edge, why);
            return;
        }
        if (to.port.empty()) to.port = "params";
        if (to.port != "params") {
            error(edge, "one URI feeds another only into its PARAMS port (" + to.text() +
                            ":params); connect a block between two URIs otherwise");
            return;
        }
        const std::string to_name = scoped_name(to, scope_of(to, edge));
        std::vector<std::pair<std::string, const BlockDescriptor*>> at;  // box, plugin
        for (const auto& u : uses_)
            if (instance_name(u) == to_name &&
                std::none_of(at.begin(), at.end(), [&](const auto& a) { return a.first == u.box; }))
                at.emplace_back(u.box, u.plugin);
        if (at.empty())
            error(edge, to.text() + " is connected to no block; a URI takes parameters only where a block uses it");
        for (const auto& [box, plugin] : at) {
            const InputPortDesc* target = input_of(*plugin, to.port);
            if (!target || !target->params) {
                error(edge, "plugin '" + plugin->name +
                                "' declares no PARAMS; one URI feeds another only into its PARAMS port (connect a "
                                "block between two URIs otherwise)");
                return;
            }
            const BlockDescriptor* source = Registry::instance().plugin(from.prefix, *target, why);
            if (!source) {
                error(edge, why);
                return;
            }
            g_.edges.push_back(edge);
            params_edges_.push_back({g_.edges.size() - 1, to_name, box, to.port});
            // Before the uses of the plugin it feeds: its instance comes first, so it configures first (its value is
            // there for the plugin's ON_CONFIGURE)
            uses_.insert(uses_.begin(), Use{g_.edges.size() - 1, from, box, source, target});
        }
    }

    // One instance per (URI, box), in its scope (a sub-graph's own URI, an installed package's file); the box joins
    // its name only when the URI is used in several boxes
    void make_instances() {
        std::map<std::string, std::set<std::string>> boxes_of;
        for (const auto& u : uses_) boxes_of[instance_name(u)].insert(u.box);
        for (const auto& u : uses_) {
            const std::string name = instance_name(u);
            auto it = instances_.find({name, u.box});
            if (it == instances_.end()) {
                g_.blocks.push_back(instance_for(u, name + (boxes_of[name].size() > 1 ? "@" + u.box : "")));
                it = instances_.emplace(std::pair(name, u.box), g_.blocks.size() - 1).first;
            }
            if (!(u.write ? connect_write(u, it->second) : connect_read(u, g_.blocks[it->second])))
                dropped_.push_back(u.edge);
        }
        for (const auto& pe : params_edges_)
            if (auto it = instances_.find({pe.uri, pe.box}); it != instances_.end())
                g_.edges[pe.edge].to = g_.blocks[it->second].name + "." + pe.port;
    }

    GraphSpec::Block instance_for(const Use& u, std::string name) {
        const auto& edge = g_.edges[u.edge];
        const UriScope scope = scope_of(u.uri, edge);
        GraphSpec::Block b;
        b.name = std::move(name);
        b.type = u.plugin->name;
        b.box = u.box == kDefaultBox && g_.boxes.empty() ? std::string() : u.box;
        b.uri = u.uri.text();
        b.path = resolve_uri_path(g_.root, g_.runtime_root, u.uri.prefix, u.uri.path, u.write, scope);
        if (u.uri.prefix == "robot")  // its robot.yaml; named only: what the world sends (sim), or nothing (real)
            if (const auto* r = robot_named(u.uri.path.substr(0, u.uri.path.find('/'))))
                b.path = !r->file.empty() ? r->file : g_.target == Target::sim ? world_hardware_path(r->name) : "";
        b.fragment = u.uri.fragment;
        if (!scope.overrides.empty()) b.overrides = overrides_of(u.uri, scope);
        else if (u.uri.prefix == "config" && u.write && !scope.package_root.empty())
            report_.warning(at_edge(edge.from, edge.to),
                            named(edge) +
                                ": an installed sub-graph's config is read-only; its proposals cannot be committed "
                                "until the instance's config pin takes an overrides file (config://<file>.yaml -> "
                                "<instance>.config)");
        return b;
    }

    // The outermost instance's overrides file; the key is this file's, after the nested instances' names
    ConfigOverrides overrides_of(const Uri& u, const UriScope& scope) const {
        Uri file;
        parse_uri(scope.overrides, file);
        const auto slash = scope.instance.find('/');
        const std::string nested = slash == std::string::npos ? "" : scope.instance.substr(slash + 1) + "/";
        return {flattened_name(scope.instance), "config://" + u.path,
                resolve_uri_path(g_.root, g_.runtime_root, "config", file.path, false),
                file.fragment + "/" + pointer_token(nested + u.path)};
    }

    static std::string join(const std::vector<std::string>& names) {
        std::string list;
        for (const auto& n : names) list += (list.empty() ? "" : ", ") + n;
        return list;
    }

    // A use's port of its plugin: the URI's (uri:port), or the only one; empty when neither names one
    static std::string port_of(const Use& u, const std::vector<std::string>& names) {
        const std::string port = u.uri.port.empty() && names.size() == 1 ? names[0] : u.uri.port;
        return std::find(names.begin(), names.end(), port) == names.end() ? std::string() : port;
    }

    // Into a write port, or a serve port for a call
    bool connect_write(const Use& u, std::size_t instance) {
        auto& edge = g_.edges[u.edge];
        auto& b = g_.blocks[instance];
        std::vector<std::string> names;
        if (u.call)
            for (const auto& s : u.plugin->serves) names.push_back(s.name);
        else
            for (const auto& in : u.plugin->inputs) names.push_back(in.name);
        const std::string port = port_of(u, names);
        if (port.empty()) {
            const std::string plugin = "plugin '" + u.plugin->name + "' has ";
            const std::string kind = u.call ? "serve port" : "write port";
            if (names.empty()) error(edge, plugin + "no " + kind);
            else if (u.uri.port.empty())
                error(edge, plugin + "several " + kind + "s; name one with uri:port (" + join(names) + ")");
            else error(edge, plugin + "no " + kind + " '" + u.uri.port + "' (" + join(names) + ")");
            return false;
        }
        written_by_[instance].edges.emplace_back(edge.from, edge.to);
        if (edge.queue && u.call) error(edge, "queue applies to a write port, not to a call");
        else if (edge.queue) b.queue[port] = *edge.queue;
        edge.to = b.name + "." + port;
        return true;
    }

    // From an output
    bool connect_read(const Use& u, const GraphSpec::Block& b) {
        auto& edge = g_.edges[u.edge];
        if (b.type != u.plugin->name) {  // a factory-made plugin (config://) has one parameter type per URI
            error(edge, u.uri.text() + " already feeds " + std::string(descriptor_of(b)->outputs[0].type) + ", and '" +
                            edge.to + "' takes " + std::string(u.target->type) +
                            "; one URI is one value (use a fragment, #/part, for a part of the file)");
            return false;
        }
        std::vector<std::string> names;
        for (const auto& o : u.plugin->outputs) names.push_back(o.name);
        const std::string port = port_of(u, names);
        if (port.empty()) {
            const std::string plugin = "plugin '" + u.plugin->name + "' has ";
            error(edge, plugin +
                            (u.uri.port.empty() ? "several outputs; name one with uri:port"
                                                : "no output '" + u.uri.port + "'") +
                            " (outputs: " + join(names) + ")");
            return false;
        }
        edge.from = b.name + "." + port;
        return true;
    }

    // ONE_INSTANCE: one instance of its file in the whole graph, by the path it resolves to
    void check_one_instance() {
        std::map<std::string, std::string> first;  // real path -> instance
        for (const auto& [key, i] : instances_) {
            const auto& b = g_.blocks[i];
            const BlockDescriptor* d = descriptor_of(b);
            if (!d || !d->one_instance) continue;
            const std::string at = real_path(b.path);
            const auto [w, fresh] = first.emplace(at, b.name);
            if (!fresh)
                report_.error(at_block(w->second, b.name).code("one_instance"),
                              "plugin '" + d->name + "' is ONE_INSTANCE, but '" + w->second + "' and '" + b.name +
                                  "' both open " + at +
                                  "; use it from one box, through one URI (its outputs are in-process: the blocks "
                                  "using it share its box)");
        }
    }

    // One writer per file: two instances of one URI in different boxes, or two URIs reaching one file. {start} stays
    // as written, so one pattern written twice is caught too.
    void check_one_writer() {
        for (auto& [i, where] : written_by_) {
            const auto& b = g_.blocks[i];
            one_file_writer(g_, report_, fill_path(b.path, box_of(b), "{start}"), b.name, std::move(where));
        }
    }

    // Connections that could not be resolved are reported and left out, so resolve() adds no follow-up error
    void remove_dropped() {
        std::sort(dropped_.begin(), dropped_.end());
        for (auto it = dropped_.rbegin(); it != dropped_.rend(); ++it)
            g_.edges.erase(g_.edges.begin() + static_cast<long>(*it));
    }

    GraphSpec& g_;
    LoadReport& report_;
    std::vector<std::optional<ResolvedType>> type_vars_;  // per block of the graph as written
    std::deque<OutputPortDesc> resolved_out_;             // generic ports with their type filled in
    std::deque<InputPortDesc> resolved_in_;
    std::vector<Use> uses_;
    std::vector<std::size_t> uri_to_uri_;
    std::vector<std::size_t> dropped_;  // connections left out
    std::vector<ParamsEdge> params_edges_;
    std::map<std::pair<std::string, std::string>, std::size_t> instances_;  // (instance's name, box) -> its block
    std::map<std::size_t, Where> written_by_;  // instances written into, and the connections as the graph writes them
};

}  // namespace

void expand_sources(GraphSpec& g, LoadReport& report) { SourceExpansion(g, report).run(); }

std::string out_path(const std::string& root, const std::string& uri) { return root + "/out/" + uri.substr(6); }

std::string fill_path(std::string path, const std::string& box, const std::string& start, const std::string& session) {
    for (const auto& [key, value] :
         {std::make_pair(std::string("{box}"), box), std::make_pair(std::string("{start}"), start),
          std::make_pair(std::string("{session}"), session)})
        for (auto at = path.find(key); at != std::string::npos; at = path.find(key, at + value.size()))
            path.replace(at, key.size(), value);
    return path;
}

// One writer per file, by the path it resolves to (symlinks followed)
void one_file_writer(GraphSpec& g, LoadReport& report, const std::string& path, const std::string& who, Where where) {
    const std::string key = real_path(path);
    auto [w, fresh] = g.written_files.emplace(key, who);
    if (fresh) {
        g.written_at[key] = std::move(where);
    } else {
        // Both writers, on the canvas as in the message
        const Where& first = g.written_at[key];
        where.edges.insert(where.edges.begin(), first.edges.begin(), first.edges.end());
        where.boxes.insert(where.boxes.begin(), first.boxes.begin(), first.boxes.end());
        where.resources.insert(where.resources.begin(), first.resources.begin(), first.resources.end());
        report.error(where.code("file_writer"), "'" + w->second + "' and '" + who + "' both write " + key +
                                                    "; a file has one writer (write it from one box, through one URI)");
    }
}

// A resource's file settings on their own (store:); those that depend on its users are checked with them
static void check_file_spec(const std::string& name, ResourceSpec& s, const GraphSpec& g, LoadReport& report) {
    using AC = ResourceSpec::AfterCrash;
    const std::string what = "resource '" + name + "'";
    auto err = [&](const std::string& m) { report.error(at_resource(name), what + ": " + m); };
    const bool file = !s.plugin.empty();
    if (file && s.type.empty()) s.type = "fw/File";
    if (file && s.type != "fw/File") err("a file resource (plugin:) has no type: it is a fw::File");
    if (file && !s.store.empty())
        err("store: is for a shared resource's content; a file resource (plugin:) is the file itself");
    if (file && (s.versioned || s.max_retained_tiles))
        err("policy and max_retained_tiles apply to shared resources, not files");
    for (const auto& [key, uri] : {std::make_pair("plugin", s.plugin), std::make_pair("store", s.store)}) {
        if (uri.empty()) continue;
        if (uri.rfind("data://", 0) != 0)
            err(std::string(key) + " is a data:// URI, not '" + uri + "' (data:// is the file plugin)");
        else if (uri.size() == 7 || uri.find_first_of("#:", 7) != std::string::npos)
            err(std::string(key) + " '" + uri + "' names a file or a folder: no #fragment or :port");
        else if (g.root.empty()) err("the graph has no project root to resolve " + uri + " against");
        else if (std::string(key) == "store" && uri.back() == '/') err("store: names a file, not a folder");
    }
    const bool opts = s.create_if_missing || s.backup_on_open || s.keep || s.after_crash != AC::unset ||
                      s.copy_on_open || !s.validate.empty();
    if (!file && s.store.empty()) {
        if (opts)
            err("create_if_missing, backup_on_open, keep, after_crash, copy_on_open and validate apply to a file "
                "(plugin: data://...) or a store:");
        return;
    }
    if (!file && s.copy_on_open) err("copy_on_open applies to a file (plugin:), not a store:");
    if (!file && s.after_crash != AC::unset)
        err("after_crash does not apply to store: (it is written whole at cleanup, so a crash leaves the last save)");
    if (s.after_crash == AC::restore_last_clean && !s.backup_on_open)
        err("after_crash: restore_last_clean restores a backup: it needs backup_on_open");
    if (s.copy_on_open && (s.backup_on_open || s.after_crash != AC::unset || s.create_if_missing))
        err("copy_on_open leaves the file as it is: backup_on_open, after_crash and create_if_missing do not apply");
    if (s.backup_on_open && !s.keep)
        err("backup_on_open needs keep: N (backups kept; the newest clean one is kept besides)");
    if (s.keep && !s.backup_on_open) err("keep applies with backup_on_open");
    if (!s.validate.empty() && s.after_crash != AC::restore_last_clean)
        err("validate picks the backup after_crash: restore_last_clean restores; it needs restore_last_clean");
    if (!s.validate.empty() && !data::file_validator_known(s.validate))
        err("validate: " + s.validate + " is not registered (FW_REGISTER_FILE_VALIDATOR in a block library)");
}

// Shared resources: each box resource becomes a node of its box (its version output), and the connections
// "resource -> block.port" become bindings of resource ports
void expand_resources(GraphSpec& g, LoadReport& report) {
    std::map<std::string, std::pair<std::string, const ResourceSpec*>> res;  // name -> box, spec
    for (auto& [box, bs] : g.boxes)
        for (auto& [name, rs] : bs.resources) check_file_spec(name, rs, g, report);
    for (const auto& [box, bs] : g.boxes)
        for (const auto& [name, rs] : bs.resources) {
            if (auto it = res.find(name); it != res.end()) {
                report.error(at_resource(name), "resource '" + name + "' is declared in boxes '" + it->second.first +
                                                    "' and '" + box + "'; resource names are unique in the graph");
                continue;
            }
            res[name] = {box, &rs};
        }
    for (const auto& b : g.blocks)
        if (res.count(b.name))
            report.error(at_resource(b.name), "resource '" + b.name + "' has the name of a block; they share names");
    std::map<std::string, const ResourcePortDesc*> port_of;  // a port that uses each resource (its value's type)
    std::map<std::string, std::string>
        written;  // resources a port writes (read_write for a file), by the first such block
    std::vector<std::size_t> dropped;
    std::set<std::string> not_cow;  // versioned resources reported for their type
    for (std::size_t e = 0; e < g.edges.size(); ++e) {
        const auto& edge = g.edges[e];
        if (edge.from.find('.') != std::string::npos || edge.from.find("://") != std::string::npos) continue;
        dropped.push_back(e);
        const std::string& r = edge.from;
        const std::string what = "connection '" + r + " -> " + edge.to + "'";
        auto rit = res.find(r);
        if (rit == res.end()) {
            report.error(at_edge(r, edge.to), what + ": '" + r + "' is neither block.port nor a resource of a box");
            continue;
        }
        const auto dot = edge.to.find('.');
        GraphSpec::Block* tb = nullptr;
        for (auto& b : g.blocks)
            if (dot != std::string::npos && b.name == edge.to.substr(0, dot)) tb = &b;
        const BlockDescriptor* td = tb ? descriptor_of(*tb) : nullptr;
        if (!td) {
            report.error(at_edge(r, edge.to), what + ": '" + edge.to + "' is not a port of a block in the graph");
            continue;
        }
        const std::string port = edge.to.substr(dot + 1);
        const ResourcePortDesc* rp = nullptr;
        std::string ports;
        for (const auto& p : td->resources) {
            if (p.name == port) rp = &p;
            ports += (ports.empty() ? "" : ", ") + p.name;
        }
        if (!rp) {
            report.error(at_edge(r, edge.to), what + ": '" + port + "' is not a resource port of '" + td->name + "' (" +
                                                  (ports.empty() ? "it has none" : "its resource ports: " + ports) +
                                                  ")");
            continue;
        }
        const auto& [rbox, spec] = rit->second;
        if (box_of(*tb) != rbox) {
            report.error(at_edge(r, edge.to), what + ": '" + tb->name + "' is in box '" + box_of(*tb) +
                                                  "', resource '" + r + "' in '" + rbox +
                                                  "'; a resource is used in its own box only");
            continue;
        }
        if (spec->type != std::string(rp->type)) {
            report.error(at_edge(r, edge.to), what + ": resource '" + r + "' is " + spec->type + ", the port takes " +
                                                  std::string(rp->type));
            continue;
        }
        if (spec->versioned && !rp->cow && not_cow.insert(r).second)
            report.error(at_resource(r),
                         "resource '" + r + "' is policy: versioned, but its type " + spec->type +
                             " is not a COW type (fw::TiledMap, or a struct declared with FW_COW_TYPE); "
                             "use policy: writer_pref, or make the type a COW type");
        if (tb->resources.count(port)) {
            report.error(at_edge(r, edge.to), what + ": '" + edge.to + "' is connected to a resource already");
            continue;
        }
        bool twice = false;
        for (const auto& [p, other] : tb->resources) twice = twice || other == r;
        if (twice) {
            report.error(at_edge(r, edge.to), what + ": block '" + tb->name + "' has another port on resource '" + r +
                                                  "'; one block uses a resource through one port");
            continue;
        }
        tb->resources[port] = r;
        port_of.emplace(r, rp);
        if (rp->write) {
            const auto [first, added] = written.emplace(r, tb->name);
            // Also on a copy (copy_on_open): it is one file with two writers, there is no lock on a file
            if (!added && !spec->plugin.empty())
                report.error(at_edge(r, edge.to).code("file_writer"),
                             "'" + first->second + "' and '" + tb->name + "' both use resource '" + r +
                                 "' read_write; a file has one writer (make the others read)");
        }
    }
    std::sort(dropped.begin(), dropped.end());
    for (auto it = dropped.rbegin(); it != dropped.rend(); ++it)
        g.edges.erase(g.edges.begin() + static_cast<long>(*it));
    for (const auto& [name, where] : res) {
        auto p = port_of.find(name);
        if (p == port_of.end()) {
            report.warning(at_resource(name),
                           "resource '" + name + "' (box '" + where.first + "') is used by no block");
            continue;
        }
        const ResourceSpec& s = *where.second;
        const std::string what = "resource '" + name + "'";
        if (!s.plugin.empty() && !written.count(name) &&
            (s.create_if_missing || s.backup_on_open || s.after_crash != ResourceSpec::AfterCrash::unset))
            report.error(at_resource(name),
                         what +
                             " is only read (no read_write user): create_if_missing, backup_on_open and "
                             "after_crash belong where it is written");
        if (!s.store.empty() && !p->second->save)
            report.error(at_resource(name), what + ": store: needs fw_save(const " + s.type +
                                                "&, const std::filesystem::path&) and "
                                                "fw_load(" +
                                                s.type + "&, const std::filesystem::path&), found by ADL");
        // A sub-graph's private resource writes the instance's own file
        auto file_of = [&](const std::string& uri) {
            return s.scope.instance.empty() ? data::data_path(g.root, uri)
                                            : g.root + "/data/" + s.scope.instance + "/" + uri.substr(7);
        };
        if (!g.root.empty() && !s.plugin.empty() && written.count(name) && !s.copy_on_open)
            one_file_writer(g, report, file_of(s.plugin), "resource " + name, at_resource(name));
        if (!g.root.empty() && !s.store.empty())
            one_file_writer(g, report, file_of(s.store), "resource " + name + " store:", at_resource(name));
        GraphSpec::Block b;
        b.name = name;
        b.type = Registry::instance().resource_block(*p->second)->name;
        b.box = where.first;
        g.blocks.push_back(std::move(b));
    }
}

}  // namespace fw::internal
