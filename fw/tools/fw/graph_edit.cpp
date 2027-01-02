#include "graph_edit.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>

#include "../../src/text.hpp"

namespace fw_cli::graph_edit {

using fw::internal::ends_with;
using fw::internal::joined;
using fw::internal::split;
using fw::internal::starts_with;
using fw::internal::trim;
using yaml_text::Doc;
using yaml_text::is_empty;
using yaml_text::Node;
using yaml_text::Pair;
using yaml_text::pair_of;
using yaml_text::quoted;
using yaml_text::scalar_string;
using yaml_text::scalar_text;
using yaml_text::spliced;
using yaml_text::Splices;
using yaml_text::value_of;
using Strings = std::vector<std::string>;
using Optional = std::optional<std::string>;

namespace {

const Strings kBlockKinds = {"algorithm", "driver", "device", "ros", "transport", "tree"};
// An inner port of a sub-graph file, as the canvas names it in an edge: port://<name>
const std::string kPortScheme = "port://";

bool contains(const Strings& all, const std::string& s) { return std::find(all.begin(), all.end(), s) != all.end(); }
std::string before_first(const std::string& s, char c) { return s.substr(0, s.find(c)); }
// A URI is one node; anything else is a block or a resource, up to the first dot
std::string node_of(const std::string& end) {
    return end.find("://") != std::string::npos ? end : before_first(end, '.');
}
bool name_ok(const std::string& s) {  // a block's, a resource's, a port's
    return !s.empty() && !std::isdigit(static_cast<unsigned char>(s[0])) &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

[[noreturn]] void fail(const std::string& why) { throw EditError(why); }
// what: "mode:", of which the message says "mode: is service or job, not 'x'"
void must_be_one_of(const Strings& all, const std::string& value, const std::string& what) {
    if (contains(all, value)) return;
    fail(what + " is " + joined({all.begin(), all.end() - 1}, ", ") + " or " + all.back() + ", not '" + value + "'");
}

// ---- What the file declares ----

struct Declared {
    const Pair* pair;
    const Node* owner;
    const Node* owner_key;
    std::string section;  // "blocks" or "resources"
    Optional box;         // none: a resource at the top
    const std::string& name() const { return pair->name(); }
    std::size_t index() const { return static_cast<std::size_t>(pair - owner->pairs.data()); }
};

std::vector<Declared> declared(const Doc& d) {
    std::vector<Declared> out;
    const auto take = [&](const Pair* section, const char* name, const Optional& box) {
        if (section && section->value.map())
            for (const auto& p : section->value.pairs) out.push_back({&p, &section->value, &section->key, name, box});
    };
    if (const Node* boxes = value_of(d.root(), "boxes"); boxes && boxes->map())
        for (const auto& box : boxes->pairs) {
            take(pair_of(&box.value, "blocks"), "blocks", box.name());
            take(pair_of(&box.value, "resources"), "resources", box.name());
        }
    take(pair_of(d.root(), "resources"), "resources", std::nullopt);
    return out;
}

// A block in a box of the file, written as a map; else why it cannot be changed
Declared find_block(const Doc& d, const std::string& name, const std::string& what) {
    for (const auto& x : declared(d)) {
        if (x.section != "blocks" || x.name() != name) continue;
        if (!x.pair->value.map()) fail("'" + name + "' is not written as a map: " + what + " in the text");
        return x;
    }
    fail("there is no block '" + name + "' in a box of this file");
}
Strings path_of(const Declared& x) {
    if (!x.box) return {x.section, x.name()};
    return {"boxes", *x.box, x.section, x.name()};
}
Strings operator+(Strings a, const Strings& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

void must_be_new(const Doc& d, const std::string& name) {
    if (!name_ok(name)) fail("'" + name + "' cannot be a name: letters, digits and _, not starting with a digit");
    for (const auto& x : declared(d))
        if (x.name() == name) fail("'" + name + "' is already in this graph");
}
std::string new_box_name(const Doc& d, const std::string& box) {
    if (!fw::internal::plain_name(box))
        fail("'" + box + "' cannot be a box's name: letters, digits and _, starting with a letter");
    if (pair_of(value_of(d.root(), "boxes"), box)) fail("there is a box '" + box + "' already");
    return box;
}
// The box for something new: the one named, else the file's first, else a new main
std::string box_for(const Doc& d, const Optional& box, bool new_box) {
    if (new_box) return new_box_name(d, box.value_or("main"));
    const Node* boxes = value_of(d.root(), "boxes");
    if (!box) return boxes && boxes->map() && !boxes->pairs.empty() ? boxes->pairs[0].name() : "main";
    if (!pair_of(boxes, *box)) fail("there is no box '" + *box + "' in this file");
    return *box;
}

// ---- The changes the operations are made of ----

std::string place(const Doc& d, const Strings& path, const std::string& line) {
    return spliced(d.text, d.place(path, line));
}
std::string replace(const Doc& d, std::size_t start, std::size_t end, const std::string& s) {
    return spliced(d.text, {{start, end, s}});
}
std::string replace(const Doc& d, const Node& n, const std::string& s) { return spliced(d.text, {d.over(n, s)}); }
std::string drop(const Doc& d, const Node& map, const Node* key, const Pair& item) {
    return spliced(d.text, d.cut(map, key, item));
}

// A value after the key's colon, whatever was there
std::string set_after_colon(const Doc& d, const Pair& p, const std::string& value) {
    const auto start = d.colon_after(p.key) + 1;
    auto over = d.over(p.value, " " + value);
    over.end = p.value.written() ? std::max(start, d.content_end(p.value)) : start;
    over.start = start;
    return spliced(d.text, {over});
}

std::string drop_block_keys(const std::string& text, const std::string& name, const Strings& keys) {
    const Doc d(text);
    for (const auto& x : declared(d)) {
        if (x.section != "blocks" || x.name() != name || !x.pair->value.map()) continue;
        const Node& map = x.pair->value;
        return spliced(text,
                       d.cut(map, &x.pair->key, [&](std::size_t i) { return contains(keys, map.pairs[i].name()); }));
    }
    return text;
}

// A block's own key, set to a single value: in place if it is there, added if not
std::string set_block_key(const std::string& text, const std::string& name, const std::string& key,
                          const std::string& value) {
    const Doc d(text);
    const auto x = find_block(d, name, "add its " + key);
    const Node& map = x.pair->value;
    const auto written = scalar_text(value, map.flow);
    if (const Node* at = value_of(&map, key)) {
        if (!scalar_string(at)) fail(name + "." + key + " is not a single value: change it in the text");
        return replace(d, *at, written);
    }
    return place(d, path_of(x), key + ": " + written);
}

// A key of one of a block's maps (topics, service, sim, hardware): in place if it is there, added if not
std::string set_block_map_key(const std::string& text, const std::string& name, const std::string& map,
                              const std::string& key, const std::string& value) {
    const Doc d(text);
    const auto x = find_block(d, name, "add its " + map);
    const Node* inner = value_of(&x.pair->value, map);
    if (!is_empty(inner) && !inner->map()) fail(name + "." + map + " is not a map: change it in the text");
    const bool flow = x.pair->value.flow || (inner && inner->map() && inner->flow);
    const auto path = path_of(x) + Strings{map};
    const Node* at = value_of(inner, key);
    if (!at) return place(d, path, key + ": " + scalar_text(value, flow));
    if (at->scalar()) return replace(d, *at, scalar_text(value, flow));
    // A topic written in full ({ topic: /x, stamp: ... }): its topic changes, the rest stays
    if (map == "topics" && at->map()) {
        const auto written = scalar_text(value, flow || at->flow);
        const Node* topic = value_of(at, "topic");
        if (!topic) return place(d, path + Strings{key}, "topic: " + written);
        if (topic->scalar()) return replace(d, *topic, written);
        fail(name + "." + map + "." + key + ".topic is not a single value: change it in the text");
    }
    fail(name + "." + map + "." + key + " is not a single value: change it in the text");
}

// One key of a block's map taken out, and the map with its last
std::string drop_block_map_key(const std::string& text, const std::string& name, const std::string& map,
                               const std::string& key) {
    const Doc d(text);
    for (const auto& x : declared(d)) {
        if (x.section != "blocks" || x.name() != name) continue;
        const Pair* inner = pair_of(&x.pair->value, map);
        const Pair* at = pair_of(value_of(inner), key);
        if (!at) return text;
        if (inner->value.pairs.size() == 1) return drop_block_keys(text, name, {map});
        return drop(d, inner->value, &inner->key, *at);
    }
    return text;
}

// One key of the map at `path`, which is there: set in place, or added
std::string set_field(const std::string& text, const Strings& path, const std::string& key, const std::string& value) {
    const Doc d(text);
    const Node* map = d.root();
    for (const auto& k : path) map = value_of(map, k);
    const Node* at = value_of(map, key);
    if (!at) return place(d, path, key + ": " + value);
    if (!at->scalar()) {
        const long named = path.size() > 3 ? 3 : 1;  // from a block's name, or a box's
        fail(joined({path.begin() + std::min<long>(named, static_cast<long>(path.size())), path.end()}, ".") + "." +
             key + " is not a single value");
    }
    return replace(d, *at, value);
}
// One key of the map at `path` taken out, and with the last one of a map the map itself; those of the first `keep` of
// the path stay
std::string drop_field(const std::string& text, Strings path, const std::string& key, std::size_t keep) {
    const Doc d(text);
    path.push_back(key);
    std::vector<std::pair<const Node*, const Pair*>> found;
    const Node* map = d.root();
    for (const auto& k : path) {
        const Pair* p = pair_of(map, k);
        if (!p) return text;
        found.emplace_back(map, p);
        map = &p->value;
    }
    auto i = found.size() - 1;
    while (i > keep && found[i].first->pairs.size() == 1) --i;
    return drop(d, *found[i].first, nullptr, *found[i].second);
}

// A key of `map` (found at path), a single value: in place, added, or taken out (no value)
std::string set_single(const Doc& d, const Strings& path, const Pair& owner, const std::string& key,
                       const Optional& value, const std::string& name) {
    const Pair* at = pair_of(&owner.value, key);
    if (!value) return at ? drop(d, owner.value, &owner.key, *at) : d.text;
    if (!at) return place(d, path, key + ": " + *value);
    if (!at->value.written()) fail(name + "." + key + " is not a single value: change it in the text");
    if (at->value.scalar()) return set_after_colon(d, *at, *value);
    fail(name + "." + key + " is not a single value: change it in the text");
}

int whole_number(const Arguments& a, const char* name, const char* what) {
    const auto s = a.need(name);
    if (s.empty() || s.size() > 9 ||
        !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }) || std::stoi(s) < 1)
        fail(std::string(what) + " is a whole number, 1 or more");
    return std::stoi(s);
}

// ---- Blocks and resources ----

// One file as it is, several as a list
std::string files_text(const Strings& files, bool in_flow) {
    if (files.size() == 1) return scalar_text(files[0], in_flow);
    Strings out;
    for (const auto& f : files) out.push_back(scalar_text(f, true));
    return "[" + joined(out, ", ") + "]";
}

std::string add_block(const std::string& text, const Optional& box, bool new_box, const std::string& name,
                      const std::string& kind, const std::string& type, const std::string& more = "") {
    const Doc d(text);
    must_be_new(d, name);
    return place(d, {"boxes", box_for(d, box, new_box), "blocks"},
                 name + ": { " + kind + ": " + scalar_text(type, true) + more + " }");
}
std::string add_block(const std::string& text, const Arguments& a) {
    const auto kind = a.need("kind");
    if (!contains(kBlockKinds, kind) && kind != "subgraph")
        fail("'" + kind + "' is not a kind of block: " + joined(kBlockKinds, ", ") + " or subgraph");
    std::string more;
    if (const auto files = a.list("files"); !files.empty()) more += ", file: " + files_text(files, true);
    Strings topics;
    for (const auto& [port, topic] : a.map("topics")) topics.push_back(port + ": " + scalar_text(topic, true));
    if (!topics.empty()) more += ", topics: { " + joined(topics, ", ") + " }";
    if (const auto service = a.text("service"))
        more += ", service: { name: " + scalar_text(*service, true) +
                (a.text("timeout") ? ", timeout: " + a.need("timeout") : "") + " }";
    return add_block(text, a.text("box"), a.flag("new_box", false), a.need("name"), kind, a.need("type"), more);
}

// Its value is the inside of the braces: a resource says its type, or the plugin that opens a file
std::string add_resource(const std::string& text, const Arguments& a) {
    const Doc d(text);
    must_be_new(d, a.need("name"));
    const auto type = a.text("type"), plugin = a.text("plugin");
    if (type.has_value() == plugin.has_value()) fail("a resource has a type or a plugin: give one of them");
    return place(d, {"boxes", box_for(d, a.text("box"), a.flag("new_box", false)), "resources"},
                 a.need("name") + ": { " +
                     (type ? "type: " + scalar_text(*type, true) : "plugin: " + yaml_text::quoted(*plugin)) + " }");
}

// The name's kind and type, nothing else: its other keys stay, and fw check says which no longer fit
std::string replace_block(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto name = a.need("block");
    for (const auto& x : declared(d)) {
        if (x.section != "blocks" || x.name() != name) continue;
        for (const auto& kind : kBlockKinds) {
            const Pair* p = pair_of(&x.pair->value, kind);
            if (!p) continue;
            if (!p->value.scalar()) break;
            return spliced(text, {{p->key.start, p->key.end, a.need("kind")},
                                  d.over(p->value, scalar_text(a.need("type"), x.pair->value.flow))});
        }
        fail("'" + name + "' does not say what kind of block it is");
    }
    fail("there is no block '" + name + "' in this file");
}

// A resource's option (policy, store, keep, ...): in place, added, or taken out
std::string set_resource(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto name = a.need("resource"), key = a.need("key");
    for (const auto& x : declared(d)) {
        if (x.section != "resources" || x.name() != name) continue;
        const Node& map = x.pair->value;
        if (!map.map()) fail("'" + name + "' is not written as a map: change its " + key + " in the text");
        const Pair* at = pair_of(&map, key);
        const auto value = a.text("value");
        if (!value) return at ? drop(d, map, &x.pair->key, *at) : text;
        // A URI is written quoted, as the guide writes store: "data://..."
        const auto written = value->find("://") != std::string::npos ? quoted(*value) : scalar_text(*value, map.flow);
        if (!at) return place(d, path_of(x), key + ": " + written);
        if (!scalar_string(&at->value)) fail(name + "." + key + " is not a single value: change it in the text");
        return replace(d, at->value, written);
    }
    fail("there is no resource '" + name + "' in this file");
}

// What a block does once it is in error. report is the default, so it is taken out rather than written.
// restart_backoff, max_restarts and restart_window go with anything but restart, as fw check refuses them there;
// restart needs its backoff, which the framework does not choose
std::string set_on_error(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), value = a.need("value");
    const auto backoff = a.text("backoff");
    if (value != "report" && value != "restart" && value != "stop_box")
        fail("on_error: is report, restart or stop_box, not '" + value + "'");
    if (value == "restart" && !backoff)
        fail("on_error: restart needs restart_backoff (how long to wait before each restart)");
    std::string out = text;
    if (value != "restart") {
        Strings keys = {"restart_backoff", "max_restarts", "restart_window"};
        if (value == "report") keys.push_back("on_error");
        out = drop_block_keys(text, name, keys);
    }
    if (value != "report") out = set_block_key(out, name, "on_error", value);
    if (value == "restart") out = set_block_key(out, name, "restart_backoff", *backoff);
    return out;
}

// A block's setting that is a single value: in place, added, or taken out (its type's own, or fw's, then). Its kind,
// on_error and the maps of its ports have operations of their own
std::string set_block(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), key = a.need("key");
    must_be_one_of({"threads", "period", "actuate", "op", "max_restarts", "restart_window"}, key,
                   "a block's setting of one value");
    const auto value = a.text("value");
    return value ? set_block_key(text, name, key, *value) : drop_block_keys(text, name, {key});
}

// One port's entry in a block's max_wait:, input_timeout:, watchdog: or init:; the map goes with its last
std::string set_input(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), port = a.need("port"), key = a.need("key");
    must_be_one_of({"max_wait", "input_timeout", "watchdog", "init"}, key, "an input's setting");
    const auto value = a.text("value");
    return value ? set_block_map_key(text, name, key, port, *value) : drop_block_map_key(text, name, key, port);
}

// Where a block exists: with none in both targets, else only in these
std::string set_targets(const std::string& text, const Arguments& a) {
    const auto name = a.need("block");
    if (!a.given("targets") || a.null("targets")) return drop_block_keys(text, name, {"targets"});
    const auto targets = a.list("targets");
    if (targets.empty()) fail(name + " would be in no target: give it real, sim or both");
    const Doc d(text);
    const auto x = find_block(d, name, "add its targets");
    const auto list = "[" + joined(targets, ", ") + "]";
    if (const Node* at = value_of(&x.pair->value, "targets"); at && at->written()) return replace(d, *at, list);
    return place(d, path_of(x), "targets: " + list);
}

// ---- What a block is bound to ----

// An mcap driver's recordings: in place of those it has, or added
std::string set_files(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto x = find_block(d, a.need("block"), "add its file");
    const auto files = a.list("files");
    if (files.empty()) fail("a driver of recordings needs at least one file");
    const auto written = files_text(files, x.pair->value.flow);
    const Pair* at = pair_of(&x.pair->value, "file");
    if (!at) return place(d, path_of(x), "file: " + written);
    return set_after_colon(d, *at, written);  // a list of a file a line goes whole too
}

std::string set_ros(const std::string& text, const Arguments& a) {
    const auto map = a.need("map");
    if (map != "topics" && map != "service") fail("a ROS boundary has topics and service, not '" + map + "'");
    return set_block_map_key(text, a.need("block"), map, a.need("key"), a.need("value"));
}

// The options of a ROS boundary's topic. One written as its name alone becomes { topic: <name>, ... }; what has nothing
// left goes with its last option: qos:, a TF output's port (it names no topic) and topics:
std::string set_topic_options(const std::string& text, const Arguments& a) {
    if (a.given("depth") && !a.null("depth")) whole_number(a, "depth", "a topic's depth");
    const auto port = a.need("port");
    struct Option {
        Strings where;
        std::string key;
        Optional value;
    };
    std::vector<Option> options;
    std::string out = text;
    std::size_t block = 0;
    {
        const Doc d(text);
        const auto x = find_block(d, a.need("block"), "add its topics");
        block = path_of(x).size();
        const auto path = path_of(x) + Strings{"topics", port};
        for (const char* key : {"stamp", "static", "reliability", "depth", "durability"}) {
            if (!a.given(key)) continue;
            const std::string k = key;
            const auto value = k != "static" ? a.text(key) : a.flag(key, false) ? Optional("true") : std::nullopt;
            options.push_back({k == "stamp" || k == "static" ? path : path + Strings{"qos"}, k, value});
        }
        const Node* at = value_of(value_of(&x.pair->value, "topics"), port);
        if (const auto topic = scalar_string(at)) {
            if (std::all_of(options.begin(), options.end(), [](const Option& o) { return !o.value; })) return text;
            out = replace(d, *at, "{ topic: " + scalar_text(*topic, true) + " }");
        }
    }
    for (const auto& o : options)
        out = o.value ? set_field(out, o.where, o.key, *o.value) : drop_field(out, o.where, o.key, block);
    return out;
}

// An option of a ROS service's: its timeout, or how many calls of it wait for their answer at once
std::string set_service_option(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), key = a.need("key");
    if (const auto value = a.text("value")) return set_block_map_key(text, name, "service", key, *value);
    return drop_block_map_key(text, name, "service", key);
}

// An input's queue: in the graph, over the one its block gives it. A depth alone keeps the block's policy. policy left
// out stays as written, null takes it out. No depth takes the input out of queue:, and queue: with its last input
std::string set_queue(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), port = a.need("port");
    if (!a.given("depth") || a.null("depth")) return drop_block_map_key(text, name, "queue", port);
    const auto depth = std::to_string(whole_number(a, "depth", "a queue's depth"));
    const auto policy = a.text("policy");
    const Doc d(text);
    const auto x = find_block(d, name, "add its queue");
    const Node* all = value_of(&x.pair->value, "queue");
    if (!is_empty(all) && !all->map()) fail(name + ".queue is not a map: change it in the text");
    const auto path = path_of(x) + Strings{"queue"};
    const Node* at = value_of(all, port);
    if (at && at->map() && !at->pairs.empty()) {
        auto out = set_field(text, path + Strings{port}, "depth", depth);
        if (policy) return set_field(out, path + Strings{port}, "policy", *policy);
        return a.null("policy") ? drop_field(out, path + Strings{port}, "policy", path.size() + 1) : out;
    }
    const auto value = policy ? "{ depth: " + depth + ", policy: " + *policy + " }" : depth;
    if (at && is_empty(at)) fail(name + ".queue." + port + " has no value: change it in the text");
    return at ? replace(d, *at, value) : place(d, path, port + ": " + value);
}

// ---- Edges ----

struct Target {
    std::string text;
    std::size_t item = 0;  // in the to: list of a { from, to } edge
};
struct Edge {
    std::string from;
    std::vector<Target> to;
    bool is(const std::string& f, const std::string& t) const {
        return from == f && std::any_of(to.begin(), to.end(), [&](const Target& x) { return x.text == t; });
    }
};

std::optional<Edge> read_edge(const Node& item) {
    Edge e;
    if (item.string()) {
        const auto arrow = item.value.find("->");
        if (arrow == std::string::npos) return std::nullopt;
        e.from = trim(item.value.substr(0, arrow));
        const auto rhs = trim(item.value.substr(arrow + 2));
        const bool list = starts_with(rhs, "[") && ends_with(rhs, "]");
        for (const auto& t : list ? split(rhs.substr(1, rhs.size() - 2), ',') : Strings{rhs}) e.to.push_back({trim(t)});
        return e;
    }
    const Node* from = value_of(&item, "from");
    const Node* to = value_of(&item, "to");
    if (!from || !from->string() || !to) return std::nullopt;
    e.from = from->value;
    if (to->string()) {
        e.to.push_back({to->value});
    } else if (to->seq()) {
        for (std::size_t i = 0; i < to->items.size(); ++i)
            if (to->items[i].string()) e.to.push_back({to->items[i].value, i});
    } else {
        return std::nullopt;
    }
    return e;
}

// What an edge writes its ends in: 'a -> b' as a whole, or its from: and its to:, one or a list
void each_endpoint(const Doc& d, const std::function<void(const Node*)>& take) {
    const Node* edges = value_of(d.root(), "edges");
    if (!edges || !edges->seq()) return;
    for (const auto& e : edges->items) {
        take(&e);
        take(value_of(&e, "from"));
        const Node* to = value_of(&e, "to");
        take(to);
        if (to && to->seq())
            for (const auto& i : to->items) take(&i);
    }
}

using Ends = std::function<bool(const std::string& from, const std::string& to)>;
// The targets `goes` chooses, out of their edges; an edge with none left goes whole
Splices cut_edges(const Doc& d, const Ends& goes) {
    const Pair* pair = pair_of(d.root(), "edges");
    if (!pair || !pair->value.seq()) return {};
    const Node& edges = pair->value;
    std::set<std::size_t> whole;
    Splices out;
    for (std::size_t i = 0; i < edges.items.size(); ++i) {
        const Node& item = edges.items[i];
        const auto e = read_edge(item);
        if (!e) continue;
        Strings stay;
        std::set<std::size_t> going;
        for (const auto& t : e->to)
            if (goes(e->from, t.text)) going.insert(t.item);
            else stay.push_back(t.text);
        if (stay.size() == e->to.size()) continue;
        if (stay.empty()) {
            whole.insert(i);
        } else if (item.scalar()) {
            const auto inner = e->from + " -> [" + joined(stay, ", ") + "]";
            out.push_back(d.over(item, item.plain ? inner : quoted(inner)));
        } else {
            const Pair* to = pair_of(&item, "to");
            const auto cut = d.cut(to->value, &to->key, [&](std::size_t k) { return going.count(k) > 0; });
            out.insert(out.end(), cut.begin(), cut.end());
        }
    }
    const auto cut = d.cut(edges, &pair->key, [&](std::size_t i) { return whole.count(i) > 0; });
    out.insert(out.end(), cut.begin(), cut.end());
    return out;
}

std::string add_edge(const std::string& text, const std::string& from, const std::string& to) {
    const Doc d(text);
    const Node* edges = value_of(d.root(), "edges");
    if (edges && edges->seq())
        for (const auto& item : edges->items)
            if (const auto e = read_edge(item); e && e->is(from, to)) return text;  // there already
    return place(d, {"edges"}, "- " + scalar_text(from + " -> " + to, edges && edges->seq() && edges->flow));
}

std::string add_port_end(const std::string& text, const std::string& side, const std::string& name,
                         const std::string& end);
Optional port_side(const Doc& d, const std::string& name);

// An edge; in a sub-graph file one of its ends may be a port of it that is there (port://<name>): one more inner port
// that this input feeds
std::string connect(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    const bool from_port = starts_with(from, kPortScheme);
    if (!from_port && !starts_with(to, kPortScheme)) return add_edge(text, from, to);
    const auto name = (from_port ? from : to).substr(kPortScheme.size());
    const auto side = port_side(Doc(text), name);
    if (!side) fail("the sub-graph has no port '" + name + "'");
    if (*side == "sim") fail("port '" + name + "' is bound to the world by the graph that places the sub-graph");
    const bool feeds = contains({"inputs", "resources", "serves"}, *side);
    if (from_port != feeds)
        fail("port '" + name + "' is one of the sub-graph's " + *side + ": " +
             (from_port ? "it takes data out of a block, it does not give any" : "it feeds blocks, nothing feeds it"));
    if (!from_port) fail("an output port names one inner port: '" + name + "' has one already");
    return add_port_end(text, *side, name, to);
}

struct FoundEdge {
    const Node* item;
    Edge edge;
};
FoundEdge find_edge(const Doc& d, const std::string& from, const std::string& to) {
    const Node* edges = value_of(d.root(), "edges");
    if (edges && edges->seq())
        for (const auto& i : edges->items)
            if (const auto e = read_edge(i); e && e->is(from, to)) return {&i, *e};
    fail("there is no edge " + from + " -> " + to + " in this file");
}

// A value written again in { } or [ ] on one line
std::string flow_of(const Node& n) {
    Strings parts;
    for (const auto& p : n.pairs) parts.push_back(p.name() + ": " + flow_of(p.value));
    for (const auto& i : n.items) parts.push_back(flow_of(i));
    if (n.map()) return "{ " + joined(parts, ", ") + " }";
    if (n.seq()) return "[" + joined(parts, ", ") + "]";
    return n.plain ? n.value : yaml_text::plain_or_quoted(n.value, true);
}

// An option of a connection: its qos:, link: or queue:, written as it is given, or taken out. An edge of that one
// target gets it in place ('a -> b' is written as { from, to, <option> } for it); a target written with others, whose
// option would be theirs too, moves to an edge of its own, with the options it had there
std::string set_edge_option(const std::string& text, const std::string& from, const std::string& to,
                            const std::string& key, const Optional& value) {
    const Doc d(text);
    const auto found = find_edge(d, from, to);
    const Node& item = *found.item;
    const Pair* at = pair_of(&item, key);
    if (!value && !at) return text;
    const auto ends = "{ from: " + scalar_text(from, true) + ", to: " + scalar_text(to, true);
    if (found.edge.to.size() > 1) {
        auto parts = ends;
        for (const char* k : {"qos", "link", "queue"})
            if (k != key) {
                if (const Node* other = value_of(&item, k)) parts += std::string(", ") + k + ": " + flow_of(*other);
            } else if (value) {
                parts += ", " + key + ": " + *value;
            }
        const Doc again(
            spliced(text, cut_edges(d, [&](const auto& f, const auto& t) { return f == from && t == to; })));
        return place(again, {"edges"}, "- " + parts + " }");
    }
    if (item.scalar()) return replace(d, item, ends + ", " + key + ": " + *value + " }");
    if (!value) return drop(d, item, nullptr, *at);
    if (!at) return spliced(text, d.insert_into(item, {}, key + ": " + *value));
    const auto colon = d.colon_after(at->key);
    return replace(d, colon + 1, std::max(colon + 1, at->value.end), " " + *value);
}

// A field left out stays as written, null takes it out; with neither left the qos: goes, and the QoS is the one its
// ports give
std::string set_edge_qos(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    if (a.given("depth") && !a.null("depth")) whole_number(a, "depth", "a connection's depth");
    Strings fields;
    {
        const Doc d(text);
        const Node* now = value_of(find_edge(d, from, to).item, "qos");
        for (const char* key : {"reliability", "depth"})
            if (const auto v = a.given(key) ? a.text(key) : scalar_string(value_of(now, key)))
                fields.push_back(std::string(key) + ": " + *v);
    }
    return set_edge_option(text, from, to, "qos",
                           fields.empty() ? std::nullopt : Optional("{ " + joined(fields, ", ") + " }"));
}

// How a connection between boxes travels, whatever the run's profile
std::string set_edge_link(const std::string& text, const Arguments& a) {
    const auto link = a.text("link");
    if (link) must_be_one_of({"shm", "ros"}, *link, "a connection's link");
    return set_edge_option(text, a.need("from"), a.need("to"), "link", link);
}

// The queue of a connection into a URI: what waits for its file to be written. policy left out stays as written, null
// takes it out; no depth takes the queue out
std::string set_edge_queue(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    if (!a.given("depth") || a.null("depth")) return set_edge_option(text, from, to, "queue", std::nullopt);
    const auto depth = std::to_string(whole_number(a, "depth", "a queue's depth"));
    Optional policy = a.text("policy");
    {
        const Doc d(text);
        const Node* now = value_of(find_edge(d, from, to).item, "queue");
        if (!a.given("policy")) policy = scalar_string(value_of(now, "policy"));
    }
    return set_edge_option(text, from, to, "queue",
                           policy ? "{ depth: " + depth + ", policy: " + *policy + " }" : depth);
}

// ---- Taps ----

const Strings kTapKinds = {"output", "resource", "trace", "key", "probe"};

// The block a tap is on, or the resource. Inside a sub-graph instance (<instance>/<block>.<port>, <instance>/<block>),
// the instance: the parent graph declares it, in its box
std::string tap_node(const std::string& kind, const std::string& ref) {
    if (kind == "key" || kind == "probe" || (kind != "resource" && ref.find('/') != std::string::npos))
        return before_first(ref, '/');
    return kind == "output" ? node_of(ref) : ref;
}

// The tap of this in the file's taps:, whose list this is; null: none
const Node* find_tap(const Node* list, const std::string& kind, const std::string& ref) {
    if (!list || !list->seq()) return nullptr;
    for (const auto& i : list->items) {
        // What a tap is of: the first kind it names
        const auto k = std::find_if(kTapKinds.begin(), kTapKinds.end(),
                                    [&](const auto& x) { return scalar_string(value_of(&i, x)).has_value(); });
        if (k != kTapKinds.end() && *k == kind && scalar_string(value_of(&i, kind)) == ref) return &i;
    }
    return nullptr;
}

// One switch of a tap on or off. A tap with neither on is taken out; recording sets tap_record: true on the box it is
// in, which recording needs. period: a new resource tap's, which it must have
std::string set_tap(const std::string& before, const Arguments& a) {
    const auto kind = a.need("kind"), ref = a.need("ref"), which = a.need("switch");
    const bool on = a.flag("on", true);
    if (!contains(kTapKinds, kind)) fail("a tap is of an " + joined(kTapKinds, ", ") + ", not '" + kind + "'");
    if (which != "record" && which != "publish") fail("a tap's switch is record or publish, not '" + which + "'");
    std::string text = before;
    {
        const Doc d(text);
        const auto node = tap_node(kind, ref);
        const auto all = declared(d);
        const auto owner = std::find_if(all.begin(), all.end(), [&](const Declared& x) { return x.name() == node; });
        if (owner == all.end()) fail("there is no '" + node + "' in this file");
        if (on && which == "record" && owner->box) {
            const Node* flag = value_of(value_of(value_of(d.root(), "boxes"), *owner->box), "tap_record");
            if (!flag) text = place(d, {"boxes", *owner->box}, "tap_record: true");
            else if (!scalar_string(flag))
                fail("box '" + *owner->box + "' has a tap_record that is not true or false: change it in the text");
            else if (!flag->is_true()) text = replace(d, *flag, "true");
        }
    }
    const Doc d(text);
    const Pair* pair = pair_of(d.root(), "taps");
    const Node* list = value_of(pair);
    if (!is_empty(list) && !list->seq()) fail("taps: is not a list: change it in the text");
    const Node* item = find_tap(list, kind, ref);
    if (!item) {
        if (!on) return text;
        return place(d, {"taps"},
                     "- { " + kind + ": " + scalar_text(ref, true) +
                         (kind == "resource" ? ", period: " + scalar_text(a.text("period").value_or("1s"), true) : "") +
                         ", " + which + ": true }");
    }
    const Node* other = value_of(item, which == "record" ? "publish" : "record");
    if (!on && !(other && other->is_true()))
        return spliced(text, d.cut(*list, &pair->key, [&](std::size_t i) { return &list->items[i] == item; }));
    const Pair* at = pair_of(item, which);
    if (!on) return at ? drop(d, *item, nullptr, *at) : text;
    if (!at) return spliced(text, d.insert_into(*item, {}, which + ": true"));
    if (!at->value.scalar()) fail("the tap's " + which + " is not true or false: change it in the text");
    return replace(d, at->value, "true");
}

// How often: a resource's tap is sampled every period, which it must have; a trace's whole state is written every
// checkpoint (3s when it is not said)
std::string set_tap_option(const std::string& text, const Arguments& a) {
    const auto kind = a.need("kind"), ref = a.need("ref"), key = a.need("key");
    must_be_one_of({"period", "checkpoint"}, key, "a tap's option");
    if (kind != (key == "period" ? "resource" : "trace"))
        fail(key + " is of a " + (key == "period" ? "resource" : "trace") + "'s tap, not of " +
             (kind == "output" ? "an " : "a ") + kind + "'s");
    const auto value = a.text("value");
    if (!value && key == "period") fail("a resource's tap needs its period: how often it is sampled");
    const Doc d(text);
    const Node* item = find_tap(value_of(d.root(), "taps"), kind, ref);
    if (!item) fail("there is no tap of the " + kind + " '" + ref + "' in this file");
    const Pair* at = pair_of(item, key);
    if (!value) return at ? drop(d, *item, nullptr, *at) : text;
    if (!at) return spliced(text, d.insert_into(*item, {}, key + ": " + scalar_text(*value, item->flow)));
    return set_after_colon(d, *at, scalar_text(*value, item->flow));
}

// The taps' names rewritten in place: what `to` gives for a tap's output, trace, key or probe (none: left as it is)
std::string retarget_taps(const std::string& text,
                          const std::function<Optional(const std::string& field, const std::string& name)>& to) {
    const Doc d(text);
    const Node* taps = value_of(d.root(), "taps");
    if (!taps || !taps->seq()) return text;
    Splices out;
    for (const auto& t : taps->items)
        for (const char* field : {"output", "trace", "key", "probe"}) {
            const Node* v = value_of(&t, field);
            if (!v || !v->string()) continue;
            if (const auto now = to(field, v->value); now && *now != v->value)
                out.push_back({v->start, v->end, scalar_text(*now, t.flow || taps->flow)});
        }
    return spliced(text, out);
}

// ---- A sub-graph file's ports and probes ----

// Which key of a port names its inner ends: data goes in to them, or out from them; a sim port's is the one a graph
// that places the sub-graph binds to the world
const std::vector<std::pair<std::string, std::string>> kPortKeys = {
    {"inputs", "to"}, {"resources", "to"}, {"serves", "to"}, {"outputs", "from"}, {"calls", "from"}, {"sim", "bind"}};

// The value that lists a port's inner ends (a scalar or a list), and the key it is under
struct PortEnds {
    const Node* value;
    const Node* key;
};
PortEnds port_ends(const Pair& port, const std::string& end) {
    if (!port.value.map()) return {&port.value, &port.key};
    const Pair* p = pair_of(&port.value, end);
    return {value_of(p), p ? &p->key : nullptr};
}

// The side a port of the sub-graph is on
Optional port_side(const Doc& d, const std::string& name) {
    for (const auto& [side, end] : kPortKeys)
        if (pair_of(value_of(value_of(d.root(), "ports"), side), name)) return side;
    return std::nullopt;
}

// An inner block.port as a port of the sub-graph. A name taken by an input, resource or serve of the same side gets one
// more inner end: one input can feed several blocks
std::string add_port_end(const std::string& text, const std::string& side, const std::string& name,
                         const std::string& end) {
    const auto key = std::find_if(kPortKeys.begin(), kPortKeys.end(), [&](const auto& k) { return k.first == side; });
    if (key == kPortKeys.end()) fail("a sub-graph has no '" + side + "' ports");
    if (!name_ok(name))
        fail("'" + name + "' cannot be a port's name: letters, digits and _, not starting with a digit");
    const Doc d(text);
    const auto there = port_side(d, name);
    if (!there) return place(d, {"ports", side}, name + ": { " + key->second + ": " + scalar_text(end, true) + " }");
    if (*there != side || key->second != "to") fail("the sub-graph has a port '" + name + "' already (" + *there + ")");
    const Node* value = port_ends(*pair_of(value_of(value_of(d.root(), "ports"), side), name), "to").value;
    if (value && value->scalar()) {
        if (value->value == end) return text;
        const auto first = value->block ? scalar_text(value->value, true)
                                        : text.substr(value->start, value->end - value->start);
        return replace(d, *value, "[" + first + ", " + scalar_text(end, true) + "]");
    }
    if (!value || !value->seq()) fail("port '" + name + "' is not written in a form that can be added to");
    for (const auto& i : value->items)
        if (i.scalar() && i.value == end) return text;
    return spliced(text, d.insert_into(*value, {}, "- " + scalar_text(end, value->flow)));
}
std::string add_port(const std::string& text, const Arguments& a) {
    return add_port_end(text, a.need("side"), a.need("name"), a.need("end"));
}

// Inner ends out of the sub-graph's ports, and a port whose every end goes with them
std::string drop_port_ends(const std::string& text,
                           const std::function<bool(const std::string& name, const std::string& end)>& goes) {
    const Doc d(text);
    const Node* ports = value_of(d.root(), "ports");
    Splices out;
    const auto add = [&](const Splices& s) { out.insert(out.end(), s.begin(), s.end()); };
    for (const auto& [side, end] : kPortKeys) {
        const Pair* all = pair_of(ports, side);
        if (!all || !all->value.map()) continue;
        std::set<std::size_t> whole;
        for (std::size_t i = 0; i < all->value.pairs.size(); ++i) {
            const Pair& port = all->value.pairs[i];
            const auto ends = port_ends(port, end);
            if (!ends.value) continue;
            const auto going = [&](const Node& n) { return n.scalar() && goes(port.name(), n.value); };
            if (ends.value->scalar()) {
                if (going(*ends.value)) whole.insert(i);
            } else if (ends.value->seq()) {
                const auto& items = ends.value->items;
                if (std::all_of(items.begin(), items.end(), going)) whole.insert(i);
                else add(d.cut(*ends.value, ends.key, [&](std::size_t k) { return going(items[k]); }));
            }
        }
        add(d.cut(all->value, &all->key, [&](std::size_t i) { return whole.count(i) > 0; }));
    }
    return spliced(text, out);
}

// The graphs that place the sub-graph connect its ports by name: they are other files, which are not changed here
std::string rename_port(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    if (!name_ok(to)) fail("'" + to + "' cannot be a port's name: letters, digits and _, not starting with a digit");
    const Doc d(text);
    const auto side = port_side(d, from);
    if (!side) fail("the sub-graph has no port '" + from + "'");
    if (from == to) return text;
    if (const auto taken = port_side(d, to)) fail("the sub-graph has a port '" + to + "' already (" + *taken + ")");
    return replace(d, pair_of(value_of(value_of(d.root(), "ports"), *side), from)->key, to);
}

// Entries out of the probes; a probe left with none goes. only: of that probe, else of each
std::string drop_probe_entries(const std::string& text, const std::function<bool(const std::string&)>& goes,
                               const Optional& only = std::nullopt) {
    const Doc d(text);
    const Pair* pair = pair_of(d.root(), "probes");
    if (!pair || !pair->value.map()) return text;
    const auto& probes = pair->value.pairs;
    Splices out;
    std::set<std::size_t> whole;
    for (std::size_t i = 0; i < probes.size(); ++i) {
        const auto& items = probes[i].value.items;
        if ((only && probes[i].name() != *only) || !probes[i].value.seq()) continue;
        const auto going = [&](const Node& n) { return n.scalar() && goes(n.value); };
        const auto count = static_cast<std::size_t>(std::count_if(items.begin(), items.end(), going));
        if (count == 0) continue;
        if (count == items.size()) {
            whole.insert(i);
            continue;
        }
        const auto cut = d.cut(probes[i].value, &probes[i].key, [&](std::size_t k) { return going(items[k]); });
        out.insert(out.end(), cut.begin(), cut.end());
    }
    const auto cut = d.cut(pair->value, &pair->key, [&](std::size_t i) { return whole.count(i) > 0; });
    out.insert(out.end(), cut.begin(), cut.end());
    return spliced(text, out);
}

std::string add_probe(const std::string& before, const Arguments& a) {
    const auto name = a.need("probe");
    if (!name_ok(name))
        fail("'" + name + "' cannot be a probe's name: letters, digits and _, not starting with a digit");
    std::string text = before;
    for (const auto& entry : a.list("entries")) {
        const Doc d(text);
        const Node* probes = value_of(d.root(), "probes");
        if (!is_empty(probes) && !probes->map()) fail("probes: is not a map: change it in the text");
        const Node* at = value_of(probes, name);
        if (!at) {
            text = place(d, {"probes"}, name + ": [" + scalar_text(entry, true) + "]");
            continue;
        }
        if (!at->seq()) fail("probe '" + name + "' is not a list: change it in the text");
        if (std::any_of(at->items.begin(), at->items.end(),
                        [&](const Node& i) { return i.scalar() && i.value == entry; }))
            continue;
        text = spliced(text, d.insert_into(*at, {}, "- " + scalar_text(entry, at->flow)));
    }
    return text;
}
std::string drop_probe(const std::string& text, const Arguments& a) {
    const auto name = a.need("probe");
    if (const auto entry = a.text("entry"))
        return drop_probe_entries(text, [&](const std::string& e) { return e == *entry; }, name);
    const Doc d(text);
    const Pair* pair = pair_of(d.root(), "probes");
    const Pair* at = pair_of(value_of(pair), name);
    if (!at) fail("there is no probe '" + name + "'");
    return drop(d, pair->value, &pair->key, *at);
}
std::string rename_probe(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    if (!name_ok(to)) fail("'" + to + "' cannot be a probe's name: letters, digits and _, not starting with a digit");
    const Doc d(text);
    const Node* probes = value_of(d.root(), "probes");
    const Pair* at = pair_of(probes, from);
    if (!at) fail("there is no probe '" + from + "'");
    if (from == to) return text;
    if (pair_of(probes, to)) fail("there is a probe '" + to + "' already");
    return replace(d, at->key, to);
}

// ---- Removing ----

// Blocks, resources or URIs (their edges and taps go with them, and their place in a group), edges, boxes with all that
// is in them, and groups, whose blocks stay
std::string remove(const std::string& text, const std::set<std::string>& names,
                   const std::set<std::pair<std::string, std::string>>& edges, const Strings& boxes,
                   const Strings& groups) {
    const Doc d(text);
    auto nodes = names;
    for (const auto& x : declared(d))
        if (x.box && contains(boxes, *x.box)) nodes.insert(x.name());
    const auto gone = [&](const std::string& name) { return nodes.count(name) > 0; };
    const auto gone_item = [&](const Node& n) { return n.scalar() && gone(n.value); };
    auto out = cut_edges(d, [&](const std::string& from, const std::string& to) {
        return edges.count({from, to}) > 0 || gone(node_of(from)) || gone(node_of(to));
    });
    const auto add = [&](const Splices& s) { out.insert(out.end(), s.begin(), s.end()); };

    const auto section = [&](const Pair* p) {
        if (p && p->value.map())
            add(d.cut(p->value, &p->key, [&](std::size_t i) { return gone(p->value.pairs[i].name()); }));
    };
    if (const Pair* all = pair_of(d.root(), "boxes"); all && all->value.map()) {
        add(d.cut(all->value, &all->key, [&](std::size_t i) { return contains(boxes, all->value.pairs[i].name()); }));
        for (const auto& box : all->value.pairs) {
            if (contains(boxes, box.name())) continue;  // went as a whole
            section(pair_of(&box.value, "blocks"));
            section(pair_of(&box.value, "resources"));
        }
    }
    section(pair_of(d.root(), "resources"));

    // Groups: the ones asked for go, and so does one whose every block goes; the others lose those blocks
    if (const Pair* all = pair_of(d.root(), "groups"); all && all->value.map()) {
        const auto goes = [&](const Pair& g) {
            const Node* list = value_of(&g.value, "blocks");
            return contains(groups, g.name()) || (list && list->seq() && !list->items.empty() &&
                                                  std::all_of(list->items.begin(), list->items.end(), gone_item));
        };
        add(d.cut(all->value, &all->key, [&](std::size_t i) { return goes(all->value.pairs[i]); }));
        for (const auto& g : all->value.pairs) {
            const Pair* list = pair_of(&g.value, "blocks");
            if (!goes(g) && list && list->value.seq())
                add(d.cut(list->value, &list->key, [&](std::size_t i) { return gone_item(list->value.items[i]); }));
        }
    }
    if (const Pair* taps = pair_of(d.root(), "taps"); taps && taps->value.seq())
        add(d.cut(taps->value, &taps->key, [&](std::size_t i) {
            const Node& t = taps->value.items[i];
            for (const auto& kind : kTapKinds) {
                const Node* v = value_of(&t, kind);
                if (!v || !v->scalar()) continue;
                if (gone(kind == "resource" ? v->value : before_first(v->value, '/'))) return true;
                if (kind == "output" && gone(node_of(v->value))) return true;
            }
            return false;
        }));
    return spliced(text, out);
}

std::string remove(const std::string& text, const Arguments& a) {
    std::set<std::string> nodes, ports;
    std::set<std::pair<std::string, std::string>> edges, port_edges;
    for (const auto& n : a.list("nodes"))
        if (starts_with(n, kPortScheme)) ports.insert(n.substr(kPortScheme.size()));
        else nodes.insert(n);
    for (const auto& e : a.edges("edges"))
        if (starts_with(e.first, kPortScheme)) port_edges.emplace(e.first.substr(kPortScheme.size()), e.second);
        else if (starts_with(e.second, kPortScheme)) port_edges.emplace(e.second.substr(kPortScheme.size()), e.first);
        else edges.insert(e);
    const auto out = remove(text, nodes, edges, a.list("boxes"), a.list("groups"));
    if (!value_of(Doc(out).root(), "ports") && !value_of(Doc(out).root(), "probes")) return out;
    // A sub-graph's: its ports and probes lose what is gone
    const auto left = drop_port_ends(out, [&](const std::string& name, const std::string& end) {
        return ports.count(name) > 0 || nodes.count(node_of(end)) > 0 || port_edges.count({name, end}) > 0;
    });
    return drop_probe_entries(left,
                              [&](const std::string& entry) { return nodes.count(before_first(entry, '.')) > 0; });
}

// ---- Boxes ----

std::string add_box(const std::string& text, const Arguments& a) {
    const Doc d(text);
    return place(d, {"boxes", new_box_name(d, a.need("name"))}, "blocks: {}");
}
std::string rename_box(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto from = a.need("from"), to = a.need("to");
    const Pair* own = pair_of(value_of(d.root(), "boxes"), from);
    if (!own) fail("there is no box '" + from + "' in this file");
    return from == to ? text : replace(d, own->key, new_box_name(d, to));
}
const Pair& find_box(const Doc& d, const std::string& name) {
    const Pair* box = pair_of(value_of(d.root(), "boxes"), name);
    if (!box || !box->value.map()) fail("there is no box '" + name + "' written as a map in this file");
    return *box;
}
std::string set_box(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto name = a.need("box");
    return set_single(d, {"boxes", name}, find_box(d, name), a.need("key"), a.text("value"), name);
}

// What happens when a box's process crashes. As on_error of a block: report is the default, so it is taken out, and
// with it what only a restart has; restart needs its backoff, which the framework does not choose
std::string set_on_crash(const std::string& before, const Arguments& a) {
    const auto name = a.need("box"), value = a.need("value");
    const auto backoff = a.text("backoff");
    must_be_one_of({"report", "restart"}, value, "on_crash:");
    if (value == "restart" && !backoff)
        fail("on_crash: restart needs restart_backoff (how long to wait before each restart)");
    const Doc d(before);
    const Pair& box = find_box(d, name);
    if (value == "report") {
        const Strings keys = {"on_crash", "restart_backoff", "max_restarts", "restart_window"};
        return spliced(before, d.cut(box.value, &box.key,
                                     [&](std::size_t i) { return contains(keys, box.value.pairs[i].name()); }));
    }
    const auto text = set_single(d, {"boxes", name}, box, "on_crash", value, name);
    const Doc now(text);
    return set_single(now, {"boxes", name}, find_box(now, name), "restart_backoff", backoff, name);
}

// A box's priority:. A field left out stays as written, null (and lock_memory false, and no cpus) takes it out, and
// priority: with its last. nice and realtime are two ways to schedule it: one takes the other out
std::string set_priority(const std::string& before, const Arguments& a) {
    const auto name = a.need("box");
    const Strings path = {"boxes", name, "priority"};
    auto cpus = a.list("cpus");
    for (auto& c : cpus) {
        c = trim(c);
        if (c.empty() || !std::all_of(c.begin(), c.end(), [](unsigned char x) { return std::isdigit(x); }))
            fail("cpus are CPU numbers, 0 or more, not '" + c + "'");
    }
    if (a.text("nice") && a.text("realtime")) fail("a box has nice or realtime, not both");
    std::string text = before;
    {
        const Doc d(text);
        const Node* now = value_of(&find_box(d, name).value, "priority");
        if (!is_empty(now) && !now->map()) fail(name + ".priority is not a map: change it in the text");
    }
    const auto set = [&](const char* key, const Optional& value) {
        text = value ? set_field(text, path, key, *value) : drop_field(text, path, key, 2);
    };
    for (const auto& [key, other] : {std::pair{"nice", "realtime"}, std::pair{"realtime", "nice"}})
        if (a.given(key)) {
            if (a.text(key)) set(other, std::nullopt);
            set(key, a.text(key));
        }
    if (a.given("cpus")) {
        const Doc d(text);
        const Pair* at = pair_of(value_of(&find_box(d, name).value, "priority"), "cpus");
        if (cpus.empty() || !at) set("cpus", cpus.empty() ? std::nullopt : Optional("[" + joined(cpus, ", ") + "]"));
        else text = set_after_colon(d, *at, "[" + joined(cpus, ", ") + "]");
    }
    if (a.given("lock_memory")) set("lock_memory", a.flag("lock_memory", false) ? Optional("true") : std::nullopt);
    return text;
}

std::string set_group_blocks(const std::string& text, const std::string& name, const Strings& blocks);

// What an entry owns goes with it, written as the place it goes to writes
std::string move_to_box(const std::string& before, const Arguments& a) {
    const auto box = a.need("box");
    std::string text = before;
    Strings moved;
    for (const auto& name : a.list("nodes")) {
        const Doc d(text);
        const auto all = declared(d);
        const auto from = std::find_if(all.begin(), all.end(), [&](const Declared& x) { return x.name() == name; });
        if (from == all.end()) fail("there is no '" + name + "' in this file");
        if (from->box == box) continue;
        if (!pair_of(value_of(d.root(), "boxes"), box)) fail("there is no box '" + box + "' in this file");
        const Strings path = {"boxes", box, from->section};
        // At the same offset the taking out comes first: it applies to the text as it is
        auto out = d.cut(*from->owner, from->owner_key, *from->pair);
        const auto in = d.place(path, d.moved_entry(*from->owner, from->index(), d.flow_on_the_way(path)));
        out.insert(out.end(), in.begin(), in.end());
        text = spliced(text, out);
        moved.push_back(name);
    }
    // A group runs in one box: what moves to another leaves its group
    std::vector<std::pair<std::string, Strings>> leaving;
    {
        const Doc d(text);
        const Node* groups = value_of(d.root(), "groups");
        if (groups && groups->map())
            for (const auto& g : groups->pairs) {
                const Node* list = value_of(&g.value, "blocks");
                if (!list || !list->seq()) continue;
                Strings stay;
                for (const auto& i : list->items)
                    if (!contains(moved, i.value)) stay.push_back(i.value);
                if (stay.size() < list->items.size()) leaving.emplace_back(g.name(), stay);
            }
    }
    for (const auto& [group, stay] : leaving) text = set_group_blocks(text, group, stay);
    return text;
}

// ---- Renaming ----

// A block or a resource, wherever the file names it: its edges, taps and groups; and a sub-graph's ports and probes
std::string rename(const std::string& text, const Arguments& a) {
    const auto from = a.need("from"), to = a.need("to");
    if (!name_ok(to)) fail("'" + to + "' cannot be a name: letters, digits and _, not starting with a digit");
    const Doc d(text);
    Splices out;
    bool taken = false;
    for (const auto& x : declared(d)) {
        if (x.name() == from) out.push_back({x.pair->key.start, x.pair->key.end, to});
        taken = taken || x.name() == to;
    }
    if (out.empty()) fail("there is no '" + from + "' in this file");
    if (from == to) return text;
    if (taken) fail("'" + to + "' is already in this graph");

    // The name as a whole, at the start of an endpoint: not x.name, not config://name.yaml, not name_2
    const auto in_endpoint = [&](const Node* n) {
        if (!n || !n->string()) return;
        const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        const auto start = d.source_start(*n);
        const auto source = text.substr(start, n->end - start);
        std::string now;
        std::size_t done = 0;
        for (std::size_t i = 0; (i = source.find(from, i)) != std::string::npos;) {
            const auto end = i + from.size();
            const bool starts = i == 0 ||
                                !(word(source[i - 1]) || std::string("/:.#-").find(source[i - 1]) != std::string::npos);
            const bool ends = end == source.size() ||
                              !(word(source[end]) || std::string("/:#-").find(source[end]) != std::string::npos);
            if (starts && ends) {
                now += source.substr(done, i - done) + to;
                done = i = end;
            } else {
                ++i;
            }
        }
        if (done > 0) out.push_back({start, n->end, now + source.substr(done)});
    };
    each_endpoint(d, in_endpoint);
    if (const Node* taps = value_of(d.root(), "taps"); taps && taps->seq())
        for (const auto& t : taps->items) {
            in_endpoint(value_of(&t, "output"));
            in_endpoint(value_of(&t, "resource"));
            // A tree's trace names its block, a tree's key is block/key: the name before the slash is the block's.
            // Inside a sub-graph instance (<instance>/<block>...) it is the instance's
            for (const char* field : {"trace", "output", "key", "probe"}) {
                const Node* v = value_of(&t, field);
                if (!v || !v->string()) continue;
                const bool whole = std::string(field) == "trace" && v->value == from;
                if (!whole && !starts_with(v->value, from + "/")) continue;
                const auto at = text.find(from, d.source_start(*v));
                out.push_back({at, at + from.size(), to});
            }
        }
    if (const Node* groups = value_of(d.root(), "groups"); groups && groups->map())
        for (const auto& g : groups->pairs)
            if (const Node* list = value_of(&g.value, "blocks"); list && list->seq())
                for (const auto& i : list->items) in_endpoint(&i);

    const auto inner = [&](const Node* n, bool in_flow, const std::string& name) {
        if (n && n->scalar() && name == from)
            out.push_back(d.over(*n, scalar_text(to + n->value.substr(from.size()), in_flow)));
    };
    const Node* ports = value_of(d.root(), "ports");
    for (const auto& [side, end] : kPortKeys)
        if (const Node* all = value_of(ports, side); all && all->map())
            for (const auto& port : all->pairs) {
                const Node* v = port_ends(port, end).value;
                if (!v) continue;
                if (v->scalar()) inner(v, true, node_of(v->value));
                for (const auto& i : v->items) inner(&i, v->flow, node_of(i.value));
            }
    // A probe's entries: block.port, or a behavior block's trace (block)
    if (const Node* probes = value_of(d.root(), "probes"); probes && probes->map())
        for (const auto& probe : probes->pairs)
            for (const auto& i : probe.value.items) inner(&i, probe.value.flow, before_first(i.value, '.'));
    return spliced(text, out);
}

// ---- Groups ----

const Pair& find_group(const Doc& d, const std::string& name) {
    const Pair* g = pair_of(value_of(d.root(), "groups"), name);
    if (!g || !g->value.map()) fail("there is no group '" + name + "' written as a map in this file");
    return *g;
}

void must_be_a_new_group(const Doc& d, const std::string& name) {
    if (!fw::internal::plain_name(name))
        fail("'" + name + "' cannot be a group's name: letters, digits and _, starting with a letter");
    if (pair_of(value_of(d.root(), "groups"), name)) fail("there is a group '" + name + "' already");
}
std::string rename_group(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto from = a.need("from"), to = a.need("to");
    const Pair& g = find_group(d, from);
    if (from == to) return text;
    must_be_a_new_group(d, to);
    return replace(d, g.key, to);
}

// One line, so the file shows the group at a glance: arm_loop: { period: 2ms, blocks: [enc, pid, motor] }
std::string add_group(const std::string& text, const Arguments& a) {
    const auto name = a.need("name");
    const Doc d(text);
    must_be_a_new_group(d, name);
    auto fields = "period: " + a.need("period") + ", blocks: [" + joined(a.list("blocks"), ", ") + "]";
    for (const char* key : {"jitter_warn", "rt_priority", "cpu"})
        if (const auto v = a.text(key)) fields += std::string(", ") + key + ": " + *v;
    return place(d, {"groups"}, name + ": { " + fields + " }");
}

// Its blocks, written again as one list; the rest of its lines stay. With none it goes
std::string set_group_blocks(const std::string& text, const std::string& name, const Strings& blocks) {
    const Doc d(text);
    const Pair& g = find_group(d, name);
    if (blocks.empty()) return remove(text, {}, {}, {}, {name});
    const auto list = "[" + joined(blocks, ", ") + "]";
    const Pair* at = pair_of(&g.value, "blocks");
    return at ? set_after_colon(d, *at, list) : place(d, {"groups", name}, "blocks: " + list);
}
std::string set_group_blocks(const std::string& text, const Arguments& a) {
    return set_group_blocks(text, a.need("group"), a.list("blocks"));
}
std::string set_group(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto name = a.need("group");
    return set_single(d, {"groups", name}, find_group(d, name), a.need("key"), a.text("value"), name);
}

// ---- The graph's own settings ----

// A line of its own at the top, after the line of the first of these keys that is there; none of them: no place
std::optional<std::string> after_key(const Doc& d, const Strings& keys, const std::string& line) {
    if (!d.root() || d.root()->flow) return std::nullopt;
    for (const auto& key : keys) {
        const Pair* head = pair_of(d.root(), key);
        if (!head) continue;
        const std::string pad(d.column(head->key), ' ');
        Strings lines = split(line, '\n');
        for (auto& l : lines) l = pad + l;
        return spliced(d.text, {d.insert_line(d.content_end(head->value), joined(lines, d.eol()))});
    }
    return std::nullopt;
}

// Without use_sim_time a graph with an mcap driver is refused: the clock is the recording's. Off is the default, so it
// is taken out rather than written
std::string set_sim_time(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const Pair* at = pair_of(d.root(), "use_sim_time");
    if (!a.flag("on", true)) return at ? drop(d, *d.root(), nullptr, *at) : text;
    if (at) {
        if (!scalar_string(&at->value)) fail("use_sim_time: is not true or false: change it in the text");
        return at->value.is_true() ? text : replace(d, at->value, "true");
    }
    if (const auto out = after_key(d, {"ros_distro", "version"}, "use_sim_time: true")) return *out;
    return place(d, {}, "use_sim_time: true");
}

// A setting of the graph itself. What it is without is taken out rather than written, as use_sim_time's is
std::string set_graph(const std::string& text, const Arguments& a) {
    const auto key = a.need("key");
    must_be_one_of({"mode", "cores", "ros_distro"}, key, "a setting of the graph itself");
    const auto value = a.text("value");
    if (!value && key == "ros_distro") fail("a graph needs its ros_distro: the ROS distribution it is for");
    if (value && key == "mode") must_be_one_of({"service", "job"}, *value, "mode:");
    if (value && key == "cores") whole_number(a, "value", "cores:");
    const Doc d(text);
    const Pair* at = pair_of(d.root(), key);
    const auto now = at ? scalar_string(&at->value) : std::nullopt;
    if (!value || *value == "service") return at && now != value ? drop(d, *d.root(), nullptr, *at) : text;
    if (at) {
        if (!now) fail(key + ": is not a single value: change it in the text");
        return replace(d, at->value, scalar_text(*value, false));
    }
    const auto line = key + ": " + scalar_text(*value, false);
    Strings above = {"version"};
    if (key != "ros_distro") above.insert(above.begin(), {"use_sim_time", "ros_distro"});
    if (key == "cores") above.insert(above.begin(), "mode");
    if (const auto out = after_key(d, above, line)) return *out;
    return place(d, {}, line);
}

// A sub-graph file's description, as its library entry and the graph that places it show it: under version:
std::string set_description(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const Pair* at = pair_of(d.root(), "description");
    const auto value = a.text("value");
    if (!value || trim(*value).empty()) return at ? drop(d, *d.root(), nullptr, *at) : text;
    const auto written = yaml_text::plain_or_quoted(trim(*value), false);
    if (at) return set_after_colon(d, *at, written);
    if (const auto out = after_key(d, {"version"}, "description: " + written)) return *out;
    return place(d, {}, "description: " + written);
}

// The world's settings: sim: mode or step_timeout, in place, added, or taken out. A new sim: goes after robots:, as the
// guide writes it. A sim: left with nothing goes too when a block bound to the world still gives the graph its sim
// target; else it stays as sim: {}, which does
std::string set_sim(const std::string& text, const std::string& key, const Optional& value) {
    if (key != "mode" && key != "step_timeout") fail("sim: has mode and step_timeout, not '" + key + "'");
    const Doc d(text);
    const Pair* sim = pair_of(d.root(), "sim");
    if (sim && !is_empty(&sim->value) && !sim->value.map()) fail("sim: is not a map: change it in the text");
    const Pair* at = pair_of(value_of(sim), key);
    if (!value) {
        if (!at) return text;
        const auto all = declared(d);
        const bool bound = std::any_of(all.begin(), all.end(), [](const Declared& x) {
            return x.section == "blocks" && !is_empty(value_of(&x.pair->value, "sim"));
        });
        if (sim->value.pairs.size() > 1 || !bound || d.root()->pairs.size() == 1)
            return drop(d, sim->value, &sim->key, *at);
        return drop(d, *d.root(), nullptr, *sim);
    }
    const bool flow = sim && sim->value.map() && sim->value.flow;
    if (at) {
        if (!scalar_string(&at->value)) fail("sim: " + key + " is not a single value: change it in the text");
        return replace(d, at->value, scalar_text(*value, flow));
    }
    if (sim) return place(d, {"sim"}, key + ": " + scalar_text(*value, flow));
    const auto line = "sim: { " + key + ": " + scalar_text(*value, true) + " }";
    if (const auto out = after_key(d, {"robots"}, line)) return *out;
    return place(d, {}, line);
}
std::string set_sim(const std::string& text, const Arguments& a) {
    return set_sim(text, a.need("key"), a.text("value"));
}

std::string robot_fields(const Arguments& a) {
    std::string out = "{ kind: " + scalar_text(a.need("kind"), true);
    for (const char* key : {"path", "instance"})
        if (const auto v = a.text(key); v && !v->empty()) out += std::string(", ") + key + ": " + scalar_text(*v, true);
    return out + " }";
}
const Pair* robot_of(const Doc& d) {
    const Node* robots = value_of(d.root(), "robots");
    return robots && robots->map() && !robots->pairs.empty() ? &robots->pairs[0] : nullptr;
}

// The graph's robot: robots: <name>: { kind, path, instance }. A graph has one robot: with another there already it is
// refused. sim_mode: also sim: with the world's mode, when the graph has none
std::string add_robot(const std::string& text, const Arguments& a) {
    const auto name = a.text("name").value_or(a.text("instance").value_or(a.need("kind")));
    const Doc d(text);
    const Pair* robots = pair_of(d.root(), "robots");
    if (robots && !is_empty(&robots->value) && !robots->value.map())
        fail("robots: is not a map: change it in the text");
    if (const Pair* r = robot_of(d)) {
        for (const auto& other : robots->value.pairs)
            if (other.name() != name)
                fail("the graph has the robot " + other.name() + " already: multi-robot is not supported yet");
        (void)r;
        return text;  // there already
    }
    const auto entry = name + ": " + robot_fields(a);
    // A new robots: goes near the top, as the guide writes a graph; else at the end
    std::optional<std::string> out;
    if (!robots) out = after_key(d, {"ros_distro", "version"}, "robots:\n  " + entry);
    if (!out) out = place(d, {"robots"}, entry);
    const auto mode = a.text("sim_mode");
    return mode && !pair_of(Doc(*out).root(), "sim") ? set_sim(*out, "mode", mode) : *out;
}
// Another robot in its place. Its name in the graph stays (the robot:// lines name it)
std::string replace_robot(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const Pair* robot = robot_of(d);
    if (!robot) return add_robot(text, a);
    if (!robot->value.written()) fail("robots: " + robot->name() + " has no value to change: change it in the text");
    return replace(d, robot->value, robot_fields(a));
}
// The robot's name in the graph: in robots:, the robot:// connections and the robot: of a block
std::string rename_robot(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const auto to = a.need("name");
    const Pair* robot = robot_of(d);
    if (!robot) fail("the graph has no robot yet: Add robot… first");
    if (to.empty() || !std::all_of(to.begin(), to.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || std::isdigit(c) || c == '_';
        }))
        fail("'" + to + "' cannot be a robot's name: a-z, 0-9 and _");
    if (robot->name() == to) return text;
    Splices out = {{robot->key.start, robot->key.end, to}};
    const std::string uri = "robot://" + robot->name();
    const auto in_endpoint = [&](const Node* n) {
        if (!n || !n->string()) return;
        const auto start = d.source_start(*n);
        for (auto i = text.find(uri, start); i != std::string::npos && i < n->end; i = text.find(uri, i + 1))
            if (const auto end = i + uri.size(); end == n->end || text[end] == '/')
                out.push_back({end - robot->name().size(), end, to});
    };
    each_endpoint(d, in_endpoint);
    for (const auto& x : declared(d))
        if (const Node* of = value_of(&x.pair->value, "robot");
            x.section == "blocks" && scalar_string(of) == robot->name())
            out.push_back(d.over(*of, to));
    return spliced(text, out);
}

// The world's instance the graph drives (a world with several robots of its kind): in the robots: entry, its one place
std::string set_instance(const std::string& text, const Arguments& a) {
    const Doc d(text);
    const Pair* robot = robot_of(d);
    if (!robot) fail("the graph has no robot yet: Add robot… first (its instance is in its robots: entry)");
    if (!robot->value.map()) fail("robots: " + robot->name() + " is not a map: change it in the text");
    const Pair* at = pair_of(&robot->value, "instance");
    const auto instance = a.text("instance");
    if (!instance) return at ? drop(d, robot->value, &robot->key, *at) : text;
    const auto written = scalar_text(*instance, robot->value.flow);
    if (at && at->value.scalar()) return replace(d, at->value, written);
    return place(d, {"robots", robot->name()}, "instance: " + written);
}

// The connections from an output and its taps taken out
std::string drop_output_uses(const std::string& text, const std::string& output) {
    const Doc d(text);
    auto out = cut_edges(d, [&](const std::string& from, const std::string&) { return from == output; });
    if (const Pair* taps = pair_of(d.root(), "taps"); taps && taps->value.seq()) {
        const auto cut = d.cut(taps->value, &taps->key, [&](std::size_t i) {
            return scalar_string(value_of(&taps->value.items[i], "output")) == output;
        });
        out.insert(out.end(), cut.begin(), cut.end());
    }
    return spliced(text, out);
}

// A port of a block bound to one of the robot's resources, in the block's sim:. Unbound, sim: goes with its last
// binding. The bindings of a block only in the world, which names no kind, are its ports: one goes with its
// connections and taps, and the last one with the block
std::string bind_sim(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), port = a.need("port");
    if (const auto resource = a.text("resource")) return set_block_map_key(text, name, "sim", port, *resource);
    {
        const Doc d(text);
        for (const auto& x : declared(d)) {
            if (x.section != "blocks" || x.name() != name || !x.pair->value.map()) continue;
            const Node* sim = value_of(&x.pair->value, "sim");
            const bool world_only = !pair_of(&x.pair->value, "subgraph") &&
                                    std::none_of(kBlockKinds.begin(), kBlockKinds.end(),
                                                 [&](const auto& k) { return pair_of(&x.pair->value, k); });
            if (world_only && sim && sim->map() && pair_of(sim, port))
                return sim->pairs.size() == 1
                           ? remove(text, {name}, {}, {}, {})
                           : drop_block_map_key(drop_output_uses(text, name + "." + port), name, "sim", port);
            break;
        }
    }
    return drop_block_map_key(text, name, "sim", port);
}
// A FW_HARDWARE field filled from another of the robot's entries; none: from the entry of its own name
std::string map_hardware(const std::string& text, const Arguments& a) {
    const auto name = a.need("block"), field = a.need("field");
    if (const auto entry = a.text("entry")) return set_block_map_key(text, name, "hardware", field, *entry);
    return drop_block_map_key(text, name, "hardware", field);
}
// A block only in the world, with one output bound to a resource: ground truth, say
std::string add_sim_block(const std::string& text, const Arguments& a) {
    const Doc d(text);
    must_be_new(d, a.need("name"));
    return place(d, {"boxes", box_for(d, a.text("box"), false), "blocks"},
                 a.need("name") + ": { sim: { " + a.need("port") + ": " + scalar_text(a.need("resource"), true) +
                     " }, targets: [sim] }");
}

// ---- A sub-graph file as a graph ----

// Every operation knows a graph, whose blocks are in boxes; a *.subgraph.yaml has its blocks and resources at the top,
// as the one box that places it will run them. So those two sections are moved, text and all, under one box, and moved
// out again after the edit. Only indentation changes, both ways: comments and the way each line is written stay
const std::string kSubgraphBox = "subgraph";
struct Section {
    std::string key;  // empty: what comes before the first top-level key
    Strings lines;
    bool moved() const { return key == "blocks" || key == "resources"; }
};
// "<key>:" and then a blank or the line's end, after `indent` spaces; the key, or ""
std::string key_of_line(const std::string& line, std::size_t indent) {
    std::size_t i = indent;
    while (i < line.size() && (std::isalnum(static_cast<unsigned char>(line[i])) || line[i] == '_' || line[i] == '-'))
        ++i;
    const auto key = line.substr(std::min(indent, line.size()), i - std::min(indent, line.size()));
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (key.empty() || std::isdigit(static_cast<unsigned char>(key[0])) || key[0] == '-' || i >= line.size() ||
        line[i] != ':')
        return "";
    return i + 1 == line.size() || std::isspace(static_cast<unsigned char>(line[i + 1])) ? key : "";
}
std::vector<Section> sections(const std::string& text) {
    std::vector<Section> out(1);
    for (const auto& line : split(text, '\n')) {
        if (const auto key = key_of_line(line, 0); !key.empty()) out.push_back({key, {}});
        out.back().lines.push_back(line);
    }
    if (out.front().lines.empty()) out.erase(out.begin());
    return out;
}
std::string text_of(const std::vector<Section>& all) {
    Strings lines;
    for (const auto& s : all) lines.insert(lines.end(), s.lines.begin(), s.lines.end());
    return joined(lines, "\n");
}

std::string subgraph_to_graph(const std::string& text) {
    const auto all = sections(text);
    for (const auto& s : all)
        if (s.key == "boxes") return text;
    Section box{"boxes", {"boxes:", "  " + kSubgraphBox + ":"}};
    for (const auto& s : all)
        if (s.moved())
            for (const auto& l : s.lines) box.lines.push_back(trim(l).empty() ? l : "    " + l);
    std::vector<Section> out;
    bool placed = false;
    for (const auto& s : all) {
        if (!s.moved()) out.push_back(s);
        else if (!placed) out.push_back(box), placed = true;
    }
    if (placed) return text_of(out);
    box.lines.push_back("    blocks: {}");
    return text + (text.empty() || text.back() == '\n' ? "" : "\n") + text_of({box}) + "\n";
}

std::string graph_to_subgraph(const std::string& text) {
    auto all = sections(text);
    const auto boxes = std::find_if(all.begin(), all.end(), [](const Section& s) { return s.key == "boxes"; });
    if (boxes == all.end()) return text;
    if (const auto after = trim(boxes->lines[0].substr(boxes->lines[0].find(':') + 1));
        !after.empty() && after[0] != '#')
        fail("a sub-graph keeps its blocks at its top, not in a box written in one line");
    Strings out;
    int count = 0;
    for (std::size_t i = 1; i < boxes->lines.size(); ++i) {
        const auto& line = boxes->lines[i];
        const auto said = trim(line);
        const auto indent = std::min(line.find_first_not_of(" \t\r"), line.size());
        if (!said.empty() && said[0] != '#') {
            if (indent <= 2) {
                const auto rest = trim(said.substr(std::min(said.find(':') + 1, said.size())));
                if (key_of_line(line, indent) != kSubgraphBox || (!rest.empty() && rest[0] != '#') || ++count > 1)
                    fail("a sub-graph runs in the one box that places it: '" + said + "' cannot be added");
                continue;
            }
            const auto key = indent == 4 ? trim(before_first(said, ':')) : "blocks";
            if (key != "blocks" && key != "resources")
                fail("a sub-graph's box has only blocks and resources: '" + said + "' cannot be in it");
        }
        out.push_back(line.substr(std::min<std::size_t>({4, line.find_first_not_of(' '), line.size()})));
    }
    boxes->lines = out;
    return text_of(all);
}

// ---- The operations ----

using Kind = Parameter::Kind;
const Parameter kBlock{"block", Kind::text, true, "the block"};
const Parameter kPort{"port", Kind::text, true, "its port"};
const Parameter kBox{"box", Kind::text, false, "the box it goes in (the first)"};
const Parameter kNewBox{"new_box", Kind::flag, false, "true: that box is made for it"};
const Parameter kFrom{"from", Kind::text, true, "block.port, a resource or a URI"};
const Parameter kTo{"to", Kind::text, true, "block.port or a URI"};

// Of a name with overloads, the one that is an operation
using Run = std::string (*)(const std::string&, const Arguments&);

}  // namespace

const std::vector<Operation>& operations() {
    static const std::vector<Operation> all = {
        {"add_block",
         {{"name", Kind::text, true, "its name in the graph"},
          {"kind", Kind::text, true, "algorithm, driver, device, ros, transport, tree or subgraph"},
          {"type", Kind::text, true, "the block's type, or the tree's or sub-graph's file"},
          kBox,
          kNewBox,
          {"files", Kind::list, false, "the recordings a driver plays"},
          {"topics", Kind::map, false, "a ROS boundary's topics, by port"},
          {"service", Kind::text, false, "a ROS boundary's service"},
          {"timeout", Kind::text, false, "the service's"}},
         "a block in a box",
         Run{add_block}},
        {"add_resource",
         {{"name", Kind::text, true, "its name in the graph"},
          {"type", Kind::text, false, "its type"},
          {"plugin", Kind::text, false, "or the file it opens, a URI"},
          kBox,
          kNewBox},
         "a resource in a box",
         add_resource},
        {"replace_block",
         {kBlock, {"kind", Kind::text, true, "the new kind"}, {"type", Kind::text, true, "the new type"}},
         "another type in a block's place; its name, edges and other keys stay",
         replace_block},
        {"rename",
         {{"from", Kind::text, true, "a block or a resource"}, {"to", Kind::text, true, "its new name"}},
         "a block or a resource, in its edges, taps, groups and ports too",
         rename},
        {"remove",
         {{"nodes", Kind::list, false, "blocks, resources, URIs; a sub-graph's port as port://<name>"},
          {"edges", Kind::edges, false, "connections"},
          {"boxes", Kind::list, false, "boxes, with all that is in them"},
          {"groups", Kind::list, false, "groups; their blocks stay"}},
         "takes things out, and with a block its edges, taps and place in a group",
         Run{remove}},
        {"connect", {kFrom, kTo}, "an edge", connect},
        {"set_edge_qos",
         {kFrom,
          kTo,
          {"reliability", Kind::text, false, "reliable or best_effort; empty: taken out"},
          {"depth", Kind::number, false, "empty: taken out"}},
         "a connection's qos:",
         set_edge_qos},
        {"set_edge_link",
         {kFrom, kTo, {"link", Kind::text, false, "shm or ros; empty: the run's profile decides"}},
         "how a connection between boxes travels",
         set_edge_link},
        {"set_edge_queue",
         {kFrom,
          kTo,
          {"depth", Kind::number, false, "empty or left out: taken out"},
          {"policy", Kind::text, false, "drop_oldest or drop_newest; empty: taken out"}},
         "the queue of a connection into a URI",
         set_edge_queue},
        {"set_queue",
         {kBlock,
          kPort,
          {"depth", Kind::number, false, "empty or left out: the block's own queue again"},
          {"policy", Kind::text, false, "empty: taken out"}},
         "an input's queue",
         set_queue},
        {"set_on_error",
         {kBlock,
          {"value", Kind::text, true, "report, restart or stop_box"},
          {"backoff", Kind::text, false, "how long restart waits first"}},
         "what a block in error does",
         set_on_error},
        {"set_block",
         {kBlock,
          {"key", Kind::text, true, "threads, period, actuate, op, max_restarts or restart_window"},
          {"value", Kind::text, false, "empty: taken out"}},
         "a setting of a block that is a single value",
         set_block},
        {"set_input",
         {kBlock,
          kPort,
          {"key", Kind::text, true, "max_wait, input_timeout, watchdog or init"},
          {"value", Kind::text, false, "empty: taken out"}},
         "a setting of a block's input",
         set_input},
        {"set_targets",
         {kBlock, {"targets", Kind::list, false, "real, sim; empty: both"}},
         "the targets a block is in",
         set_targets},
        {"set_files", {kBlock, {"files", Kind::list, true, "URIs"}}, "the recordings a driver plays", set_files},
        {"set_ros",
         {kBlock,
          {"map", Kind::text, true, "topics or service"},
          {"key", Kind::text, true, "the port, or name"},
          {"value", Kind::text, true, "the topic, or the service"}},
         "what a ROS boundary is bound to",
         set_ros},
        {"set_topic_options",
         {kBlock,
          kPort,
          {"stamp", Kind::text, false, "empty: taken out, as the others"},
          {"static", Kind::flag, false, "a TF output's"},
          {"reliability", Kind::text, false, "reliable or best_effort"},
          {"depth", Kind::number, false, "the queue of the QoS"},
          {"durability", Kind::text, false, "volatile or transient_local"}},
         "the options of a ROS boundary's topic",
         set_topic_options},
        {"set_service_option",
         {kBlock,
          {"key", Kind::text, true, "timeout or max_inflight"},
          {"value", Kind::text, false, "empty: taken out"}},
         "an option of a ROS boundary's service",
         set_service_option},
        {"set_resource",
         {{"resource", Kind::text, true, "the resource"},
          {"key", Kind::text, true, "policy, store, keep, ..."},
          {"value", Kind::text, false, "empty: taken out"}},
         "an option of a resource",
         set_resource},
        {"set_tap",
         {{"kind", Kind::text, true, "output, resource, trace, key or probe"},
          {"ref", Kind::text, true, "block.port, the resource, the tree, tree/key or instance/probe"},
          {"switch", Kind::text, true, "record or publish"},
          {"on", Kind::flag, false, "true unless given"},
          {"period", Kind::text, false, "a resource's: how often (1s)"}},
         "a tap that every run has",
         set_tap},
        {"set_tap_option",
         {{"kind", Kind::text, true, "resource or trace"},
          {"ref", Kind::text, true, "the resource, or the tree"},
          {"key", Kind::text, true, "period (a resource's) or checkpoint (a trace's)"},
          {"value", Kind::text, false, "empty: taken out"}},
         "how often a tap of the file is sampled, or writes its whole state",
         set_tap_option},
        {"add_box", {{"name", Kind::text, true, "its name"}}, "an empty box", add_box},
        {"rename_box",
         {{"from", Kind::text, true, "the box"}, {"to", Kind::text, true, "its new name"}},
         "a box",
         rename_box},
        {"set_box",
         {{"box", Kind::text, true, "the box"},
          {"key", Kind::text, true, "workers, ..."},
          {"value", Kind::text, false, "empty: taken out"}},
         "a setting of a box that is a single value",
         set_box},
        {"set_on_crash",
         {{"box", Kind::text, true, "the box"},
          {"value", Kind::text, true, "report or restart"},
          {"backoff", Kind::text, false, "how long restart waits first"}},
         "what happens when a box's process crashes",
         set_on_crash},
        {"set_priority",
         {{"box", Kind::text, true, "the box"},
          {"nice", Kind::number, false, "-20 to 19; empty: taken out, as the others"},
          {"realtime", Kind::number, false, "1 to 99, in place of nice"},
          {"cpus", Kind::list, false, "the CPUs its process runs on"},
          {"lock_memory", Kind::flag, false, "its memory is never paged out"}},
         "the priority of a box's process",
         set_priority},
        {"move_to_box",
         {{"nodes", Kind::list, true, "blocks and resources"}, {"box", Kind::text, true, "where they go"}},
         "blocks and resources to another box, and out of their group",
         move_to_box},
        {"add_group",
         {{"name", Kind::text, true, "its name"},
          {"blocks", Kind::list, true, "its blocks, in the order they run"},
          {"period", Kind::text, true, "2ms"},
          {"jitter_warn", Kind::text, false, "10%"},
          {"rt_priority", Kind::number, false, "1 to 99"},
          {"cpu", Kind::number, false, "the CPU it is pinned to"}},
         "a control-loop group",
         add_group},
        {"rename_group",
         {{"from", Kind::text, true, "the group"}, {"to", Kind::text, true, "its new name"}},
         "a group",
         rename_group},
        {"set_group_blocks",
         {{"group", Kind::text, true, "the group"}, {"blocks", Kind::list, true, "empty: the group goes"}},
         "the blocks of a group",
         Run{set_group_blocks}},
        {"set_group",
         {{"group", Kind::text, true, "the group"},
          {"key", Kind::text, true, "period, jitter_warn, rt_priority or cpu"},
          {"value", Kind::text, false, "empty: taken out"}},
         "a setting of a group",
         set_group},
        {"set_sim_time", {{"on", Kind::flag, false, "true unless given"}}, "use_sim_time:", set_sim_time},
        {"set_graph",
         {{"key", Kind::text, true, "mode, cores or ros_distro"},
          {"value", Kind::text, false,
           "service or job; the cores of the machine it is for; its ROS distribution; empty: taken out"}},
         "a setting of the graph itself",
         set_graph},
        {"set_description",
         {{"value", Kind::text, false, "empty: taken out"}},
         "what a sub-graph file says it does",
         set_description},
        {"set_sim",
         {{"key", Kind::text, true, "mode or step_timeout"}, {"value", Kind::text, false, "empty: taken out"}},
         "a setting of the simulated world",
         Run{set_sim}},
        {"add_robot",
         {{"kind", Kind::text, true, "the robot's kind"},
          {"name", Kind::text, false, "its name in the graph (its instance, or its kind)"},
          {"path", Kind::text, false, "its folder, when it is not in /robots"},
          {"instance", Kind::text, false, "the world's"},
          {"sim_mode", Kind::text, false, "sim: with this mode, when the graph has none"}},
         "the graph's robot",
         add_robot},
        {"replace_robot",
         {{"kind", Kind::text, true, "the robot's kind"},
          {"path", Kind::text, false, "its folder"},
          {"instance", Kind::text, false, "the world's"}},
         "another robot under the name of the one there",
         replace_robot},
        {"rename_robot",
         {{"name", Kind::text, true, "its new name"}},
         "the graph's robot, in the connections to its hardware too",
         rename_robot},
        {"set_instance",
         {{"instance", Kind::text, false, "empty: taken out"}},
         "which of the world's robots the graph drives",
         set_instance},
        {"bind_sim",
         {kBlock, kPort, {"resource", Kind::text, false, "robot://<robot>/<resource>; empty: unbound"}},
         "a port to a resource of the robot in the world",
         bind_sim},
        {"add_sim_block",
         {{"name", Kind::text, true, "its name in the graph"},
          kPort,
          {"resource", Kind::text, true, "what it is"},
          kBox},
         "a block only in the world, with one output",
         add_sim_block},
        {"map_hardware",
         {kBlock,
          {"field", Kind::text, true, "of its FW_HARDWARE"},
          {"entry", Kind::text, false, "the robot's; empty: the one of the field's name"}},
         "where a hardware field comes from",
         map_hardware},
        {"add_port",
         {{"side", Kind::text, true, "inputs, outputs, resources, calls, serves or sim"},
          {"name", Kind::text, true, "its name"},
          {"end", Kind::text, true, "the inner block.port"}},
         "a port of a sub-graph file",
         add_port},
        {"rename_port",
         {{"from", Kind::text, true, "the port"}, {"to", Kind::text, true, "its new name"}},
         "a port of a sub-graph file; the graphs that place it are not changed",
         rename_port},
        {"add_probe",
         {{"probe", Kind::text, true, "its name"}, {"entries", Kind::list, true, "block.port, or a tree's block"}},
         "entries to a probe of a sub-graph file, which is made when it is not there",
         add_probe},
        {"drop_probe",
         {{"probe", Kind::text, true, "the probe"}, {"entry", Kind::text, false, "only this entry of it"}},
         "a probe, or one entry of it",
         drop_probe},
        {"rename_probe",
         {{"from", Kind::text, true, "the probe"}, {"to", Kind::text, true, "its new name"}},
         "a probe",
         rename_probe},
    };
    return all;
}

std::string edit(const std::string& file, const Json& ops, bool subgraph) {
    std::string text = file;
    const yaml_text::Form form(text);
    if (!subgraph) return form.back(run_operations(operations(), text, ops));
    return form.back(graph_to_subgraph(run_operations(operations(), subgraph_to_graph(text), ops)));
}

std::string empty_graph(const std::string& ros_distro) {
    return "version: 1\nros_distro: " + scalar_text(ros_distro, false) +
           "\nboxes:\n  main:\n    blocks: {}\nedges: []\n";
}

// ---- Extract to Subgraph ----

// Every connection that crossed the selection's edge goes through a port of the sub-graph: data (and config:// and
// hardware URIs) into an input, out of an output, a resource of the box into a resources port, a call out into a calls
// port and a call in into a serves port. Edges among the chosen blocks, and the groups made only of them, move into the
// file. The graph's taps of the chosen blocks stay the graph's: they name the instance (its port, or the block inside
// it), and the file gets none: what a graph records is its own, not the sub-graph's
Extracted extract(const std::string& whole, const Strings& blocks, const std::string& instance, const std::string& ref,
                  const std::map<std::string, std::string>& roles, const std::string& description, bool subgraph) {
    std::string text = whole;
    const yaml_text::Form form(text);
    if (subgraph) text = subgraph_to_graph(text);
    const auto port_name = [](const std::string& s) {
        return name_ok(s) && std::none_of(s.begin(), s.end(), [](unsigned char c) { return std::isupper(c); });
    };
    if (blocks.empty()) fail("choose the blocks to extract");
    if (!port_name(instance)) fail("'" + instance + "' cannot be an instance's name: lower-case letters, digits and _");
    const Doc d(text);
    const auto chosen = [&](const std::string& name) { return contains(blocks, name); };

    // Where each one is: all in one box, and blocks rather than resources
    Optional box;
    std::map<std::string, Declared> found;
    for (const auto& x : declared(d)) {
        if (x.section != "blocks" || !chosen(x.name())) continue;
        if (box && box != x.box)
            fail("the blocks are in different boxes ('" + *box + "' and '" + *x.box + "'): a sub-graph runs in one");
        box = x.box;
        const Node& map = x.pair->value;
        if (!map.map()) fail("'" + x.name() + "' is not written as a block");
        if (pair_of(&map, "ros"))
            fail("'" + x.name() +
                 "' is a ROS boundary: its topic and service names are the graph's, so it stays in "
                 "the graph; extract the blocks around it");
        Strings of_parent;  // the parent writes them on the instance (fw/subgraph_file.hpp)
        for (const char* key : {"hardware", "sim", "robot", "targets"})
            if (pair_of(&map, key)) of_parent.push_back(key);
        if (!of_parent.empty())
            fail("'" + x.name() + "' has " + joined(of_parent, ", ") +
                 ": a block in a sub-graph cannot; the instance writes them, so take them off first");
        found.emplace(x.name(), x);
    }
    std::set<std::string> resources;
    for (const auto& x : declared(d))
        if (x.section == "resources" && (!x.box || x.box == box)) resources.insert(x.name());
    for (const auto& name : blocks)
        if (!found.count(name)) fail("'" + name + "' is not a block of this graph");

    std::string file = "version: 1\n";
    if (!description.empty()) file += "description: " + yaml_text::plain_or_quoted(description, false) + "\n";
    const auto entries = [&](const Node& map, std::size_t item) {
        for (const auto& l : split(d.flow_entry(map, item), '\n')) file += "  " + l + "\n";
    };
    file += "blocks:\n";
    for (const auto& name : blocks) entries(*found.at(name).owner, found.at(name).index());

    // A sub-graph's own ports and probes name blocks of it: one that went a level down would leave them pointing at
    // nothing
    drop_port_ends(text, [&](const std::string& name, const std::string& end) {
        if (chosen(node_of(end)))
            fail("port '" + name + "' of this sub-graph is '" + end + "': take the port off, or leave '" +
                 node_of(end) + "' here");
        return false;
    });
    drop_probe_entries(text, [&](const std::string& entry) {
        if (chosen(before_first(entry, '.')))
            fail("a probe of this sub-graph has '" + entry + "': take it out, or leave '" + before_first(entry, '.') +
                 "' here");
        return false;
    });

    // Groups: one made only of chosen blocks moves; one with some of them would be split, which is the user's to decide
    if (const Node* groups = value_of(d.root(), "groups"); groups && groups->map()) {
        bool any = false;
        for (std::size_t i = 0; i < groups->pairs.size(); ++i) {
            const Node* list = value_of(&groups->pairs[i].value, "blocks");
            if (!list || !list->seq()) continue;
            Strings members;
            for (const auto& m : list->items)
                if (m.scalar()) members.push_back(m.value);
            const auto inside = std::count_if(members.begin(), members.end(), chosen);
            if (inside == 0) continue;
            if (static_cast<std::size_t>(inside) < members.size())
                fail("group '" + groups->pairs[i].name() +
                     "' has blocks inside and outside the selection: choose all of " + joined(members, ", ") +
                     ", or none");
            if (!any) file += "groups:\n";
            any = true;
            entries(*groups, i);
        }
    }

    // Ports, and the parent's edges to the instance
    std::map<std::string, std::vector<std::pair<std::string, Strings>>> ports;
    std::set<std::string> taken;
    std::map<std::pair<std::string, std::string>, std::string> by_inner;  // side and inner end (or resource) -> port
    const auto port_for = [&](const std::string& side, const std::string& key, const std::string& block,
                              const std::string& port) {
        if (const auto it = by_inner.find({side, key}); it != by_inner.end()) return it->second;
        std::string name = port;
        if (!port_name(port) || taken.count(port)) {
            name = block + "_" + port;
            for (auto& c : name)
                c = std::isalnum(static_cast<unsigned char>(c))
                        ? static_cast<char>(std::tolower(static_cast<unsigned char>(c)))
                        : '_';
        }
        for (int i = 2; taken.count(name); ++i) name = block + "_" + port + "_" + std::to_string(i);
        taken.insert(name);
        by_inner[{side, key}] = name;
        return name;
    };
    const auto port_of = [](const std::string& end) {
        const auto dot = end.find("://") != std::string::npos ? std::string::npos : end.find('.');
        return dot == std::string::npos ? std::string() : end.substr(dot + 1);
    };
    const auto role_of = [&](const std::string& end) {
        const auto it = roles.find(end);
        return it == roles.end() ? std::string() : it->second;
    };
    // true: the port is new
    const auto add_end = [&](const std::string& side, const std::string& name, const std::string& end, bool many) {
        for (auto& [n, ends] : ports[side])
            if (n == name) {
                if (many) ends.push_back(end);
                else ends = {end};
                return false;
            }
        ports[side].push_back({name, {end}});
        return true;
    };
    Strings inner;
    std::vector<std::pair<std::string, std::string>> outside;
    if (const Node* edges = value_of(d.root(), "edges"); edges && edges->seq())
        for (const auto& item : edges->items) {
            const auto e = read_edge(item);
            if (!e) continue;
            for (const auto& target : e->to) {
                const auto &from = e->from, &to = target.text;
                const bool from_in = chosen(node_of(from)), to_in = chosen(node_of(to));
                if (from_in && to_in) {
                    inner.push_back(from + " -> " + to);
                } else if (to_in) {
                    const bool resource = role_of(to) == "resource" ||
                                          (from.find_first_of("./") == std::string::npos && resources.count(from));
                    const std::string side = resource ? "resources" : role_of(to) == "serve" ? "serves" : "inputs";
                    const auto name = resource ? port_for(side, from, from, from)
                                               : port_for(side, to, node_of(to), port_of(to));
                    if (add_end(side, name, to, resource) || !resource)
                        outside.emplace_back(from, instance + "." + name);
                } else if (from_in) {
                    const std::string side = role_of(from) == "call" ? "calls" : "outputs";
                    const auto name = port_for(side, from, node_of(from), port_of(from));
                    add_end(side, name, from, false);
                    outside.emplace_back(instance + "." + name, to);
                }
            }
        }
    if (!inner.empty()) {
        file += "edges:\n";
        for (const auto& e : inner) file += "  - " + yaml_text::plain_or_quoted(e, false) + "\n";
    }
    if (!ports.empty()) file += "ports:\n";
    for (const char* side : {"inputs", "outputs", "resources", "calls", "serves"}) {
        if (!ports.count(side)) continue;
        const bool out = std::string(side) == "outputs" || std::string(side) == "calls";
        file += std::string("  ") + side + ":\n";
        for (const auto& [name, ends] : ports[side]) {
            Strings written;
            for (const auto& e : ends) written.push_back(yaml_text::plain_or_quoted(e, true));
            file += "    " + name + ": { " + (out ? "from: " : "to: ") +
                    (written.size() == 1 ? written[0] : "[ " + joined(written, ", ") + " ]") + " }\n";
        }
    }

    // An output that became a port of the sub-graph is tapped by that port, any other by the block inside it,
    // <instance>/<block>...
    auto graph = retarget_taps(text, [&](const std::string& field, const std::string& name) -> Optional {
        // A block's output b.p; anything else starts with its block (or a nested instance): b, b/key, j/b.p, j/probe
        const bool output = field == "output" && name.find('/') == std::string::npos;
        if (!chosen(output ? node_of(name) : before_first(name, '/'))) return std::nullopt;
        if (field == "output")
            for (const auto& [port, ends] : ports["outputs"])
                if (ends[0] == name) return instance + "." + port;
        return instance + "/" + name;
    });
    // The blocks go (their edges and groups with them), the instance comes, and its edges
    graph = remove(graph, {blocks.begin(), blocks.end()}, {}, {}, {});
    graph = add_block(graph, box, false, instance, "subgraph", ref);
    for (const auto& [from, to] : outside) graph = add_edge(graph, from, to);
    return {form.back(subgraph ? graph_to_subgraph(graph) : graph), form.back(file)};
}

}  // namespace fw_cli::graph_edit
