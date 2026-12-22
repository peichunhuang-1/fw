// URI connections: each (URI, box) becomes a filesystem plugin instance in that box, and the connection
// then starts at one of its outputs, or ends at one of its write ports (a connection into the URI) or serve ports
// (a call into it). Done once when the container is created, so validation, configure and fw check
// all see the same graph.
#include <algorithm>
#include <deque>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>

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

const InputPortDesc* find_input(const BlockDescriptor& d, const std::string& name) {
    for (const auto& in : d.inputs)
        if (in.name == name) return &in;
    return nullptr;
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
    if (!s.instance.empty()) {
        std::string inst = s.instance;
        for (std::size_t i = inst.find('/'); i != std::string::npos; i = inst.find('/', i))
            inst.replace(i, 1, kSubgraphSeparator);
        return inst + ":" + u.text();
    }
    if (!s.package_root.empty()) return fs::path(s.package_root).filename().string() + ":" + u.text();
    return u.text();
}

}  // namespace

void expand_sources(GraphSpec& g, LoadReport& report) {
    struct Use {
        std::size_t edge;
        Uri uri;
        std::string box;
        const BlockDescriptor* plugin;
        const InputPortDesc* target;  // a source: the input it feeds
        bool write = false;           // a connection into the URI
        bool call = false;            // ... from a call port: into a serve port
    };
    std::vector<Use> uses;
    std::vector<std::size_t> dropped;
    // A generic port connected to a URI: the plugin is made for the type the block's other connections give it
    std::vector<const BlockDescriptor*> descs;
    for (const auto& b : g.blocks) descs.push_back(descriptor_of(b));
    const auto type_vars = resolve_type_vars(g, descs, nullptr);
    std::deque<OutputPortDesc> resolved_out;
    std::deque<InputPortDesc> resolved_in;
    std::vector<std::size_t> uri_to_uri;  // a parameter source into a plugin's PARAMS port
    for (auto& edge : g.edges)            // a queue belongs to a connection into a URI (a block's inputs: its queue:)
        if (edge.queue && edge.to.find("://") == std::string::npos) {
            report.error(at_edge(edge.from, edge.to),
                         "connection '" + edge.from + " -> " + edge.to +
                             "': queue applies to a connection into "
                             "a URI (a plugin's write port); set a block's input queue in the block's queue:");
            edge.queue.reset();
        }
    for (std::size_t e = 0; e < g.edges.size(); ++e) {
        const auto& edge = g.edges[e];
        const bool into = edge.to.find("://") != std::string::npos;
        if (edge.from.find("://") == std::string::npos && !into) continue;
        const std::string what = "connection '" + edge.from + " -> " + edge.to + "'";
        dropped.push_back(e);
        if (into) {                                            // a write (or a call) into a plugin
            if (edge.from.find("://") != std::string::npos) {  // resolved once the plugins of both are known
                uri_to_uri.push_back(e);
                continue;
            }
            Uri u;
            if (auto why = parse_uri(edge.to, u); !why.empty()) {
                report.error(at_edge(edge.from, edge.to), what + ": " + why);
                continue;
            }
            if (u.prefix == "robot") {  // hardware is the robot's, read-only
                report.error(at_edge(edge.from, edge.to),
                             what + ": robot:// is read-only: a robot's hardware is written in its robot.yaml");
                continue;
            }
            if (g.root.empty()) {
                report.error(at_edge(edge.from, edge.to),
                             what + ": the graph has no project root to resolve " + u.prefix + ":// against");
                continue;
            }
            const auto dot = edge.from.find('.');
            const GraphSpec::Block* sb = nullptr;
            for (const auto& b : g.blocks)
                if (dot != std::string::npos && b.name == edge.from.substr(0, dot)) sb = &b;
            const BlockDescriptor* sd = sb ? descriptor_of(*sb) : nullptr;
            const std::string port = dot == std::string::npos ? "" : edge.from.substr(dot + 1);
            const OutputPortDesc* out = nullptr;
            const CallPortDesc* callp = nullptr;
            if (sd) {
                for (const auto& o : sd->outputs)
                    if (o.name == port) out = &o;
                for (const auto& c : sd->calls)
                    if (c.name == port) callp = &c;
            }
            if (!out && !callp) {
                report.error(at_edge(edge.from, edge.to),
                             what + ": '" + edge.from + "' is not an output or call port of a block in the graph");
                continue;
            }
            if (out && out->generic) {
                const auto& t = type_vars[static_cast<std::size_t>(sb - g.blocks.data())];
                if (!t) {
                    report.error(at_edge(edge.from, edge.to),
                                 what + ": the type T of '" + sb->name +
                                     "' is not known; connect it to a port of a concrete type");
                    continue;
                }
                auto& p = resolved_out.emplace_back(*out);
                p.type = t->type;
                p.wire = t->wire;
                p.stamped = t->stamped;
                p.codec = t->codec;
                p.view = t->view;
                p.view_codec = t->view_codec;
                out = &p;
            }
            const bool is_call = callp != nullptr;
            // The type written: the output's, or a WriteFile<T> call's T
            TypeId type = out ? out->type : callp->request;
            const bool factory = Registry::instance().writer_factory(u.prefix);
            if (callp && callp->request.substr(0, 13) == "fw/WriteFile/") type = callp->request.substr(13);
            else if (callp && factory) {
                report.error(at_edge(edge.from, edge.to),
                             what + ": a call into " + u.prefix + ":// is fw::WriteFile<T> (write confirmation)");
                continue;
            }
            std::string why;
            const BlockDescriptor* p = Registry::instance().writer_plugin(u.prefix, type, why, out);
            if (!p) {
                report.error(at_edge(edge.from, edge.to), what + ": " + why);
                continue;
            }
            Use use{e, u, box_of(*sb), p, nullptr};
            use.write = true;
            use.call = is_call;
            uses.push_back(use);
            dropped.pop_back();
            continue;
        }
        Uri u;
        if (auto why = parse_uri(edge.from, u); !why.empty()) {
            report.error(at_edge(edge.from, edge.to), what + ": " + why);
            continue;
        }
        if (u.prefix == "bags") {
            report.error(at_edge(edge.from, edge.to),
                         what + ": bags:// is the data of an mcap driver (its file key), not a source to connect");
            continue;
        }
        if (g.root.empty()) {
            report.error(at_edge(edge.from, edge.to),
                         what + ": the graph has no project root to resolve " + u.prefix + ":// against");
            continue;
        }
        const auto dot = edge.to.find('.');
        const std::string to_block = edge.to.substr(0, dot);
        const GraphSpec::Block* tb = nullptr;
        for (const auto& b : g.blocks)
            if (b.name == to_block) tb = &b;
        const BlockDescriptor* td = tb ? descriptor_of(*tb) : nullptr;
        const InputPortDesc* target = td && dot != std::string::npos ? find_input(*td, edge.to.substr(dot + 1))
                                                                     : nullptr;
        if (!target) {
            report.error(at_edge(edge.from, edge.to),
                         what + ": '" + edge.to + "' is not an input of a block in the graph");
            continue;
        }
        if (target->generic) {
            const auto& t = type_vars[static_cast<std::size_t>(tb - g.blocks.data())];
            if (!t) {
                report.error(
                    at_edge(edge.from, edge.to),
                    what + ": the type T of '" + tb->name + "' is not known; connect it to a port of a concrete type");
                continue;
            }
            auto& p = resolved_in.emplace_back(*target);
            p.type = t->type;
            p.wire = t->wire;
            p.stamped = t->stamped;
            p.codec = t->codec;
            target = &p;
        }
        std::string why;
        const BlockDescriptor* p = Registry::instance().plugin(u.prefix, *target, why);
        if (!p) {
            report.error(at_edge(edge.from, edge.to), what + ": " + why);
            continue;
        }
        if (u.prefix == "robot") {  // robot://<robot>/hardware: one instance per port it feeds, with that block's names
            const auto slash = u.path.find('/');
            const std::string robot = u.path.substr(0, slash);
            const auto r = std::find_if(g.robots.begin(), g.robots.end(),
                                        [&](const GraphSpec::Robot& x) { return x.name == robot; });
            if (slash == std::string::npos || u.path.substr(slash + 1) != "hardware" || !u.fragment.empty() ||
                !u.port.empty()) {
                report.error(at_edge(edge.from, edge.to), what + ": a robot's hardware is robot://<robot>/hardware");
                continue;
            }
            if (r == g.robots.end()) {
                std::string list;
                for (const auto& x : g.robots) list += (list.empty() ? "" : ", ") + x.name;
                report.error(at_edge(edge.from, edge.to), what + ": the graph has no robot '" + robot +
                                                              "' (robots: " + (list.empty() ? "none" : list) + ")");
                continue;
            }
            if (!tb->robot.empty() && tb->robot != robot)
                report.error(at_edge(edge.from, edge.to),
                             what + ": '" + tb->name + "' belongs to the robot " + tb->robot);
            u.fragment = robot_fragment(tb->name, edge.to.substr(dot + 1), tb->hardware);
        }
        uses.push_back({e, u, box_of(*tb), p, target});
        dropped.pop_back();
    }

    // A URI read and written in one box is one instance: the readers take the writer's descriptor (config:// with a
    // proposal port), which must give them the same structure
    std::map<std::pair<std::string, std::string>, const Use*> writer_use;
    for (const auto& u : uses)
        if (u.write && !u.call && !u.plugin->outputs.empty())
            writer_use.emplace(std::make_pair(u.uri.text(), u.box), &u);
    for (auto& u : uses) {
        if (u.write) continue;
        auto w = writer_use.find({u.uri.text(), u.box});
        if (w == writer_use.end() || w->second->plugin == u.plugin) continue;
        if (u.plugin->outputs.empty() || u.plugin->outputs[0].type != w->second->plugin->outputs[0].type) {
            report.error(at_edge(g.edges[w->second->edge].from, g.edges[w->second->edge].to),
                         "connection '" + g.edges[w->second->edge].from + " -> " + g.edges[w->second->edge].to +
                             "': it writes " + std::string(w->second->plugin->outputs[0].type) + " into " +
                             u.uri.text() + ", which '" + g.edges[u.edge].to + "' reads as " +
                             std::string(u.target->type) + "; propose the structure that is read");
            continue;
        }
        u.plugin = w->second->plugin;
    }

    // A parameter source into a plugin's PARAMS port: config://ws.yaml -> maps://site/:params. It feeds every
    // instance of that URI, one per box where it is used (a parameter source is one per box)
    struct ParamsEdge {
        std::size_t edge;
        std::string uri, box, port;
    };
    std::vector<ParamsEdge> params_edges;
    for (std::size_t e : uri_to_uri) {
        const auto edge = g.edges[e];
        const std::string what = "connection '" + edge.from + " -> " + edge.to + "'";
        Uri from, to;
        std::string why = parse_uri(edge.from, from);
        if (why.empty()) why = parse_uri(edge.to, to);
        if (!why.empty()) {
            report.error(at_edge(edge.from, edge.to), what + ": " + why);
            continue;
        }
        if (to.port.empty()) to.port = "params";
        if (to.port != "params") {
            report.error(at_edge(edge.from, edge.to), what + ": one URI feeds another only into its PARAMS port (" +
                                                          to.text() +
                                                          ":params); connect a block between two URIs otherwise");
            continue;
        }
        std::vector<std::pair<std::string, const BlockDescriptor*>> at;  // box, plugin
        const std::string to_name = scoped_name(to, scope_of(to, edge));
        for (const auto& u : uses)
            if (scoped_name(u.uri, scope_of(u.uri, g.edges[u.edge])) == to_name &&
                std::none_of(at.begin(), at.end(), [&](const auto& a) { return a.first == u.box; }))
                at.emplace_back(u.box, u.plugin);
        if (at.empty()) {
            report.error(at_edge(edge.from, edge.to), what + ": " + to.text() +
                                                          " is connected to no block; a URI takes parameters only "
                                                          "where a block uses it");
            continue;
        }
        for (const auto& [box, plugin] : at) {
            const InputPortDesc* target = find_input(*plugin, to.port);
            if (!target || !target->params) {
                report.error(at_edge(edge.from, edge.to),
                             what + ": plugin '" + plugin->name +
                                 "' declares no PARAMS; one URI feeds another "
                                 "only into its PARAMS port (connect a block between two URIs otherwise)");
                break;
            }
            const BlockDescriptor* p = Registry::instance().plugin(from.prefix, *target, why);
            if (!p) {
                report.error(at_edge(edge.from, edge.to), what + ": " + why);
                break;
            }
            g.edges.push_back(edge);
            params_edges.push_back({g.edges.size() - 1, to_name, box, to.port});
            // Before the uses of the plugin it feeds: its instance comes first, so it configures first (its value is
            // there for the plugin's ON_CONFIGURE)
            uses.insert(uses.begin(), Use{g.edges.size() - 1, from, box, p, target});
        }
    }

    // One instance per (URI, box), in its scope (a sub-graph's own URI, an installed package's file); the box joins
    // its name only when the URI is used in several boxes
    auto name_of = [&](const Use& u) { return scoped_name(u.uri, scope_of(u.uri, g.edges[u.edge])); };
    std::map<std::string, std::set<std::string>> boxes_of;
    for (const auto& u : uses) boxes_of[name_of(u)].insert(u.box);
    std::map<std::pair<std::string, std::string>, std::size_t> instance;  // (scoped uri, box) -> index in g.blocks
    std::set<std::size_t> written;            // instances a connection writes into (single writer per file)
    std::map<std::size_t, Where> written_by;  // ... the connections, as the graph writes them
    for (const auto& u : uses) {
        const std::string what = "connection '" + g.edges[u.edge].from + " -> " + g.edges[u.edge].to + "'";
        const std::string scoped = name_of(u);
        const auto key = std::make_pair(scoped, u.box);
        auto it = instance.find(key);
        if (it == instance.end()) {
            GraphSpec::Block b;
            b.name = scoped + (boxes_of[scoped].size() > 1 ? "@" + u.box : "");
            b.type = u.plugin->name;
            b.box = u.box == kDefaultBox && g.boxes.empty() ? std::string() : u.box;
            b.uri = u.uri.text();
            b.path = resolve_uri_path(g.root, g.runtime_root, u.uri.prefix, u.uri.path, u.write,
                                      scope_of(u.uri, g.edges[u.edge]));
            if (u.uri.prefix == "robot") {  // its robot.yaml; named only: what the world sends (sim), or nothing (real)
                const std::string robot = u.uri.path.substr(0, u.uri.path.find('/'));
                for (const auto& r : g.robots)
                    if (r.name == robot)
                        b.path = !r.file.empty() ? r.file : g.target == Target::sim ? world_hardware_path(robot) : "";
            }
            b.fragment = u.uri.fragment;
            if (const UriScope sc = scope_of(u.uri, g.edges[u.edge]); !sc.overrides.empty()) {
                // The outermost instance's overrides file; the key is this file's, after the nested instances' names
                Uri ov;
                parse_uri(sc.overrides, ov);
                const auto slash = sc.instance.find('/');
                const std::string nested = slash == std::string::npos ? "" : sc.instance.substr(slash + 1) + "/";
                std::string inst = sc.instance;
                for (std::size_t i = inst.find('/'); i != std::string::npos; i = inst.find('/', i))
                    inst.replace(i, 1, kSubgraphSeparator);
                b.overrides = ConfigOverrides{inst, "config://" + u.uri.path,
                                              resolve_uri_path(g.root, g.runtime_root, "config", ov.path, false),
                                              ov.fragment + "/" + pointer_token(nested + u.uri.path)};
            } else if (u.uri.prefix == "config" && u.write && !sc.package_root.empty()) {
                report.warning(
                    at_edge(g.edges[u.edge].from, g.edges[u.edge].to),
                    what +
                        ": an installed sub-graph's config is read-only; its proposals cannot be committed until "
                        "the instance's config pin takes an overrides file (config://<file>.yaml -> <instance>.config)");
            }
            g.blocks.push_back(std::move(b));
            it = instance.emplace(key, g.blocks.size() - 1).first;
        }
        auto& b = g.blocks[it->second];
        if (u.write) {  // its write port, or its serve port for a call (uri:port when there are several)
            std::vector<std::string> names;
            if (u.call)
                for (const auto& sp : u.plugin->serves) names.push_back(sp.name);
            else
                for (const auto& in : u.plugin->inputs) names.push_back(in.name);
            std::string port = u.uri.port;
            if (port.empty() && names.size() == 1) port = names[0];
            if (std::find(names.begin(), names.end(), port) == names.end()) {
                std::string list;
                for (const auto& n : names) list += (list.empty() ? "" : ", ") + n;
                const char* kind = u.call ? "serve port" : "write port";
                report.error(at_edge(g.edges[u.edge].from, g.edges[u.edge].to),
                             what + ": " +
                                 (names.empty()  ? "plugin '" + u.plugin->name + "' has no " + kind
                                  : port.empty() ? "plugin '" + u.plugin->name + "' has several " + kind +
                                                       "s; name one with uri:port (" + list + ")"
                                                 : "plugin '" + u.plugin->name + "' has no " + kind + " '" + port +
                                                       "' (" + list + ")"));
                dropped.push_back(u.edge);
                continue;
            }
            written_by[it->second].edges.emplace_back(g.edges[u.edge].from, g.edges[u.edge].to);
            g.edges[u.edge].to = b.name + "." + port;
            written.insert(it->second);
            if (auto& q = g.edges[u.edge].queue) {
                if (u.call)
                    report.error(at_edge(g.edges[u.edge].from, g.edges[u.edge].to),
                                 what + ": queue applies to a write port, not to a call");
                else b.queue[port] = *q;
            }
            continue;
        }
        if (b.type != u.plugin->name) {  // a factory-made plugin (config://) has one parameter type per URI
            report.error(at_edge(g.edges[u.edge].from, g.edges[u.edge].to),
                         what + ": " + u.uri.text() + " already feeds " +
                             std::string(descriptor_of(b)->outputs[0].type) + ", and '" + g.edges[u.edge].to +
                             "' takes " + std::string(u.target->type) +
                             "; one URI is one value (use a fragment, #/part, for a part of the file)");
            dropped.push_back(u.edge);
            continue;
        }
        const auto& outs = u.plugin->outputs;
        std::string port = u.uri.port;
        if (port.empty() && outs.size() == 1) port = outs[0].name;
        bool found = false;
        for (const auto& o : outs) found = found || o.name == port;
        if (!found) {
            std::string list;
            for (const auto& o : outs) list += (list.empty() ? "" : ", ") + o.name;
            report.error(
                at_edge(g.edges[u.edge].from, g.edges[u.edge].to),
                what + ": " +
                    (port.empty() ? "plugin '" + u.plugin->name + "' has several outputs; name one with uri:port"
                                  : "plugin '" + u.plugin->name + "' has no output '" + port + "'") +
                    " (outputs: " + list + ")");
            dropped.push_back(u.edge);
            continue;
        }
        g.edges[u.edge].from = b.name + "." + port;
    }
    for (const auto& pe : params_edges)
        if (auto it = instance.find({pe.uri, pe.box}); it != instance.end())
            g.edges[pe.edge].to = g.blocks[it->second].name + "." + pe.port;
    // ONE_INSTANCE: one instance of its file in the whole graph, by the path it resolves to
    std::map<std::string, std::string> one_instance;  // real path -> instance
    for (const auto& [key, i] : instance) {
        const auto& b = g.blocks[i];
        const BlockDescriptor* d = descriptor_of(b);
        if (!d || !d->one_instance) continue;
        std::error_code ec;
        std::string p = b.path;
        if (p.size() > 1 && p.back() == '/') p.pop_back();
        auto real = fs::weakly_canonical(fs::path(p), ec);
        const std::string at = ec ? fs::path(p).lexically_normal().string() : real.string();
        auto [w, fresh] = one_instance.emplace(at, b.name);
        if (!fresh)
            report.error(at_block(w->second, b.name).code("one_instance"),
                         "plugin '" + d->name + "' is ONE_INSTANCE, but '" + w->second + "' and '" + b.name +
                             "' both open " + at +
                             "; use it from one box, through one URI (its outputs are "
                             "in-process: the blocks using it share its box)");
    }
    // One writer per file, by the path it resolves to (symlinks followed): two instances of one URI in different
    // boxes, or two URIs reaching one file. {start} stays as written, so one pattern written twice is caught too.
    auto one_writer = [&](const std::string& path, const std::string& box, const std::string& who, Where where) {
        one_file_writer(g, report, fill_path(path, box, "{start}"), who, std::move(where));
    };
    for (std::size_t i : written) one_writer(g.blocks[i].path, box_of(g.blocks[i]), g.blocks[i].name, written_by[i]);
    // Tap recordings go to out://runs/<session>/<box>-<run>.mcap: one name per box, process and configure
    for (const auto& [name, box] : g.boxes)
        if (box.tap_record && g.root.empty())
            report.error(at_box(name),
                         "box '" + name + "': the graph has no project root to record taps under (out/runs/)");
    // Connections that could not be resolved are reported above and left out, so resolve() adds no follow-up error
    std::sort(dropped.begin(), dropped.end());
    for (auto it = dropped.rbegin(); it != dropped.rend(); ++it)
        g.edges.erase(g.edges.begin() + static_cast<long>(*it));
}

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
    std::error_code ec;
    std::string p = path;
    if (p.size() > 1 && p.back() == '/') p.pop_back();
    auto real = fs::weakly_canonical(fs::path(p), ec);
    const std::string key = ec ? fs::path(p).lexically_normal().string() : real.string();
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
