#include "tree_edit.hpp"

#include <algorithm>
#include <map>
#include <regex>
#include <set>

#include "../../src/text.hpp"
#include "../../src/tree_nodes.hpp"

namespace fw_cli::tree_edit {

using fw::TreeNodeClass;
using fw::internal::joined;
using fw::internal::plain_name;
using fw::internal::split;
using yaml_text::Doc;
using yaml_text::File;
using yaml_text::Node;
using yaml_text::Pair;
using yaml_text::pair_of;
using yaml_text::reindented;
using yaml_text::scalar_string;
using yaml_text::Splice;
using yaml_text::spliced;
using yaml_text::Splices;
using yaml_text::value_of;
using yaml_text::value_text;
using Kind = Parameter::Kind;
using Strings = std::vector<std::string>;
using Optional = std::optional<std::string>;
using Path = std::vector<std::size_t>;  // which child, from the root down: {} is the root

namespace {

[[noreturn]] void fail(const std::string& why) { throw EditError(why); }
bool contains(const Strings& all, const std::string& s) { return std::find(all.begin(), all.end(), s) != all.end(); }

// ---- The nodes ----

// A node is a map with one pair, <kind>: <its settings and children>
struct At {
    const Node* item;
    const Node* owner;  // what it is in: the map with root: or child:, or a list of children
    std::size_t index;  // which pair or item of it
    const Pair& head() const { return item->pairs[0]; }
    const std::string& kind() const { return head().name(); }
    const Node& body() const { return head().value; }
    const Pair* key() const { return owner->map() ? &owner->pairs[index] : nullptr; }  // root: or child:
};

std::optional<At> node_at(const Node& owner, std::size_t index) {
    const Node& item = owner.map() ? owner.pairs[index].value : owner.items[index];
    if (!item.map() || item.pairs.size() != 1) return std::nullopt;
    return At{&item, &owner, index};
}
std::optional<At> under(const Node* map, const char* key) {
    const Pair* p = pair_of(map, key);
    return p ? node_at(*map, static_cast<std::size_t>(p - map->pairs.data())) : std::nullopt;
}
std::size_t child_count(const At& at) {
    const Node* list = value_of(&at.body(), "children");
    return list && list->seq() ? list->items.size() : pair_of(&at.body(), "child") ? 1 : 0;
}
std::optional<At> child(const At& at, std::size_t i) {
    const Node* list = value_of(&at.body(), "children");
    if (list && list->seq()) return i < list->items.size() ? node_at(*list, i) : std::nullopt;
    return i == 0 ? under(&at.body(), "child") : std::nullopt;
}
std::optional<At> find(const Doc& d, const Path& path) {
    auto at = under(d.root(), "root");
    for (const auto i : path) at = at ? child(*at, i) : std::nullopt;
    return at;
}
At must(const Doc& d, const Path& path) {
    if (const auto at = find(d, path)) return *at;
    fail("that node is not in the file");
}

struct Named {
    At at;
    Path path;
    std::string name;
};
// The nodes from the top down, by the names fw gives them: as written, else the kind, numbered past the names taken
std::vector<Named> nodes(const Doc& d) {
    std::vector<Named> out;
    std::set<std::string> taken;
    const std::function<void(const At&, const Path&)> walk = [&](const At& at, const Path& path) {
        const auto name = scalar_string(value_of(&at.body(), "name"));
        if (name) taken.insert(*name);
        out.push_back({at, path, name.value_or("")});
        for (std::size_t i = 0; i < child_count(at); ++i)
            if (const auto c = child(at, i)) {
                auto to = path;
                to.push_back(i);
                walk(*c, to);
            }
    };
    if (const auto root = under(d.root(), "root")) walk(*root, {});
    for (auto& n : out) {
        if (!n.name.empty()) continue;
        n.name = n.at.kind();
        for (int i = 2; taken.count(n.name); ++i) n.name = n.at.kind() + "_" + std::to_string(i);
        taken.insert(n.name);
    }
    return out;
}
std::string free_name(const Doc& d, const std::string& kind) {
    std::set<std::string> taken;
    for (const auto& n : nodes(d)) taken.insert(n.name);
    std::string name = kind;
    for (int i = 2; taken.count(name); ++i) name = kind + "_" + std::to_string(i);
    return name;
}

// A node as an operation names it: "." the root, "0.2" by where it is, else by its name
Path path_of(const Doc& d, const std::string& node) {
    static const std::regex place("[0-9]{1,6}(\\.[0-9]{1,6})*");
    Path out;
    if (std::regex_match(node, place)) {
        for (const auto& i : split(node, '.')) out.push_back(static_cast<std::size_t>(std::stoul(i)));
    } else if (node != ".") {
        for (const auto& n : nodes(d))
            if (n.name == node) return n.path;
    } else {
        if (!find(d, {})) fail("the tree has no root yet: a node added with no parent is the root");
        return {};
    }
    if (out.empty() || !find(d, out)) fail("there is no node '" + node + "' in this tree");
    return out;
}

// The place among the children that an operation gives; none: the last
std::optional<std::size_t> index_of(const Arguments& a) {
    const auto index = a.text("index");
    if (!index) return std::nullopt;
    if (index->front() == '-' || index->size() > 9) fail("'index' is a place among the children, from 0");
    return static_cast<std::size_t>(std::stoul(*index));
}

TreeNodeClass class_of(const std::string& kind) {
    const auto* b = fw::internal::find_builtin(kind);
    return b ? b->cls : TreeNodeClass::leaf;
}

// ---- Writing a { } over lines ----

std::size_t line_end(const Doc& d, std::size_t at) { return std::min(d.text.find('\n', at), d.text.size()); }
std::string source(const Doc& d, std::size_t start, std::size_t end) { return d.text.substr(start, end - start); }
std::string on_lines(const Doc& d, const Strings& lines, std::size_t column) {
    std::string out;
    for (const auto& l : lines) out += d.eol() + (l.empty() ? "" : std::string(column, ' ') + l);
    return out;
}

// The { } or [ ] after a key, as lines under it, an item each: its comments above it and after it as they were, the
// ones on the line of the bracket on the key's
Splice under_key(const Doc& d, const Pair& owner) {
    const Node& coll = owner.value;
    const auto from = d.colon_after(owner.key) + 1;
    auto head = d.comments_in(from, coll.start);
    Strings lines;
    auto at = coll.start;
    for (std::size_t i = 0; i < coll.size(); ++i) {
        const auto own = d.span(coll, i);
        for (auto& c : d.comments_in(at, std::min(own.start, line_end(d, coll.start)))) head.push_back(std::move(c));
        for (auto& c : d.comments_in(std::max(at, std::min(own.start, line_end(d, coll.start))), own.start))
            lines.push_back(std::move(c));
        auto item = split(reindented(source(d, own.start, own.end), 2), '\n');
        if (coll.seq()) item[0] = "- " + item[0];
        if (!own.trailing.empty()) item.back() += "   " + own.trailing;
        lines.insert(lines.end(), item.begin(), item.end());
        at = own.trailing.empty() ? own.end : d.text.find(own.trailing, own.end) + own.trailing.size();
    }
    for (auto& c : d.comments_in(at, coll.end)) lines.push_back(std::move(c));
    const auto after = d.comments_in(coll.end, line_end(d, coll.end));
    head.insert(head.end(), after.begin(), after.end());
    return {from, after.empty() ? coll.end : line_end(d, coll.end),
            (head.empty() ? "" : "   " + joined(head, " ")) + on_lines(d, lines, d.column(owner.key) + 2)};
}
// A list's item in { }, without them: - { Sequence: ... } is - Sequence: ...
Splice after_dash(const Doc& d, const At& at) {
    const auto end = d.content_end(at.head()), line = line_end(d, at.item->end);
    auto comments = d.comments_in(at.item->start, at.head().key.start);
    for (auto& c : d.comments_in(end, line)) comments.push_back(std::move(c));
    return {at.item->start, line,
            reindented(source(d, at.head().key.start, end), d.column(*at.item) + 2) +
                (comments.empty() ? "" : "   " + joined(comments, " "))};
}

// The nodes on the way to `path`, and its own settings and children, each on lines of their own: what follows puts a
// child in or takes one out by its lines
std::string over_lines(std::string text, const Path& path) {
    for (;;) {
        const Doc d(text, File::tree);
        if (d.root() && d.root()->flow) fail("the whole file is written in { }: change it in the text");
        std::optional<Splice> change;
        for (std::size_t depth = 0; depth <= path.size() && !change; ++depth) {
            const At at = must(d, Path(path.begin(), path.begin() + static_cast<long>(depth)));
            const Pair* children = pair_of(&at.body(), "children");
            if (at.item->flow) change = at.key() ? under_key(d, *at.key()) : after_dash(d, at);
            else if (at.body().map() && at.body().flow) change = under_key(d, at.head());
            else if (children && children->value.seq() && children->value.flow) change = under_key(d, *children);
        }
        if (!change) return text;
        text = spliced(text, {*change});
    }
}

// ---- Adding, removing, moving ----

// A node's lines from column 0, and the comment lines it owns above it
struct Lines {
    Strings above, node;
};

Lines lines_of(const Doc& d, const At& at) {
    Lines out;
    out.above = d.span(*at.owner, at.index).above;
    if (const Pair* key = at.key())
        for (auto& c : d.comments_in(d.colon_after(key->key), at.item->start)) out.above.push_back(std::move(c));
    const auto column = d.column(*at.item);
    out.node = split(source(d, at.item->start, line_end(d, d.content_end(*at.item))), '\n');
    for (std::size_t i = 0; i < out.node.size(); ++i) {
        auto& l = out.node[i];
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (i > 0) l.erase(0, std::min(column, std::min(l.find_first_not_of(' '), l.size())));
    }
    return out;
}
Strings listed(const Lines& n) {  // as an item of a list
    Strings out = n.above;
    for (std::size_t i = 0; i < n.node.size(); ++i)
        out.push_back(n.node[i].empty() ? "" : (i == 0 ? "- " : "  ") + n.node[i]);
    return out;
}
Strings keyed(const std::string& key, const Lines& n) {  // as what is under a key
    Strings out = {key + ":"};
    for (const auto* part : {&n.above, &n.node})
        for (const auto& l : *part) out.push_back(l.empty() ? "" : "  " + l);
    return out;
}
Splice add_lines(const Doc& d, std::size_t after, const Strings& lines, std::size_t column) {
    return d.insert_line(after, on_lines(d, lines, column).substr(std::string(d.eol()).size()));
}

std::string put_root(const std::string& text, const Lines& node) {
    const Doc d(text, File::tree);
    if (d.root() && d.root()->flow) fail("the whole file is written in { }: change it in the text");
    const Pair* root = pair_of(d.root(), "root");
    if (root && !root->value.null()) fail("the tree has its root: put the node in a control or decorator node");
    if (!root)
        return spliced(text, {add_lines(d, d.root() ? d.content_end(*d.root()) : text.size(), keyed("root", node), 0)});
    Splices out;
    if (root->value.written()) out.push_back({d.colon_after(root->key) + 1, root->value.end, ""});
    auto lines = keyed("root", node);
    lines.erase(lines.begin());
    out.push_back(add_lines(d, d.colon_after(root->key), lines, 0));
    return spliced(text, out);
}

// As child `index` of `parent` (at the end when there are not so many, or none is given)
std::string put(const std::string& before, const Path& parent, std::optional<std::size_t> index, const Lines& node) {
    {
        const Doc d(before, File::tree);
        const At at = must(d, parent);
        const auto cls = class_of(at.kind());
        if (cls != TreeNodeClass::control && cls != TreeNodeClass::decorator)
            fail(at.kind() + " is a " + fw::internal::node_class_name(cls) + ": it has no children");
        if (cls == TreeNodeClass::decorator && pair_of(&at.body(), "child") && child_count(at) > 0 &&
            !value_of(&at.body(), "child")->null())
            fail(at.kind() + " is a decorator and already has its child");
        if (!at.body().map() && !at.body().null())
            fail("the settings of " + at.kind() + " are not a map: change it in the text");
    }
    const auto text = over_lines(before, parent);
    const Doc d(text, File::tree);
    const At at = must(d, parent);
    const Node& body = at.body();
    const bool empty = body.pairs.empty();
    const bool decorator = class_of(at.kind()) == TreeNodeClass::decorator;
    const auto column = empty ? d.column(at.head().key) + 2 : d.column(body.pairs[0].key);
    const Pair* there = pair_of(&body, decorator ? "child" : "children");
    const auto lines = decorator ? keyed("child", node) : listed(node);
    Splices out;
    if (!there) {
        if (empty && body.written()) out.push_back({d.colon_after(at.head().key) + 1, body.end, ""});  // Kind: null
        auto all = lines;
        if (!decorator) {
            all = {"children:"};
            for (const auto& l : lines) all.push_back(l.empty() ? "" : "  " + l);
        }
        out.push_back(add_lines(d, empty ? d.colon_after(at.head().key) : d.content_end(body), all, column));
    } else if (there->value.null()) {  // the key alone
        if (there->value.written()) out.push_back({d.colon_after(there->key) + 1, there->value.end, ""});
        auto all = lines;
        if (decorator) all.erase(all.begin());
        out.push_back(add_lines(d, d.colon_after(there->key), all, column + (decorator ? 0 : 2)));
    } else {
        const Node& list = there->value;
        if (!list.seq()) fail("the children of " + at.kind() + " are not a list: change it in the text");
        const auto dash = d.text.rfind('-', list.items[0].start);
        const auto in = dash - d.line_start(dash);
        if (!index || *index >= list.items.size()) {
            out.push_back(add_lines(d, d.content_end(list), lines, in));
        } else {
            const auto before_it = d.line_start(d.span(list, *index).cut_start);
            out.push_back({before_it, before_it, on_lines(d, lines, in).substr(std::string(d.eol()).size()) + d.eol()});
        }
    }
    return spliced(text, out);
}

Path parent_of(const Path& p) { return Path(p.begin(), p.end() - 1); }

// A node out of the file with its children: the text, and what was taken
std::pair<std::string, Lines> take(const std::string& before, const Path& path) {
    const auto text = path.empty() ? before : over_lines(before, parent_of(path));
    const Doc d(text, File::tree);
    const At at = must(d, path);
    return {spliced(text, d.cut(*at.owner, nullptr, [&](std::size_t i) { return i == at.index; })), lines_of(d, at)};
}

std::string add_node(const std::string& text, const Arguments& a) {
    const auto kind = a.need("kind");
    if (!plain_name(kind)) fail("'" + kind + "' cannot be a node's kind: letters, digits and _");
    const auto tree = a.text("tree");
    if ((kind == "SubTree") != tree.has_value())
        fail(tree ? "only a SubTree runs a tree: " + kind + " takes no 'tree'"
                  : "a SubTree needs 'tree': the file it runs");
    const Doc d(text, File::tree);
    const auto name = a.text("name").value_or(free_name(d, kind));
    if (!plain_name(name)) fail("'" + name + "' is not a node name: letters, digits and _, starting with a letter");
    const Lines node{{}, {kind + ": { name: " + name + (tree ? ", tree: " + value_text(*tree) : "") + " }"}};
    const auto parent = a.text("parent");
    if (!parent) return put_root(text, node);
    return put(text, path_of(d, *parent), index_of(a), node);
}

std::string remove_nodes(const std::string& before, const Arguments& a) {
    std::set<Path> all;
    {
        const Doc d(before, File::tree);
        for (const auto& n : a.list("nodes")) all.insert(path_of(d, n));
    }
    std::string text = before;
    // Later ones first, so that the places of the earlier still hold; one inside another goes with it
    for (auto p = all.rbegin(); p != all.rend(); ++p) {
        const bool inside = std::any_of(all.begin(), all.end(), [&](const Path& o) {
            return o.size() < p->size() && std::equal(o.begin(), o.end(), p->begin());
        });
        if (!inside) text = take(text, *p).first;
    }
    return text;
}

std::string move_node(const std::string& text, const Arguments& a) {
    Path from, parent;
    std::size_t index = 0;
    {
        const Doc d(text, File::tree);
        from = path_of(d, a.need("node"));
        parent = path_of(d, a.need("parent"));
        index = index_of(a).value_or(child_count(must(d, parent)));
    }
    if (from.empty()) fail("the root stays the root");
    if (parent.size() >= from.size() && std::equal(from.begin(), from.end(), parent.begin()))
        fail("a node cannot go inside itself");
    const auto level = from.size() - 1;
    const bool same = parent == parent_of(from);
    if (same && (index == from[level] || index == from[level] + 1)) return text;
    const auto [left, node] = take(text, from);
    // Where the parent and the place are once the node is gone
    if (parent.size() > level && std::equal(from.begin(), from.begin() + static_cast<long>(level), parent.begin()) &&
        parent[level] > from[level])
        --parent[level];
    return put(left, parent, same && index > from[level] ? index - 1 : index, node);
}

// ---- Settings ----

// A key of a map (a node's settings, the fields of a key's declaration), written, or taken out (none)
std::string set_in(const Doc& d, const Pair& owner, const std::string& key, const Optional& value) {
    const Node& map = owner.value;
    const Pair* p = pair_of(&map, key);
    if (!map.map() && !map.null()) fail("what is under " + owner.name() + " is not a map: change it in the text");
    if (!value) return p ? spliced(d.text, d.cut(map, nullptr, *p)) : d.text;
    const auto line = key + ": " + *value;
    if (p && !p->value.null() && (p->value.scalar() || p->value.flow))
        return spliced(d.text, {d.over(p->value, *value)});
    if (p) {
        const auto colon = d.colon_after(p->key) + 1;
        return spliced(d.text, {{colon, p->value.written() ? d.content_end(p->value) : colon, " " + *value}});
    }
    if (!map.pairs.empty()) return spliced(d.text, d.insert_into(map, {}, line));
    const auto colon = d.colon_after(owner.key) + 1;
    return spliced(d.text, {{colon, map.written() ? map.end : colon, " { " + line + " }"}});
}

std::string set_node(const std::string& text, const Arguments& a) {
    const auto key = a.need("key");
    const auto value = a.text("value");
    if (key == "children" || key == "child") fail(key + " is changed by moving nodes");
    if (!fw::internal::plain_name(key)) fail("'" + key + "' cannot be a setting's name: letters, digits and _");
    if (key == "name" && value && !plain_name(fw::internal::trim(*value)))
        fail("'" + *value + "' is not a node name: letters, digits and _, starting with a letter");
    const Doc d(text, File::tree);
    const At at = must(d, path_of(d, a.need("node")));
    return set_in(d, at.head(), key, value ? Optional(value_text(*value)) : std::nullopt);
}

void must_be_key(const std::string& name) {
    if (!plain_name(name)) fail("'" + name + "' is not a key name: letters, digits and _, starting with a letter");
}

// How a built-in node's parameter names a key; none: it is not one that can
std::optional<fw::internal::ParamInfo> key_param(const std::string& kind, const std::string& port) {
    using fw::internal::ParamForm;
    const auto* b = fw::internal::find_builtin(kind);
    if (!b || !contains(b->params, port)) return std::nullopt;
    const auto info = fw::internal::param_info(port);
    const bool names = info.form == ParamForm::key || info.form == ParamForm::key_ref || info.form == ParamForm::value;
    return names ? std::optional(info) : std::nullopt;
}

std::string connect(const std::string& text, const Arguments& a) {
    const auto port = a.need("port"), key = a.need("key");
    must_be_key(key);
    if (!plain_name(port) || contains({"name", "child", "children", "tree"}, port))
        fail("'" + port + "' is not a port");
    const Doc d(text, File::tree);
    const At at = must(d, path_of(d, a.need("node")));
    const auto param = key_param(at.kind(), port);
    const bool bare = param && param->form == fw::internal::ParamForm::key;
    return set_in(d, at.head(), port, bare ? key : yaml_text::quoted("{" + key + "}"));
}

// ---- Keys ----

const Strings kKeySections = {"inputs", "outputs", "blackboard"};
const Strings kModes = {"trigger", "latest", "sync", "wake"};

bool queued(const std::string& mode) { return mode == "trigger" || mode == "wake"; }  // these need their queue
std::string mode_of(const Pair& entry) { return scalar_string(value_of(&entry.value, "mode")).value_or("latest"); }

struct Entry {
    const Pair* section;
    const Pair* entry;
};
std::optional<Entry> entry_of(const Doc& d, const std::string& section, const std::string& name) {
    const Pair* s = pair_of(d.root(), section);
    const Pair* e = pair_of(value_of(s), name);
    return e ? std::optional(Entry{s, e}) : std::nullopt;
}
std::optional<Entry> declared(const Doc& d, const std::string& key) {
    for (const auto& section : kKeySections)
        if (const auto e = entry_of(d, section, key)) return e;
    return std::nullopt;
}
Entry must_declare(const Doc& d, const std::string& key) {
    if (const auto e = declared(d, key)) return *e;
    fail("there is no '" + key + "' in inputs:, outputs: or blackboard:");
}
Entry must_be_input(const Doc& d, const std::string& key) {
    if (const auto e = entry_of(d, "inputs", key)) return *e;
    fail("'" + key + "' is not one of the tree's inputs");
}

// A setting of a node that names a key, "{key}" or, for some parameters of the built-in nodes, its bare name
struct Ref {
    At at;
    const Pair* pair;
    bool bare, required;
};
// Every setting that names `name`. of_resources: of the ports that take a resource, or of all the others
std::vector<Ref> refs(const Doc& d, const std::string& name, const ResourcePorts& ports, bool of_resources) {
    std::vector<Ref> out;
    const bool only_resource = entry_of(d, "resources", name) && !declared(d, name);
    for (const auto& n : nodes(d)) {
        const bool has_ports = n.at.kind() == "SubTree" || !fw::internal::find_builtin(n.at.kind());
        std::optional<Strings> resources;
        bool asked = false;
        for (const auto& p : n.at.body().pairs) {
            if (contains({"name", "child", "children", "tree"}, p.name())) continue;
            const auto param = key_param(n.at.kind(), p.name());
            const bool bare = param && param->form == fw::internal::ParamForm::key;
            if (scalar_string(&p.value) != (bare ? name : "{" + name + "}")) continue;
            if (has_ports && !asked) {
                resources = ports(n.at.kind(), scalar_string(value_of(&n.at.body(), "tree")).value_or(""));
                asked = true;
            }
            const bool resource = has_ports && (resources ? contains(*resources, p.name()) : only_resource);
            if (resource == of_resources) out.push_back({n.at, &p, bare, param && param->required});
        }
    }
    return out;
}
// Those settings taken out, each node's in one cut
Splices without(const Doc& d, const std::vector<Ref>& all) {
    Splices out;
    for (const auto& n : nodes(d)) {
        const Node& body = n.at.body();
        if (!body.map()) continue;
        const auto cut = d.cut(body, nullptr, [&](std::size_t i) {
            return std::any_of(all.begin(), all.end(), [&](const Ref& r) { return r.pair == &body.pairs[i]; });
        });
        out.insert(out.end(), cut.begin(), cut.end());
    }
    return out;
}

// A line of its own before root:, and before the comments that are root's
std::string before_root(const Doc& d, const Strings& lines) {
    if (d.root() && d.root()->flow) fail("the whole file is written in { }: change it in the text");
    const Pair* root = pair_of(d.root(), "root");
    if (!root) return spliced(d.text, {add_lines(d, d.root() ? d.content_end(*d.root()) : d.text.size(), lines, 0)});
    const auto at = d.span(*d.root(), static_cast<std::size_t>(root - d.root()->pairs.data())).cut_start;
    return spliced(d.text, {{at, at, on_lines(d, lines, 0).substr(std::string(d.eol()).size()) + d.eol()}});
}

// "<name>: { ... }" in a section of the header, which is made when it is not there
std::string add_entry(std::string text, const std::string& section, const Strings& lines) {
    for (;;) {
        const Doc d(text, File::tree);
        const Pair* s = pair_of(d.root(), section);
        if (!s) {
            Strings all = {section + ":"};
            for (const auto& l : lines) all.push_back("  " + l);
            return before_root(d, all);
        }
        if (!s->value.map() && !s->value.null()) fail(section + ": is not a map: change it in the text");
        if (s->value.map() && s->value.flow) {
            text = spliced(text, {under_key(d, *s)});
            continue;
        }
        if (!s->value.pairs.empty())
            return spliced(text, {add_lines(d, d.content_end(s->value), lines, d.column(s->value.pairs[0].key))});
        Splices out;
        if (s->value.written()) out.push_back({d.colon_after(s->key) + 1, s->value.end, ""});
        out.push_back(add_lines(d, d.colon_after(s->key), lines, d.column(s->key) + 2));
        return spliced(text, out);
    }
}

std::string set_setting(const std::string& text, const std::string& setting, const std::string& field,
                        const Optional& value) {
    const Doc d(text, File::tree);
    const Pair* p = pair_of(d.root(), setting);
    if (!p) return value ? before_root(d, {setting + ": { " + field + ": " + *value + " }"}) : text;
    const bool others = std::any_of(p->value.pairs.begin(), p->value.pairs.end(),
                                    [&](const Pair& x) { return x.name() != field; });
    if (!value && !others) return spliced(text, d.cut(*d.root(), nullptr, *p));
    return set_in(d, *p, field, value);
}
// sync: is of the tree's sync inputs: it goes with the last
std::string drop_stale_sync(const std::string& text) {
    const Doc d(text, File::tree);
    const Pair* sync = pair_of(d.root(), "sync");
    if (const Node* inputs = value_of(d.root(), "inputs"); inputs && inputs->map())
        for (const auto& i : inputs->pairs)
            if (mode_of(i) == "sync") return text;
    return sync ? spliced(text, d.cut(*d.root(), nullptr, *sync)) : text;
}

// An input's queue: as it is (of its entry, if it has one), with the depth and the policy that are given
std::string queue_text(const std::string& mode, const Pair* entry, const Arguments& a) {
    const Node* now = entry ? value_of(&entry->value, "queue") : nullptr;
    const auto was = [&](const char* field) {
        const bool depth_alone = now && now->scalar() && std::string(field) == "depth";  // queue: 4
        return scalar_string(depth_alone ? now : value_of(now, field));
    };
    const auto depth = a.given("depth") ? a.text("depth") : was("depth");
    const auto policy = a.given("policy") ? a.text("policy") : was("policy");
    if (!depth) fail("a " + mode + " input needs its queue: give its depth, how many items may wait");
    if (depth->size() > 9 || depth->find_first_not_of("0123456789") != std::string::npos || std::stoi(*depth) < 1)
        fail("a queue's depth is a whole number, 1 or more");
    if (policy && *policy != "drop_oldest" && *policy != "drop_newest")
        fail("'" + *policy + "' is not a queue policy: drop_oldest or drop_newest");
    return "{ depth: " + *depth + (policy ? ", policy: " + *policy : "") + " }";
}

// A value written as YAML for a place in { }: one value of any form stays as it is ([1, 2], { x: 1 }), else a text
std::string init_text(const std::string& typed) {
    const auto t = fw::internal::trim(typed);
    try {
        const Doc d("{ v: " + t + " }");
        const auto& all = d.root()->pairs;
        if (!t.empty() && all.size() == 1 && !d.has_comment(0, d.text.size()) &&
            (!all[0].value.scalar() || !all[0].value.plain))
            return t;
    } catch (const EditError&) {}
    return value_text(t);
}

// The fields of a declaration, checked as a whole: what each section can have
std::string fields_text(const std::string& section, const Arguments& a, const Optional& type, const Optional& init) {
    if (!type) fail("'type' is needed: the key's type");
    const auto mode = a.text("mode");
    const bool input = section == "inputs";
    if (!input && (mode || a.text("depth") || a.text("policy"))) fail("only an input has a mode and a queue");
    if (mode && !contains(kModes, *mode)) fail("'" + *mode + "' is not an input's mode: trigger, latest, sync or wake");
    Strings out = {"type: " + value_text(*type)};
    if (mode) out.push_back("mode: " + *mode);
    if (mode && queued(*mode)) out.push_back("queue: " + queue_text(*mode, nullptr, a));
    else if (a.text("depth") || a.text("policy")) fail("a queue applies to trigger and wake inputs");
    if (init) {
        if (section != "blackboard" && !(input && mode.value_or("latest") == "latest"))
            fail("init applies to blackboard keys and latest inputs");
        out.push_back("init: " + init_text(*init));
    }
    return "{ " + joined(out, ", ") + " }";
}

void must_be_section(const std::string& section, const Strings& all) {
    if (!contains(all, section)) fail("'" + section + "' is not one of " + joined(all, ", "));
}

std::string add_key(const std::string& text, const Arguments& a) {
    const auto section = a.need("section"), name = a.need("name");
    must_be_section(section, {"inputs", "outputs", "blackboard", "resources"});
    must_be_key(name);
    if (name == "status")
        fail("status is the behavior block's built-in output (the root's result): choose another name");
    const Doc d(text, File::tree);
    if (entry_of(d, section, name)) fail(section + " has '" + name + "' already");
    if (section != "resources" && declared(d, name)) fail("'" + name + "' is declared already: move_key moves it");
    return add_entry(text, section, {name + ": " + fields_text(section, a, a.text("type"), a.text("init"))});
}

std::string set_key(const std::string& text, const Arguments& a) {
    const auto key = a.need("key"), field = a.need("field");
    const auto value = a.text("value");
    const Doc d(text, File::tree);
    const auto e = must_declare(d, key);
    if (field == "type") {
        if (!value) fail("a key's type cannot be taken out: give another");
        return set_in(d, *e.entry, "type", value_text(*value));
    }
    if (field != "init") fail("'" + field + "' is not type or init: set_mode and set_queue change the others");
    if (value && e.section->name() != "blackboard" && !(e.section->name() == "inputs" && mode_of(*e.entry) == "latest"))
        fail("init applies to blackboard keys and latest inputs");
    return set_in(d, *e.entry, "init", value ? Optional(init_text(*value)) : std::nullopt);
}

std::string set_field(const std::string& text, const std::string& key, const char* field, const Optional& value) {
    const Doc d(text, File::tree);
    return set_in(d, *must_be_input(d, key).entry, field, value);
}

std::string set_mode(const std::string& before, const Arguments& a) {
    const auto key = a.need("key"), mode = a.need("mode");
    if (!contains(kModes, mode)) fail("'" + mode + "' is not an input's mode: trigger, latest, sync or wake");
    Optional queue;
    {
        const Doc d(before, File::tree);
        const Pair* entry = must_be_input(d, key).entry;
        const bool changes = a.given("depth") || a.given("policy");
        if (!queued(mode)) {
            if (a.text("depth") || a.text("policy")) fail("a queue applies to trigger and wake inputs");
        } else if (changes || !value_of(&entry->value, "queue")) {
            queue = queue_text(mode, entry, a);
        }
    }
    auto text = set_field(before, key, "mode", mode);
    if (queue || !queued(mode)) text = set_field(text, key, "queue", queue);
    if (mode != "latest") text = set_field(text, key, "init", std::nullopt);
    return drop_stale_sync(text);
}

std::string set_queue(const std::string& text, const Arguments& a) {
    const Doc d(text, File::tree);
    const auto e = must_be_input(d, a.need("key"));
    const auto mode = mode_of(*e.entry);
    if (!queued(mode)) fail("a queue applies to trigger and wake inputs; " + e.entry->name() + " is " + mode);
    return set_in(d, *e.entry, "queue", queue_text(mode, e.entry, a));
}

// A key declared somewhere else: what names it stays, as its name does. Its comments go with it
std::string move_key(const std::string& before, const Arguments& a, const ResourcePorts& ports) {
    const auto key = a.need("key"), to = a.need("to");
    must_be_section(to, {"inputs", "outputs", "blackboard", "none"});
    Strings lines;
    std::string text = before, trailing;
    Optional type, init;
    {
        const Doc d(before, File::tree);
        const auto e = declared(d, key);
        if (e && e->section->name() == to) return before;
        const bool named = !refs(d, key, ports, false).empty();
        if (!e && !named) fail("there is no key '" + key + "' in this tree");
        if (to == "none" && !named)
            fail("no node names '" + key + "': with no declaration it would be gone (remove_key takes it out)");
        if (e) {
            type = scalar_string(value_of(&e->entry->value, "type"));
            if (const Pair* i = pair_of(&e->entry->value, "init"))
                init = i->value.scalar() && i->value.plain ? i->value.value
                                                           : source(d, i->value.start, d.content_end(i->value));
            const auto own = d.span(e->section->value,
                                    static_cast<std::size_t>(e->entry - e->section->value.pairs.data()));
            lines = own.above;
            for (auto& c : d.comments_in(own.start, own.end)) lines.push_back(std::move(c));
            trailing = own.trailing;
            text = spliced(before, d.cut(e->section->value, &e->section->key, *e->entry));
        }
    }
    if (to != "none") {
        const bool holds = to == "blackboard" || (to == "inputs" && a.text("mode").value_or("latest") == "latest");
        lines.push_back(key + ": " +
                        fields_text(to, a, a.given("type") ? a.text("type") : type,
                                    a.given("init") ? a.text("init")
                                    : holds         ? init
                                                    : std::nullopt) +
                        (trailing.empty() ? "" : "   " + trailing));
        text = add_entry(text, to, lines);
    }
    return drop_stale_sync(text);
}

std::string rename_key(const std::string& text, const Arguments& a, const ResourcePorts& ports) {
    const auto from = a.need("from"), to = a.need("to");
    must_be_key(to);
    if (to == "status") fail("status is the behavior block's built-in output (the root's result): choose another name");
    const Doc d(text, File::tree);
    Splices out;
    for (const auto& section : kKeySections)
        if (const auto e = entry_of(d, section, from)) out.push_back({e->entry->key.start, e->entry->key.end, to});
    for (const auto& r : refs(d, from, ports, false))
        out.push_back(d.over(r.pair->value, r.bare ? to : yaml_text::quoted("{" + to + "}")));
    if (out.empty()) fail("there is no key '" + from + "' in this tree");
    if (from == to) return text;
    if (declared(d, to) || !refs(d, to, ports, false).empty()) fail("there is a key '" + to + "' already");
    return spliced(text, out);
}

std::string remove_key(const std::string& text, const Arguments& a, const ResourcePorts& ports) {
    const auto key = a.need("key");
    const Doc d(text, File::tree);
    const auto named = refs(d, key, ports, false);
    Strings needed;
    for (const auto& r : named)
        if (r.required)
            needed.push_back(
                r.at.kind() + "." + r.pair->name() + " (line " +
                std::to_string(std::count(text.begin(), text.begin() + static_cast<long>(r.pair->key.start), '\n') +
                               1) +
                ")");
    if (!needed.empty())
        fail("key '" + key + "' is what " + joined(needed, ", ") + " names: connect " +
             (needed.size() > 1 ? "them" : "it") + " to another key first");
    auto out = without(d, named);
    for (const auto& section : kKeySections)
        if (const auto e = entry_of(d, section, key)) {
            const auto cut = d.cut(e->section->value, &e->section->key, *e->entry);
            out.insert(out.end(), cut.begin(), cut.end());
        }
    if (out.empty()) fail("there is no key '" + key + "' in this tree");
    return drop_stale_sync(spliced(text, out));
}

std::string remove_resource(const std::string& text, const Arguments& a, const ResourcePorts& ports) {
    const auto name = a.need("resource");
    const Doc d(text, File::tree);
    auto out = without(d, refs(d, name, ports, true));
    if (const auto e = entry_of(d, "resources", name)) {
        const auto cut = d.cut(e->section->value, &e->section->key, *e->entry);
        out.insert(out.end(), cut.begin(), cut.end());
    }
    if (out.empty()) fail("there is no resource '" + name + "' in this tree");
    return spliced(text, out);
}

// ---- When it ticks ----

std::string duration(const std::string& typed, const std::string& what) {
    static const std::regex form("([0-9]+(\\.[0-9]*)?|\\.[0-9]+)(ns|us|ms|s|m|h)");
    const auto t = fw::internal::trim(typed);
    if (!std::regex_match(t, form)) fail(what + ": a duration with a unit (ns, us, ms, s, m, h), e.g. 100ms");
    if (t.substr(0, t.find_first_not_of("0123456789.")).find_first_of("123456789") == std::string::npos)
        fail(what + ": a duration greater than 0");
    return t;
}
std::string set_tick(const std::string& text, const Arguments& a) {
    const auto period = a.text("period");
    return set_setting(text, "tick", "period", period ? Optional(duration(*period, "tick period")) : std::nullopt);
}
// How close the stamps of the sync inputs must be: one of the two
std::string set_sync(const std::string& before, const Arguments& a) {
    const auto slop = a.text("slop");
    const bool exact = a.flag("exact", false);
    if (slop && exact) fail("sync: has a slop or is exact: give one of them");
    if (!a.given("slop") && !a.given("exact")) fail("set_sync takes slop or exact");
    auto text = before;
    if (slop) text = set_setting(text, "sync", "slop", duration(*slop, "sync slop"));
    if (exact) text = set_setting(text, "sync", "exact", "true");
    if (exact || (a.given("slop") && !slop)) text = set_setting(text, "sync", "slop", std::nullopt);
    if (slop || (a.given("exact") && !exact)) text = set_setting(text, "sync", "exact", std::nullopt);
    return text;
}

}  // namespace

std::vector<Operation> operations(const ResourcePorts& ports) {
    const Parameter node{"node", Kind::text, true,
                         "its name, or its place: . the root, 0.2 the third child of its first"};
    const Parameter key{"key", Kind::text, true, "the key"};
    const Parameter mode{"mode", Kind::text, false, "an input's: trigger, latest, sync or wake"};
    const Parameter depth{"depth", Kind::number, false, "a trigger or wake input's queue: how many items may wait"};
    const Parameter policy{"policy", Kind::text, false, "drop_oldest or drop_newest, when the queue is full"};
    const Parameter init{"init", Kind::text, false, "its value until something writes it, as YAML"};
    return {
        {"add_node",
         {{"kind", Kind::text, true, "a built-in node (Sequence, ...), a block, or SubTree"},
          {"name", Kind::text, false, "its name (the kind, numbered when it is taken)"},
          {"parent", Kind::text, false, "the node it goes in; left out: it is the root"},
          {"index", Kind::number, false, "which child it becomes, from 0 (the last)"},
          {"tree", Kind::text, false, "a SubTree's file"}},
         "a node in a control or decorator node, or the root",
         add_node},
        {"remove_nodes",
         {{"nodes", Kind::list, true, "their names or places"}},
         "takes nodes out, with what is under them",
         remove_nodes},
        {"move_node",
         {node,
          {"parent", Kind::text, true, "the node it goes in"},
          {"index", Kind::number, false, "which child it becomes, as the tree is now (the last)"}},
         "a node with what is under it, to another place",
         move_node},
        {"set_node",
         {node,
          {"key", Kind::text, true, "a parameter, a port or name"},
          {"value", Kind::text, false, "a constant; empty: taken out"}},
         "a setting of a node",
         set_node},
        {"connect",
         {node,
          {"port", Kind::text, true, "a port, or a built-in node's parameter"},
          {"key", Kind::text, true, "the key or the resource"}},
         "a node's port to a key",
         connect},
        {"add_key",
         {{"section", Kind::text, true, "inputs, outputs, blackboard or resources"},
          {"name", Kind::text, true, "its name"},
          {"type", Kind::text, true, "its type"},
          mode,
          depth,
          policy,
          init},
         "declares a key, or a resource",
         add_key},
        {"set_key",
         {key, {"field", Kind::text, true, "type or init"}, {"value", Kind::text, false, "empty: init is taken out"}},
         "a declared key's type or init",
         set_key},
        {"set_mode",
         {key, {"mode", Kind::text, true, "trigger, latest, sync or wake"}, depth, policy},
         "what an input arriving does; of its queue, what is not given stays; what the mode cannot have goes",
         set_mode},
        {"set_queue", {key, depth, policy}, "a trigger or wake input's queue; what is not given stays", set_queue},
        {"move_key",
         {key,
          {"to", Kind::text, true, "inputs, outputs, blackboard, or none: a key that only the nodes name"},
          {"type", Kind::text, false, "its type (as it is)"},
          mode,
          depth,
          policy,
          {"init", Kind::text, false, "its value until something writes it (as it is, where it can have one)"}},
         "declares a key somewhere else; what names it stays",
         [ports](const std::string& text, const Arguments& a) { return move_key(text, a, ports); }},
        {"rename_key",
         {{"from", Kind::text, true, "a key"}, {"to", Kind::text, true, "its new name"}},
         "a key, where it is declared and in every node that names it",
         [ports](const std::string& text, const Arguments& a) { return rename_key(text, a, ports); }},
        {"remove_key",
         {key},
         "takes a key out, and what names it; not while a built-in node needs it",
         [ports](const std::string& text, const Arguments& a) { return remove_key(text, a, ports); }},
        {"remove_resource",
         {{"resource", Kind::text, true, "the resource"}},
         "takes a resource out, and the ports that name it",
         [ports](const std::string& text, const Arguments& a) { return remove_resource(text, a, ports); }},
        {"set_tick",
         {{"period", Kind::text, false, "100ms; empty: taken out"}},
         "how often the tree ticks by itself",
         set_tick},
        {"set_sync",
         {{"slop", Kind::text, false, "how far apart the stamps of one set may be; empty: taken out"},
          {"exact", Kind::flag, false, "true: only the same stamp makes a set"}},
         "how close the stamps of the sync inputs must be: one takes the other out",
         set_sync},
    };
}

std::string edit(const std::string& file, const Json& ops, const ResourcePorts& ports) {
    std::string text = file;
    const yaml_text::Form form(text);
    Doc(text, File::tree);  // an EditError when it is not a tree file's form
    return form.back(run_operations(operations(ports), text, ops));
}

std::string empty_tree() { return "version: 1\n"; }

}  // namespace fw_cli::tree_edit
