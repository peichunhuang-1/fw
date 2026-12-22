#include "bt_xml.hpp"

#include <charconv>
#include <tinyxml2.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>

#include "fw/agent.hpp"
#include "fw/tree_file.hpp"
#include "text.hpp"
#include "tree_nodes.hpp"

namespace fw::btxml {
namespace {

namespace fs = std::filesystem;
using internal::ends_with;
using internal::joined;
using internal::plain_name;
using internal::starts_with;
using internal::trim;
using tinyxml2::XMLDocument;
using tinyxml2::XMLElement;

const std::regex& integer_re() {
    static const std::regex r("[-+]?[0-9]+");
    return r;
}
const std::regex& number_re() {
    static const std::regex r("[-+]?([0-9]+(\\.[0-9]*)?|\\.[0-9]+)([eE][-+]?[0-9]+)?");
    return r;
}

// The sections of a tree file that only fw has: carried in an XML comment
const std::vector<std::string>& fw_sections() {
    static const std::vector<std::string> s = {"inputs", "outputs", "resources", "blackboard", "tick", "sync"};
    return s;
}

// The built-in nodes' parameters as BT.CPP writes them: XML attribute -> the fw parameter
struct XmlParam {
    const char* kind;
    const char* xml;
    const char* fw;
    enum class Kind { integer, duration, boolean, key, key_braced, value, case_ } what;
};
const std::vector<XmlParam>& xml_params() {
    static const std::vector<XmlParam> t = {
        {"Parallel", "success_count", "success_count", XmlParam::Kind::integer},
        {"Parallel", "failure_count", "failure_count", XmlParam::Kind::integer},
        {"ParallelAll", "max_failures", "max_failures", XmlParam::Kind::integer},
        {"Repeat", "num_cycles", "num_cycles", XmlParam::Kind::integer},
        {"RetryUntilSuccessful", "num_attempts", "num_attempts", XmlParam::Kind::integer},
        {"Timeout", "msec", "duration", XmlParam::Kind::duration},
        {"Delay", "delay_msec", "delay", XmlParam::Kind::duration},
        {"Sleep", "msec", "duration", XmlParam::Kind::duration},
        {"RunOnce", "then_skip", "then_skip", XmlParam::Kind::boolean},
        {"SkipUnlessUpdated", "entry", "entry", XmlParam::Kind::key},
        {"WaitValueUpdate", "entry", "entry", XmlParam::Kind::key},
        {"SetBlackboard", "output_key", "output_key", XmlParam::Kind::key},
        {"SetBlackboard", "value", "value", XmlParam::Kind::value},
    };
    return t;
}

// Pre / post conditions (scripts): dropping one changes what the tree does
const std::set<std::string>& script_attributes() {
    static const std::set<std::string> s = {"_skipIf",    "_failureIf", "_successIf", "_while",
                                            "_onSuccess", "_onFailure", "_onHalted",  "_post"};
    return s;
}
// Attributes that only describe the node
const std::set<std::string>& info_attributes() {
    static const std::set<std::string> s = {"_description", "_uid", "_fullpath"};
    return s;
}

std::string quoted(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            case '\r': o += "\\r"; break;
            default: o += c;
        }
    }
    return o + "\"";
}

// A literal for a port of type `type`: a string is quoted, a number or a bool is plain
std::string literal_yaml(const std::string& raw, const std::string& type) {
    static const std::regex plain_safe("[A-Za-z0-9_.+\\-]+");
    const bool number = std::regex_match(raw, number_re());
    const bool boolean = raw == "true" || raw == "false";
    if (raw.empty() || type == "fw/string") return quoted(raw);
    if (!type.empty()) {
        const bool special = raw == "null" || raw == "Null" || raw == "NULL" || (raw.front() == '-' && !number);
        return std::regex_match(raw, plain_safe) && !special ? raw : quoted(raw);
    }
    return number || boolean ? raw : quoted(raw);
}

// ---------------------------------------------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------------------------------------------

struct Value {
    bool key = false;
    std::string text;  // key: its name; literal: as written
};

struct INode {
    std::string kind, tag;  // tag: the XML element (Action, Condition, MoveTo, ...)
    std::string name;
    const internal::Builtin* builtin = nullptr;
    bool subtree = false;
    bool autoremap = false;
    std::vector<std::pair<std::string, Value>> ports;         // leaves and SubTrees
    std::vector<std::pair<std::string, std::string>> params;  // built-in nodes: fw parameter, its YAML text
    std::vector<std::pair<std::string, std::string>>
        keys_read;            // built-in nodes: keys they read (entry, variable, value)
    std::string key_written;  // SetBlackboard output_key
    std::vector<INode> children;
    int line = 0;
};

struct IfacePort {
    std::string name, type;
    bool output = false;
};

struct Model {
    std::string cls;  // Action, Condition, Control, Decorator, SubTree
    std::vector<LeafPort> ports;
};

struct ITree {
    std::string id, file, path;
    int line = 0;
    INode root;
    std::string fw_text;  // the fw: comment's YAML, as written
    YAML::Node fw_yaml;
    bool has_fw = false;
    bool used = false;  // a SubTree of another tree here
    std::vector<IfacePort> iface;
    bool iface_known = false;
    int iface_state = 0;  // 0 not done, 1 being computed, 2 done
};

struct Use {
    bool read = false, write = false;
    std::string type;
};

// A tree ID is the tree file's path with __ for / (BT.CPP refuses / in IDs)
const std::string kIdSep = "__";
const std::string kNotAName = "is not a name in fw (letters, digits and _, starting with a letter)";

std::string replaced(std::string s, const std::string& from, const std::string& to) {
    for (auto at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size()))
        s.replace(at, from.size(), to);
    return s;
}

// Why BT.CPP (4.10, probed) cannot take this as a tree ID; empty when it can
std::string bt_id_problem(const std::string& id) {
    for (char c : id) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isspace(u) || u < 0x20 || std::string("\"&'*./:<>?\\|").find(c) != std::string::npos)
            return std::string("BT.CPP does not take ") +
                   (std::isspace(u) ? std::string("white space") : "'" + std::string(1, c) + "'") +
                   " in a tree ID (it refuses \" & ' * . / : < > ? \\ | and white space)";
    }
    return {};
}

class Importer {
public:
    Importer(const Catalog& c, std::string dir) : cat_(c), dir_(std::move(dir)) {}

    ImportResult run(const std::string& xml_file) {
        load(xml_file, "", 0);
        if (trees_.empty() && rep_.errors.empty()) error(xml_file, 0, "no <BehaviorTree> in the file");
        for (const auto& id : order_) convert(trees_[id]);
        for (const auto& id : order_) mark_used(trees_[id].root, trees_[id]);
        for (const auto& id : order_) interface_of(trees_[id]);
        ImportResult r;
        for (const auto& id : order_) {
            auto& t = trees_[id];
            std::map<std::string, Use> uses;
            usage(t.root, t, uses);  // also expands _autoremap
            if (!t.used && !t.has_fw) {
                std::vector<std::string> keys;
                for (const auto& [k, u] : uses)
                    if (u.read && !u.write) keys.push_back(k);
                if (!keys.empty()) rep_.candidates.emplace_back(t.path, keys);
            }
            r.files.emplace_back(t.path, text_of(t));
        }
        for (const auto& [kind, cmd] : scaffold_) rep_.scaffold.push_back(cmd);
        r.report = std::move(rep_);
        if (!r.report.errors.empty()) r.files.clear();
        return r;
    }

private:
    const Catalog& cat_;
    std::string dir_;
    Report rep_;
    std::vector<std::unique_ptr<XMLDocument>> docs_;
    std::vector<std::string> loading_;
    std::set<std::string> loaded_;
    std::map<std::string, ITree> trees_;
    std::vector<std::string> order_;
    std::map<std::string, const XMLElement*> tree_el_;
    std::map<std::string, Model> models_;
    std::map<std::string, std::string> scaffold_;  // kind -> command

    void error(const std::string& f, int line, const std::string& m) { rep_.errors.push_back({f, line, m}); }
    void warning(const std::string& f, int line, const std::string& m) { rep_.warnings.push_back({f, line, m}); }
    void dropped(const std::string& f, int line, const std::string& m) { rep_.dropped.push_back({f, line, m}); }

    // ---- reading ----
    void load(const std::string& file, const std::string& from, int from_line) {
        std::error_code ec;
        const std::string canon = fs::weakly_canonical(fs::absolute(file), ec).string();
        if (std::find(loading_.begin(), loading_.end(), canon) != loading_.end()) {
            error(from, from_line,
                  "<include> of " + file + " includes itself (through " + joined(loading_, " -> ") + ")");
            return;
        }
        if (!loaded_.insert(canon).second) return;  // included twice: its trees are already here
        auto doc = std::make_unique<XMLDocument>();
        if (doc->LoadFile(file.c_str()) != tinyxml2::XML_SUCCESS) {
            const bool missing = doc->ErrorID() == tinyxml2::XML_ERROR_FILE_NOT_FOUND ||
                                 doc->ErrorID() == tinyxml2::XML_ERROR_FILE_COULD_NOT_BE_OPENED;
            if (missing) error(from.empty() ? file : from, from_line, "cannot read " + file);
            else error(file, doc->ErrorLineNum(), std::string("not well-formed XML: ") + doc->ErrorStr());
            return;
        }
        const XMLElement* root = doc->RootElement();
        if (!root || std::string(root->Name()) != "root") {
            error(file, root ? root->GetLineNum() : 0, "a BT.CPP file's element is <root BTCPP_format=\"4\">");
            return;
        }
        const char* format = root->Attribute("BTCPP_format");
        if (!format || std::string(format) != "4") {
            error(file, root->GetLineNum(),
                  std::string("fw reads BTCPP_format=\"4\"") +
                      (format ? ", not \"" + std::string(format) + "\"" : " (the file does not say which)") +
                      "; Groot2 converts a version 3 file to version 4");
            return;
        }
        // BT.CPP lets the only tree of a file go without ID; that tree takes the file's name
        int trees_here = 0, includes_here = 0;
        for (const XMLElement* e = root->FirstChildElement(); e; e = e->NextSiblingElement()) {
            trees_here += std::string(e->Name()) == "BehaviorTree";
            includes_here += std::string(e->Name()) == "include";
        }
        const bool lone = loading_.empty() && trees_here == 1 && includes_here == 0;
        loading_.push_back(canon);
        for (const XMLElement* e = root->FirstChildElement(); e; e = e->NextSiblingElement()) {
            const std::string tag = e->Name();
            if (tag == "include") {
                if (e->Attribute("ros_pkg")) {
                    error(file, e->GetLineNum(),
                          "<include ros_pkg=...> is not supported: fw does not look up ROS "
                          "packages; give the path relative to this file");
                    continue;
                }
                const char* p = e->Attribute("path");
                if (!p) {
                    error(file, e->GetLineNum(), "<include> needs path");
                    continue;
                }
                const fs::path inc = fs::path(p).is_absolute() ? fs::path(p) : fs::path(file).parent_path() / p;
                load(inc.lexically_normal().string(), file, e->GetLineNum());
            } else if (tag == "BehaviorTree") {
                const char* written_id = e->Attribute("ID");
                std::string named;
                if (!written_id && lone) {
                    named = fs::path(file).stem().string();
                    warning(file, e->GetLineNum(),
                            "<BehaviorTree> has no ID: it is the only tree, so it takes the "
                            "file's name, '" +
                                named + "'; give it ID=\"...\" to choose another");
                } else if (!written_id) {
                    error(file, e->GetLineNum(),
                          "<BehaviorTree> needs ID when there are several trees: add ID=\"...\" "
                          "(it names the tree file: nav -> nav.tree.yaml, common__nav -> "
                          "common/nav.tree.yaml)");
                    continue;
                }
                const std::string id = written_id ? std::string(written_id) : named;
                if (trees_.count(id)) {
                    error(file, e->GetLineNum(),
                          "BehaviorTree '" + id + "' is defined twice (also in " + trees_[id].file + ":" +
                              std::to_string(trees_[id].line) + ")");
                    continue;
                }
                ITree t;
                t.id = id;
                t.file = file;
                t.line = e->GetLineNum();
                if (auto why = id_problem(id); !why.empty())
                    error(file, t.line, "BehaviorTree ID '" + t.id + "': " + why);
                t.path = path_of(t.id);
                trees_[id] = std::move(t);
                order_.push_back(id);
                tree_el_[id] = e;
            } else if (tag == "TreeNodesModel") {
                read_models(e);
            } else {
                warning(file, e->GetLineNum(),
                        "<" + tag + "> is not read (fw reads <BehaviorTree>, <TreeNodesModel> and <include>)");
            }
        }
        loading_.pop_back();
        docs_.push_back(std::move(doc));
    }

    // The ID is the file's path under the folder, without .tree.yaml, __ for /
    static std::string id_problem(const std::string& id) {
        static const std::regex seg("[A-Za-z0-9_.\\-]+");
        const std::string how =
            "it names the tree file (nav -> nav.tree.yaml, common__approach -> "
            "common/approach.tree.yaml)";
        if (id.find('/') != std::string::npos) return how + ", with __ for /; rename the tree in the XML";
        if (id.find("___") != std::string::npos)
            return how + ", and ___ cannot say where the / goes; rename the tree in the XML";
        const std::string path = replaced(id, kIdSep, "/");
        if (path.empty() || path.front() == '/' || path.back() == '/')
            return how + ", so it cannot be empty or start or end with __";
        std::stringstream ss(path);
        std::string s;
        while (std::getline(ss, s, '/')) {
            if (!std::regex_match(s, seg) || (s + ".").find("..") != std::string::npos)
                return how +
                       ", so each part is letters, digits, _, - and . (no spaces, no .., no . at its end, no empty "
                       "part between __); rename the tree in the XML";
        }
        return {};
    }

    void read_models(const XMLElement* m) {
        for (const XMLElement* e = m->FirstChildElement(); e; e = e->NextSiblingElement()) {
            const char* id = e->Attribute("ID");
            if (!id) continue;
            Model md;
            md.cls = e->Name();
            for (const XMLElement* p = e->FirstChildElement(); p; p = p->NextSiblingElement()) {
                const std::string ptag = p->Name();
                const char* name = p->Attribute("name");
                if (!name) continue;
                LeafPort lp;
                lp.name = name;
                lp.dir = ptag == "output_port" ? PortDir::out : ptag == "inout_port" ? PortDir::inout : PortDir::in;
                if (const char* ty = p->Attribute("type")) lp.type = type_id_of_cpp(ty);
                md.ports.push_back(std::move(lp));
            }
            models_[id] = std::move(md);
        }
    }

    // ---- nodes ----
    void convert(ITree& t) {
        const XMLElement* e = tree_el_[t.id];
        // The sections only fw has
        for (const tinyxml2::XMLNode* n = e->FirstChild(); n; n = n->NextSibling()) {
            const auto* c = n->ToComment();
            if (!c || !c->Value()) continue;
            std::string v = c->Value();
            const auto lead = v.find_first_not_of(" \t\r\n");
            if (lead == std::string::npos || v.compare(lead, 3, "fw:") != 0) continue;
            const auto nl = v.find('\n', lead);
            std::string body = nl == std::string::npos ? "" : v.substr(nl + 1);
            restore(t, body, c->GetLineNum());
        }
        int count = 0;
        const XMLElement* first = nullptr;
        for (const XMLElement* c = e->FirstChildElement(); c; c = c->NextSiblingElement()) {
            if (!first) first = c;
            ++count;
        }
        if (count != 1) {
            error(t.file, t.line,
                  "BehaviorTree '" + t.id + "' has " + std::to_string(count) + " root nodes; a tree has one");
            return;
        }
        std::set<std::string> names;
        t.root = node(first, t, names);
    }

    void restore(ITree& t, std::string body, int line) {
        // Drop the indentation the lines share (an editor may indent the comment)
        std::vector<std::string> lines;
        std::stringstream ss(body);
        for (std::string l; std::getline(ss, l);) lines.push_back(l);
        while (!lines.empty() && trim(lines.back()).empty()) lines.pop_back();
        std::size_t common = std::string::npos;
        for (const auto& l : lines)
            if (!trim(l).empty()) common = std::min(common, l.find_first_not_of(' '));
        if (common == std::string::npos) common = 0;
        std::string text;
        for (const auto& l : lines) text += (l.size() >= common ? l.substr(common) : trim(l)) + "\n";
        YAML::Node y;
        try {
            y = YAML::Load(text);
        } catch (const YAML::Exception& ex) {
            error(t.file, line, "the fw: comment is not YAML: " + ex.msg);
            return;
        }
        if (!y.IsMap() && !y.IsNull()) {
            error(t.file, line,
                  "the fw: comment holds a tree file's inputs, outputs, resources, blackboard, tick and sync");
            return;
        }
        for (const auto& kv : y) {
            const std::string k = kv.first.Scalar();
            if (std::find(fw_sections().begin(), fw_sections().end(), k) == fw_sections().end())
                error(t.file, line, "the fw: comment holds " + joined(fw_sections(), ", ") + ", not '" + k + "'");
        }
        t.fw_text = text;
        t.fw_yaml = y;
        t.has_fw = true;
    }

    Value value(const std::string& raw, const std::string& port, const std::string& file, int line,
                const std::string& what) {
        Value v;
        if (raw == "{=}") {
            v.key = true;
            v.text = port;
        } else if (raw.size() >= 2 && raw.front() == '{' && raw.back() == '}') {
            v.key = true;
            v.text = raw.substr(1, raw.size() - 2);
            if (!v.text.empty() && v.text.front() == '@') {
                error(file, line,
                      what + ": '" + raw +
                          "' is a root blackboard key (@), which fw does not have: a tree's "
                          "keys are its own, and a SubTree's interface is remapped");
                return v;
            }
        } else {
            v.text = raw;
            return v;
        }
        if (!plain_name(v.text)) error(file, line, what + ": the key '" + v.text + "' " + kNotAName);
        else if (v.text == "status")
            error(file, line, what + ": 'status' is the behavior block's built-in output in fw; rename the key");
        return v;
    }

    // An attribute of a SubTree or of a BT algorithm is a port of the tree file's node
    void add_port(INode& n, const std::string& name, const std::string& raw, const std::string& file) {
        const std::string what = "<" + n.kind + "> ";
        if (!plain_name(name)) error(file, n.line, what + "port '" + name + "' " + kNotAName + "; rename the port");
        else n.ports.emplace_back(name, value(raw, name, file, n.line, what + name));
    }

    INode node(const XMLElement* e, ITree& t, std::set<std::string>& names) {
        INode n;
        n.tag = e->Name();
        n.line = e->GetLineNum();
        const std::string& file = t.file;
        const bool generic = n.tag == "Action" || n.tag == "Condition" || n.tag == "Control" || n.tag == "Decorator";
        n.kind = n.tag;
        if (generic) {
            const char* id = e->Attribute("ID");
            if (!id) {
                error(file, n.line, "<" + n.tag + "> needs ID (the node's kind)");
                return n;
            }
            n.kind = id;
        }
        n.subtree = n.kind == "SubTree";
        if (!n.subtree) n.builtin = internal::find_builtin(n.kind);
        const std::string what = "<" + n.kind + ">";
        std::vector<const XMLElement*> kids;
        for (const XMLElement* c = e->FirstChildElement(); c; c = c->NextSiblingElement()) kids.push_back(c);

        if (!plain_name(n.kind)) {
            error(file, n.line,
                  "'" + n.kind + "' cannot be a node's kind in fw (a BT algorithm's name: letters, digits and _)");
            return n;
        }
        const bool script = n.kind == "Script" || n.kind == "ScriptCondition";
        if (script)
            dropped(file, n.line,
                    what +
                        ": scripts are not supported; kept as a placeholder leaf, to be written "
                        "as a BT algorithm");
        if (!n.builtin && !n.subtree && !kids.empty()) {
            error(file, n.line,
                  "fw has no " + what + ": only the built-in control and decorator nodes have children" +
                      (n.kind == "Precondition"
                           ? "; Precondition is a script: use a condition leaf with IfThenElse or Sequence"
                           : ""));
            return n;
        }

        const char* sub_id = nullptr;
        for (const auto* a = e->FirstAttribute(); a; a = a->Next()) {
            const std::string an = a->Name(), av = a->Value();
            if (an == "ID") {
                if (n.subtree && !generic) sub_id = a->Value();
                continue;
            }
            if (an == "name") {
                if (!plain_name(av))
                    dropped(
                        file, n.line,
                        what + " name '" + av +
                            "' is not an instance name in fw (letters, digits and _, starting with a letter); the node gets the default name");
                else if (!names.insert(av).second)
                    dropped(file, n.line,
                            what + " name '" + av + "' is used twice in this tree; the node gets the default name");
                else n.name = av;
                continue;
            }
            if (!an.empty() && an[0] == '_') {
                if (n.subtree && an == "_autoremap") {
                    if (av == "true" || av == "1") n.autoremap = true;
                    else if (av != "false" && av != "0")
                        error(file, n.line, what + " _autoremap is true or false, not '" + av + "'");
                } else if (script_attributes().count(an)) {
                    error(file, n.line,
                          what + " " + an +
                              ": pre / post conditions are scripts, which fw does not support; "
                              "without it the tree would do something else");
                } else if (info_attributes().count(an)) {
                    dropped(file, n.line, what + " " + an + " is not kept");
                } else {
                    error(file, n.line, what + " " + an + " is not supported");
                }
                continue;
            }
            if (n.subtree) {
                if (an == "tree")
                    error(file, n.line,
                          what + " port 'tree': fw tree files use tree for the SubTree's file; rename the port");
                else add_port(n, an, av, file);
            } else if (n.builtin) {
                builtin_param(n, an, av, file, what);
            } else {
                if (an == "child" || an == "children") {
                    error(file, n.line, what + " port '" + an + "': child and children are reserved in fw tree files");
                    continue;
                }
                add_port(n, an, av, file);
            }
        }
        if (n.subtree) {
            if (!sub_id) {
                error(file, n.line, "<SubTree> needs ID (the tree it runs)");
                n.subtree = false;
                n.kind = "AlwaysFailure";  // not written: there is an error
                n.builtin = internal::find_builtin(n.kind);
                n.ports.clear();
                return n;
            }
            n.kind = "SubTree";
            n.params.emplace_back("tree", sub_id);  // the ID, resolved to a path when written
            if (!kids.empty()) error(file, n.line, "<SubTree> has no children: they are in its <BehaviorTree>");
            return n;
        }
        if (n.builtin) {
            for (const auto& p : n.builtin->params) {
                const bool optional = p == "success_count" || p == "failure_count" || p == "max_failures" ||
                                      p == "then_skip";
                if (optional) continue;
                auto named = [&](const auto& x) { return x.first == p; };
                const bool have = std::any_of(n.params.begin(), n.params.end(), named) ||
                                  std::any_of(n.keys_read.begin(), n.keys_read.end(), named) ||
                                  (p == "output_key" && !n.key_written.empty());
                if (!have) error(file, n.line, what + " needs " + xml_name(n.kind, p));
            }
            const auto cls = n.builtin->cls;
            if (cls == TreeNodeClass::control) {
                if (kids.empty()) error(file, n.line, what + " is a control node and has no children");
            } else if (cls == TreeNodeClass::decorator) {
                if (kids.size() != 1)
                    error(file, n.line, what + " is a decorator: it has one child, not " + std::to_string(kids.size()));
            } else if (!kids.empty()) {
                error(file, n.line, what + " is a leaf and has no children");
            }
            if (cls == TreeNodeClass::control || cls == TreeNodeClass::decorator)
                for (const auto* c : kids) n.children.push_back(node(c, t, names));
            return n;
        }
        // A BT algorithm (or a placeholder for one)
        if (!script) leaf_check(n, file);
        return n;
    }

    static std::string xml_name(const std::string& kind, const std::string& fw) {
        for (const auto& p : xml_params())
            if (kind == p.kind && fw == p.fw) return p.xml;
        return fw;
    }

    void builtin_param(INode& n, const std::string& an, const std::string& av, const std::string& file,
                       const std::string& what) {
        const bool braced = av.size() >= 2 && av.front() == '{' && av.back() == '}';
        if (n.kind.rfind("Switch", 0) == 0) {
            if (an == "variable") {
                Value v = value(av, an, file, n.line, what + " variable");
                if (!v.key) error(file, n.line, what + " variable names a key (variable=\"{mode}\"), not '" + av + "'");
                else n.keys_read.emplace_back("variable", v.text);
                return;
            }
            const auto cases = static_cast<std::size_t>(n.kind[6] - '0');
            if (an.rfind("case_", 0) == 0 && std::regex_match(an.substr(5), std::regex("[1-9]")) &&
                static_cast<std::size_t>(an[5] - '0') <= cases) {
                if (braced) error(file, n.line, what + " " + an + " is a value in fw, not a key ('" + av + "')");
                else n.params.emplace_back(an, literal_yaml(av, ""));
                return;
            }
        }
        for (const auto& p : xml_params()) {
            if (n.kind != p.kind || an != p.xml) continue;
            const std::string pw = what + " " + an;
            if (braced && (p.what == XmlParam::Kind::integer || p.what == XmlParam::Kind::duration ||
                           p.what == XmlParam::Kind::boolean)) {
                error(file, n.line, pw + " is a constant in fw tree files, not a key ('" + av + "')");
                return;
            }
            switch (p.what) {
                case XmlParam::Kind::integer:
                    if (!std::regex_match(av, integer_re()))
                        error(file, n.line, pw + " is an integer, not '" + av + "'");
                    else n.params.emplace_back(p.fw, av.front() == '+' ? av.substr(1) : av);
                    return;
                case XmlParam::Kind::duration: {
                    long long ms = 0;
                    const auto [end, ec] = std::from_chars(av.data(), av.data() + av.size(), ms);
                    if (!std::regex_match(av, std::regex("[0-9]+")))
                        error(file, n.line, pw + " is a number of milliseconds, not '" + av + "'");
                    else if (ec != std::errc() || end != av.data() + av.size())  // more digits than a duration holds
                        error(file, n.line, pw + " is too large a number of milliseconds ('" + av + "')");
                    else n.params.emplace_back(p.fw, ms == 0 ? "0" : std::to_string(ms) + "ms");
                    return;
                }
                case XmlParam::Kind::boolean:
                    if (av == "true" || av == "1") n.params.emplace_back(p.fw, "true");
                    else if (av == "false" || av == "0") n.params.emplace_back(p.fw, "false");
                    else error(file, n.line, pw + " is true or false, not '" + av + "'");
                    return;
                case XmlParam::Kind::key: {
                    Value v = value(braced ? av : "{" + av + "}", an, file, n.line, pw);
                    if (n.kind == "SetBlackboard") n.key_written = v.text;
                    else n.keys_read.emplace_back(p.fw, v.text);
                    return;
                }
                case XmlParam::Kind::value: {
                    Value v = value(av, an, file, n.line, pw);
                    if (v.key) {
                        n.keys_read.emplace_back("value", v.text);
                    } else {
                        n.params.emplace_back("value", literal_yaml(av, ""));
                    }
                    return;
                }
                default: return;
            }
        }
        std::vector<std::string> known;
        for (const auto& p : xml_params())
            if (n.kind == p.kind) known.push_back(p.xml);
        if (n.kind.rfind("Switch", 0) == 0) known = {"variable", "case_1", "...", "case_" + std::string(1, n.kind[6])};
        error(
            file, n.line,
            what + " has no attribute '" + an + "'" + (known.empty() ? "" : " (it takes " + joined(known, ", ") + ")"));
    }

    void leaf_check(INode& n, const std::string& file) {
        if (cat_.count(n.kind) || scaffold_.count(n.kind)) return;
        const auto m = models_.find(n.kind);
        warning(file, n.line,
                "no manifest lists a BT algorithm '" + n.kind +
                    "': the tree file keeps it as a placeholder, "
                    "and fw check reports it until there is one (see the fw scaffold command)");
        std::string cmd = "fw scaffold " + n.kind + " --kind ";
        if (m != models_.end()) {
            cmd += m->second.cls == "Condition" ? "bt_condition" : "bt_action";
            for (const auto& p : m->second.ports) {
                cmd += p.dir == PortDir::in ? " --input " : p.dir == PortDir::out ? " --output " : " --inout ";
                cmd += p.name + (p.type.empty() ? "" : "=" + p.type);
            }
        } else {
            cmd += n.tag == "Condition" ? "bt_condition" : "bt_action";
            std::vector<std::string> ports;
            for (const auto& [k, v] : n.ports) ports.push_back(k);
            if (!ports.empty()) cmd += "   # ports, direction not known (no TreeNodesModel): " + joined(ports, ", ");
        }
        scaffold_[n.kind] = cmd;
    }

    // ---- SubTrees and their interfaces ----
    void mark_used(const INode& n, const ITree& in) {
        if (n.subtree) {
            const std::string& id = n.params.front().second;
            auto it = trees_.find(id);
            if (it != trees_.end()) it->second.used = true;
            else if (const auto why = id_problem(id); !why.empty())
                error(in.file, n.line, "SubTree ID '" + id + "': " + why);
            else
                warning(in.file, n.line,
                        "SubTree '" + id + "' is not in this XML: the tree file names " + path_of(id) +
                            ", which has to exist");
        }
        for (const auto& c : n.children) mark_used(c, in);
    }

    std::string path_of(const std::string& id) const {
        return (dir_.empty() ? "" : dir_ + "/") + replaced(id, kIdSep, "/") + ".tree.yaml";
    }

    void calls(const INode& n, const std::string& id, std::vector<const INode*>& out) const {
        if (n.subtree && n.params.front().second == id) out.push_back(&n);
        for (const auto& c : n.children) calls(c, id, out);
    }

    void interface_of(ITree& t) {
        if (t.iface_state == 2) return;
        if (t.iface_state == 1) {
            error(t.file, t.line,
                  "BehaviorTree '" + t.id + "' runs itself through its SubTrees; a tree cannot contain itself");
            t.iface_state = 2;
            return;
        }
        t.iface_state = 1;
        if (t.has_fw) {
            for (const char* sec : {"inputs", "outputs"})
                if (t.fw_yaml[sec] && t.fw_yaml[sec].IsMap())
                    for (const auto& kv : t.fw_yaml[sec]) {
                        IfacePort p;
                        p.name = kv.first.Scalar();
                        if (kv.second.IsMap() && kv.second["type"]) p.type = kv.second["type"].Scalar();
                        p.output = std::string(sec) == "outputs";
                        t.iface.push_back(p);
                    }
            t.iface_known = true;
            t.iface_state = 2;
            return;
        }
        if (!t.used) {
            t.iface_state = 2;
            return;
        }
        std::map<std::string, Use> uses;
        usage(t.root, t, uses);
        auto add = [&](const std::string& name, const std::string& type, std::optional<bool> output) {
            if (std::any_of(t.iface.begin(), t.iface.end(), [&](const IfacePort& p) { return p.name == name; })) return;
            IfacePort p;
            p.name = name;
            const auto u = uses.find(name);
            p.type = !type.empty() ? type : u != uses.end() ? u->second.type : "";
            if (p.type.empty()) p.type = "TODO_type";
            p.output = output ? *output : u != uses.end() && u->second.write;
            t.iface.push_back(p);
        };
        const auto m = models_.find(t.id);
        if (m != models_.end() && m->second.cls == "SubTree") {
            for (const auto& p : m->second.ports)
                if (plain_name(p.name)) add(p.name, p.type, p.dir != PortDir::in);
                else error(t.file, t.line, "TreeNodesModel: SubTree '" + t.id + "' port '" + p.name + "' " + kNotAName);
            t.iface_known = true;
        }
        for (const auto& id : order_) {
            std::vector<const INode*> cs;
            calls(trees_[id].root, t.id, cs);
            for (const auto* c : cs)
                for (const auto& [port, v] : c->ports) add(port, "", std::nullopt);
        }
        if (!t.iface.empty()) t.iface_known = true;
        t.iface_state = 2;
    }

    // Keys each node reads and writes, with their types where known; expands _autoremap
    void usage(INode& n, ITree& t, std::map<std::string, Use>& uses) {
        auto use = [&](const std::string& key, bool read, bool write, const std::string& type) {
            auto& u = uses[key];
            u.read = u.read || read;
            u.write = u.write || write;
            if (u.type.empty() && !type.empty()) u.type = type;
        };
        for (const auto& [what, key] : n.keys_read) use(key, true, false, "");
        if (!n.key_written.empty()) use(n.key_written, false, true, "");
        if (n.subtree) {
            const std::string& id = n.params.front().second;
            auto it = trees_.find(id);
            if (it != trees_.end()) {
                interface_of(it->second);
                auto& sub = it->second;
                if (n.autoremap) {
                    n.autoremap = false;
                    if (!sub.iface_known)
                        error(t.file, n.line,
                              "SubTree '" + id +
                                  "' _autoremap: fw writes each remap, and the tree's "
                                  "interface is not known (no TreeNodesModel, no remaps elsewhere); write its "
                                  "ports as attributes");
                    for (const auto& p : sub.iface)
                        if (std::none_of(n.ports.begin(), n.ports.end(),
                                         [&](const auto& x) { return x.first == p.name; }))
                            n.ports.emplace_back(p.name, Value{true, p.name});
                }
                for (const auto& [port, v] : n.ports) {
                    const auto ip = std::find_if(sub.iface.begin(), sub.iface.end(),
                                                 [&](const IfacePort& p) { return p.name == port; });
                    if (v.key)
                        use(v.text, ip == sub.iface.end() || !ip->output, ip != sub.iface.end() && ip->output,
                            ip != sub.iface.end() && ip->type != "TODO_type" ? ip->type : "");
                }
            } else if (n.autoremap) {
                n.autoremap = false;
                error(t.file, n.line,
                      "SubTree '" + id + "' _autoremap: the tree is not in this XML, so its interface is not known");
            }
        } else if (!n.builtin) {
            const auto c = cat_.find(n.kind);
            const auto m = models_.find(n.kind);
            for (const auto& [port, v] : n.ports) {
                if (!v.key) continue;
                const LeafPort* lp = nullptr;
                if (c != cat_.end()) {
                    for (const auto& p : c->second.ports)
                        if (p.name == port) lp = &p;
                } else if (m != models_.end()) {
                    for (const auto& p : m->second.ports)
                        if (p.name == port) lp = &p;
                }
                if (lp) use(v.text, lp->dir != PortDir::out, lp->dir != PortDir::in, lp->type);
                else uses[v.text];  // direction not known
            }
        }
        for (auto& ch : n.children) usage(ch, t, uses);
    }

    // The type of a port, for its literal
    std::string port_type(const INode& n, const std::string& port) const {
        if (n.subtree) {
            auto it = trees_.find(n.params.front().second);
            if (it == trees_.end()) return {};
            for (const auto& p : it->second.iface)
                if (p.name == port && p.type != "TODO_type") return p.type;
            return {};
        }
        if (auto c = cat_.find(n.kind); c != cat_.end()) {
            for (const auto& p : c->second.ports)
                if (p.name == port) return p.type;
        } else if (auto m = models_.find(n.kind); m != models_.end()) {
            for (const auto& p : m->second.ports)
                if (p.name == port) return p.type;
        }
        return {};
    }

    // ---- writing ----
    std::string text_of(const ITree& t) const {
        std::string o = "# Imported from " + fs::path(t.file).filename().string() + " (BehaviorTree " + t.id +
                        ") by fw bt import\n";
        o += "version: 1\n";
        if (t.has_fw) {
            o += t.fw_text;
        } else if (t.used && !t.iface.empty()) {
            std::string in, out;
            for (const auto& p : t.iface) (p.output ? out : in) += "  " + p.name + ": { type: " + p.type + " }\n";
            if (!in.empty()) o += "inputs:\n" + in;
            if (!out.empty()) o += "outputs:\n" + out;
        }
        o += "root:\n";
        write_node(t.root, o, "  ", 4);
        return o;
    }

    void write_node(const INode& n, std::string& o, const std::string& first, int body) const {
        o += first + n.kind + ":";
        const std::string pad(static_cast<std::size_t>(body), ' ');
        std::vector<std::string> lines;
        if (!n.name.empty()) lines.push_back("name: " + n.name);
        if (n.subtree) {
            lines.push_back("tree: " + path_of(n.params.front().second));
        } else {
            for (const auto& [k, v] : n.params) lines.push_back(k + ": " + v);
            for (const auto& [k, key] : n.keys_read)
                lines.push_back(k + ": " + (k == "entry" ? key : quoted("{" + key + "}")));
            if (!n.key_written.empty()) lines.push_back("output_key: " + n.key_written);
        }
        for (const auto& [k, v] : n.ports)
            lines.push_back(k + ": " + (v.key ? quoted("{" + v.text + "}") : literal_yaml(v.text, port_type(n, k))));
        if (lines.empty() && n.children.empty()) {
            o += " {}\n";
            return;
        }
        o += "\n";
        for (const auto& l : lines) o += pad + l + "\n";
        if (n.builtin && n.builtin->cls == TreeNodeClass::decorator && !n.children.empty()) {
            o += pad + "child:\n";
            write_node(n.children.front(), o, pad + "  ", body + 4);
        } else if (!n.children.empty()) {
            o += pad + "children:\n";
            for (const auto& c : n.children) write_node(c, o, pad + "  - ", body + 6);
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------------------------------------------

class Exporter {
public:
    Exporter(std::string graphs, const Catalog& c) : graphs_(std::move(graphs)), cat_(c) {}

    ExportResult run(const std::string& tree) {
        ExportResult r;
        auto parsed = parse_tree_file(graphs_, tree);
        if (!parsed.tree) {
            for (const auto& d : parsed.diagnostics)
                if (d.severity == Severity::error) rep_.errors.push_back({d.file, d.line, d.message});
            if (rep_.errors.empty())
                for (const auto& e : parsed.errors) rep_.errors.push_back({tree, 0, e});
            r.report = std::move(rep_);
            return r;
        }
        collect(parsed.tree);
        std::map<std::string, std::string> ids;
        for (const auto* t : trees_) {
            const std::string id = id_of(t->path);
            if (auto why = id_path_problem(t->path); !why.empty()) rep_.errors.push_back({t->path, 0, why});
            if (auto it = ids.find(id); it != ids.end())
                rep_.errors.push_back({t->path, 0,
                                       "the tree files " + it->second + " and " + t->path +
                                           " both become "
                                           "BehaviorTree ID '" +
                                           id + "'; rename one"});
            ids[id] = t->path;
        }
        XMLDocument doc;
        doc.InsertEndChild(doc.NewDeclaration());
        XMLElement* root = doc.NewElement("root");
        root->SetAttribute("BTCPP_format", "4");
        root->SetAttribute("main_tree_to_execute", id_of(parsed.tree->path).c_str());
        doc.InsertEndChild(root);
        for (const auto* t : trees_) {
            XMLElement* bt = doc.NewElement("BehaviorTree");
            bt->SetAttribute("ID", id_of(t->path).c_str());
            root->InsertEndChild(bt);
            if (auto c = fw_comment(*t); !c.empty()) bt->InsertEndChild(doc.NewComment(c.c_str()));
            bt->InsertEndChild(element(doc, t->root, *t));
        }
        models(doc, root);
        if (rep_.errors.empty()) {
            tinyxml2::XMLPrinter p;
            doc.Print(&p);
            r.xml = p.CStr();
        }
        r.report = std::move(rep_);
        return r;
    }

private:
    std::string graphs_;
    const Catalog& cat_;
    Report rep_;
    std::vector<const TreeSpec*> trees_;  // the root first, then the SubTrees as they are found
    std::vector<std::shared_ptr<const TreeSpec>> keep_;
    std::vector<std::string> leaves_;  // BT algorithms used, in order

    // The path under trees/ (or graphs/), without .tree.yaml, __ for /
    static std::string id_of(const std::string& path) {
        std::string id = path;
        if (starts_with(id, "trees/")) id = id.substr(6);
        const std::string ext = ".tree.yaml";
        if (id.size() > ext.size() && ends_with(id, ext)) id.resize(id.size() - ext.size());
        return replaced(id, "/", kIdSep);
    }

    // Why the tree file's ID would not come back as its path, or BT.CPP would not take it
    static std::string id_path_problem(const std::string& path) {
        const std::string id = id_of(path);
        std::string bare = path;
        if (starts_with(bare, "trees/")) bare = bare.substr(6);
        if (bare.find(kIdSep) != std::string::npos)
            return "its BehaviorTree ID writes / as __, so a tree file's folders and name cannot hold __; rename it";
        if (id.find("___") != std::string::npos)
            return "its BehaviorTree ID '" + id +
                   "' writes / as __, and a _ next to a / makes ___, which cannot say "
                   "where the / was; rename the folder or file";
        if (auto why = bt_id_problem(id); !why.empty())
            return "its BehaviorTree ID is '" + id + "': " + why + "; rename the tree file";
        return {};
    }

    void collect(const std::shared_ptr<const TreeSpec>& t) {
        if (std::any_of(trees_.begin(), trees_.end(), [&](const TreeSpec* x) { return x->path == t->path; })) return;
        keep_.push_back(t);
        trees_.push_back(t.get());
        std::function<void(const TreeNode&)> walk = [&](const TreeNode& n) {
            if (n.cls == TreeNodeClass::subtree && n.subtree) collect(n.subtree);
            if (!n.builtin && n.cls == TreeNodeClass::leaf &&
                std::find(leaves_.begin(), leaves_.end(), n.kind) == leaves_.end())
                leaves_.push_back(n.kind);
            for (const auto& c : n.children) walk(c);
        };
        walk(t->root);
    }

    // The tree file's own text of its fw-only sections
    std::string fw_comment(const TreeSpec& t) {
        std::ifstream f(t.file, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string text = ss.str();
        YAML::Node y;
        try {
            y = YAML::Load(text);
        } catch (const YAML::Exception&) { return {}; }
        if (!y.IsMap()) return {};
        std::vector<std::pair<int, std::string>> keys;  // line (0-based), key
        for (const auto& kv : y) keys.emplace_back(kv.first.Mark().line, kv.first.Scalar());
        std::sort(keys.begin(), keys.end());
        std::vector<std::string> lines;
        std::stringstream ls(text);
        for (std::string l; std::getline(ls, l);) lines.push_back(l);
        std::string out;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (std::find(fw_sections().begin(), fw_sections().end(), keys[i].second) == fw_sections().end()) continue;
            const auto from = static_cast<std::size_t>(keys[i].first);
            const auto to = i + 1 < keys.size() ? static_cast<std::size_t>(keys[i + 1].first) : lines.size();
            std::vector<std::string> part(lines.begin() + static_cast<long>(from),
                                          lines.begin() + static_cast<long>(std::min(to, lines.size())));
            while (!part.empty() && (trim(part.back()).empty() || trim(part.back())[0] == '#')) part.pop_back();
            for (const auto& l : part) out += l + "\n";
        }
        if (out.empty()) return {};
        if (out.find("--") != std::string::npos || out.back() == '-') {
            rep_.warnings.push_back({t.path, 0,
                                     "its inputs / outputs / blackboard text holds '--', which an XML comment "
                                     "cannot; the fw: comment is left out, so an import will not restore them"});
            rep_.dropped.push_back({t.path, 0, "inputs, outputs, resources, blackboard, tick and sync (fw only)"});
            return {};
        }
        return " fw: what only fw tree files have; fw bt import restores it\n" + out;
    }

    static std::string ms(Duration d, bool& exact) {
        const auto ns = d.count();
        exact = ns % 1000000 == 0;
        return std::to_string(ns / 1000000);
    }

    // A literal as an attribute: scalars as written
    bool literal_text(const TreeValue& v, std::string& out) {
        if (v.is_key) {
            out = "{" + v.key + "}";
            return true;
        }
        if (v.literal.kind != ParamNode::Kind::scalar) return false;
        out = v.literal.scalar;
        return true;
    }

    XMLElement* element(XMLDocument& doc, const TreeNode& n, const TreeSpec& t) {
        XMLElement* e = doc.NewElement(n.kind.c_str());
        if (n.cls == TreeNodeClass::subtree) e->SetAttribute("ID", id_of(n.tree_path).c_str());
        e->SetAttribute("name", n.name.c_str());
        auto attr = [&](const char* k, const std::string& v) { e->SetAttribute(k, v.c_str()); };
        auto duration = [&](const char* k) {
            bool exact = true;
            const std::string v = ms(n.duration.value_or(Duration(0)), exact);
            if (!exact)
                rep_.errors.push_back({t.path, n.line,
                                       n.kind + " " + n.name + ": BT.CPP counts whole milliseconds, and " +
                                           std::to_string(n.duration->count()) + " ns is not"});
            attr(k, v);
        };
        const std::string& k = n.kind;
        if (k == "Parallel") {
            attr("success_count", std::to_string(n.success_count));
            attr("failure_count", std::to_string(n.failure_count));
        } else if (k == "ParallelAll") {
            attr("max_failures", std::to_string(n.max_failures));
        } else if (k == "Repeat") {
            attr("num_cycles", std::to_string(n.count));
        } else if (k == "RetryUntilSuccessful") {
            attr("num_attempts", std::to_string(n.count));
        } else if (k == "Timeout" || k == "Sleep") {
            duration("msec");
        } else if (k == "Delay") {
            duration("delay_msec");
        } else if (k == "RunOnce") {
            attr("then_skip", n.then_skip ? "true" : "false");
        } else if (k == "SkipUnlessUpdated" || k == "WaitValueUpdate") {
            attr("entry", "{" + n.key + "}");
        } else if (k == "SetBlackboard") {
            std::string v;
            if (literal_text(n.value, v)) attr("value", v);
            else not_exported(t, n.value.line, k + " " + n.name + " value (a list or map has no attribute form)");
            attr("output_key", n.key);
        } else if (starts_with(k, "Switch") && n.builtin) {
            attr("variable", "{" + n.key + "}");
            for (std::size_t i = 0; i < n.cases.size(); ++i) {
                std::string v;
                if (literal_text(n.cases[i], v)) attr(("case_" + std::to_string(i + 1)).c_str(), v);
                else not_exported(t, n.cases[i].line, k + " " + n.name + " case_" + std::to_string(i + 1));
            }
        }
        for (const auto& [port, v] : n.ports) {
            std::string s;
            if (literal_text(v, s)) attr(port.c_str(), s);
            else not_exported(t, v.line, n.kind + " " + n.name + " " + port + " (a list or map has no attribute form)");
        }
        for (const auto& c : n.children) e->InsertEndChild(element(doc, c, t));
        return e;
    }

    void not_exported(const TreeSpec& t, int line, const std::string& what) {
        rep_.dropped.push_back({t.path, line, what});
    }

    // The ports of the BT algorithms used and the SubTrees' interfaces, for Groot
    void models(XMLDocument& doc, XMLElement* root) {
        XMLElement* m = doc.NewElement("TreeNodesModel");
        for (const auto& kind : leaves_) {
            const auto it = cat_.find(kind);
            if (it == cat_.end()) {
                rep_.warnings.push_back(
                    {"", 0, "no manifest lists a BT algorithm '" + kind + "'; TreeNodesModel leaves it out"});
                continue;
            }
            XMLElement* e = doc.NewElement(it->second.bt_kind == "condition" ? "Condition" : "Action");
            e->SetAttribute("ID", kind.c_str());
            for (const auto& p : it->second.ports) {
                XMLElement* pe = doc.NewElement(p.dir == PortDir::in    ? "input_port"
                                                : p.dir == PortDir::out ? "output_port"
                                                                        : "inout_port");
                pe->SetAttribute("name", p.name.c_str());
                pe->SetAttribute("type", p.type.c_str());
                e->InsertEndChild(pe);
            }
            m->InsertEndChild(e);
        }
        for (std::size_t i = 1; i < trees_.size(); ++i) {
            const auto* t = trees_[i];
            XMLElement* e = doc.NewElement("SubTree");
            e->SetAttribute("ID", id_of(t->path).c_str());
            for (const auto* ports : {&t->inputs, &t->outputs})
                for (const auto& p : *ports) {
                    XMLElement* pe = doc.NewElement(ports == &t->inputs ? "input_port" : "output_port");
                    pe->SetAttribute("name", p.name.c_str());
                    pe->SetAttribute("type", p.type.c_str());
                    e->InsertEndChild(pe);
                }
            m->InsertEndChild(e);
        }
        if (m->FirstChild()) root->InsertEndChild(m);
        else doc.DeleteNode(m);
    }
};

void note_json(std::string& o, const std::vector<Note>& v) {
    o += "[";
    for (std::size_t i = 0; i < v.size(); ++i)
        o += std::string(i ? "," : "") + "{\"file\":" + json_string(v[i].file) +
             ",\"line\":" + std::to_string(v[i].line) + ",\"message\":" + json_string(v[i].message) + "}";
    o += "]";
}

}  // namespace

std::string type_id_of_cpp(const std::string& raw) {
    std::string c;
    for (char ch : raw)
        if (!std::isspace(static_cast<unsigned char>(ch))) c += ch;
    if (c.empty()) return {};
    if (c.find('/') != std::string::npos) return c;  // a type ID already (fw bt export writes them)
    static const std::vector<std::pair<std::string, std::string>> plain = {
        {"double", "fw/float64"},     {"float", "fw/float32"},      {"int", "fw/int32"},
        {"int32_t", "fw/int32"},      {"std::int32_t", "fw/int32"}, {"int64_t", "fw/int64"},
        {"std::int64_t", "fw/int64"}, {"long", "fw/int64"},         {"bool", "fw/bool"},
        {"std::string", "fw/string"}};
    for (const auto& [k, v] : plain)
        if (c == k) return v;
    if (starts_with(c, "std::__cxx11::basic_string<char") || starts_with(c, "std::basic_string<char"))
        return "fw/string";
    static const std::regex msg("([A-Za-z][A-Za-z0-9_]*)::msg::([A-Za-z][A-Za-z0-9]*)(_<std::allocator<void>>)?");
    std::smatch m;
    if (std::regex_match(c, m, msg)) return m[1].str() + "/msg/" + m[2].str();
    return {};
}

Catalog catalog_from_manifests(const std::vector<std::string>& manifests) {
    Catalog c;
    for (const auto& json : manifests) {
        YAML::Node m;
        try {
            m = YAML::Load(json);
        } catch (const YAML::Exception&) { continue; }
        if (!m.IsMap() || !m["blocks"] || !m["blocks"].IsSequence()) continue;
        for (const auto& b : m["blocks"]) {
            if (!b["bt_kind"] || b["bt_kind"].Scalar() == "none" || !b["name"]) continue;
            Leaf l;
            l.bt_kind = b["bt_kind"].Scalar();
            if (b["inputs"])
                for (const auto& p : b["inputs"])
                    l.ports.push_back({p["name"].Scalar(), p["type"] ? p["type"].Scalar() : "",
                                       p["inout"] && p["inout"].as<bool>(false) ? PortDir::inout : PortDir::in});
            if (b["outputs"])
                for (const auto& p : b["outputs"])
                    l.ports.push_back({p["name"].Scalar(), p["type"] ? p["type"].Scalar() : "", PortDir::out});
            c.emplace(b["name"].Scalar(), std::move(l));
        }
    }
    return c;
}

ImportResult import_xml(const std::string& xml_file, const std::string& dir, const Catalog& catalog) {
    std::string d = dir;
    while (!d.empty() && d.back() == '/') d.pop_back();
    if (d == ".") d.clear();
    return Importer(catalog, d).run(xml_file);
}

std::vector<std::string> write_import(ImportResult& r, const std::string& graphs_dir, bool force) {
    std::vector<std::string> written;
    if (!r.report.errors.empty()) return written;
    std::error_code ec;
    if (!force) {
        std::vector<std::string> exist;
        for (const auto& [path, text] : r.files)
            if (fs::exists(fs::path(graphs_dir) / path, ec)) exist.push_back(path);
        if (!exist.empty()) {
            r.report.exist = exist;  // for whoever asks before forcing it: not to be read back from the error's words
            r.report.errors.push_back(
                {"", 0,
                 "these tree files exist: " + joined(exist, ", ") + "; nothing was written (--force overwrites them)"});
            return written;
        }
    }
    for (const auto& [path, text] : r.files) {
        const fs::path f = fs::path(graphs_dir) / path;
        fs::create_directories(f.parent_path(), ec);
        std::ofstream o(f, std::ios::binary | std::ios::trunc);
        o << text;
        if (!o.flush()) {
            r.report.errors.push_back({path, 0, "cannot write " + f.string()});
            continue;
        }
        written.push_back(path);
    }
    return written;
}

ExportResult export_tree(const std::string& graphs_dir, const std::string& tree, const Catalog& catalog) {
    return Exporter(graphs_dir, catalog).run(tree);
}

std::string report_json(const Report& r, const std::vector<std::string>& written, const std::string* xml) {
    std::string o = "{\"fw_bt\":1,\"ok\":";
    o += r.errors.empty() ? "true" : "false";
    o += ",\"errors\":";
    note_json(o, r.errors);
    o += ",\"warnings\":";
    note_json(o, r.warnings);
    o += ",\"dropped\":";
    note_json(o, r.dropped);
    o += ",\"written\":[";
    for (std::size_t i = 0; i < written.size(); ++i) o += (i ? "," : "") + json_string(written[i]);
    o += "],\"scaffold\":[";
    for (std::size_t i = 0; i < r.scaffold.size(); ++i) o += (i ? "," : "") + json_string(r.scaffold[i]);
    o += "],\"candidates\":[";
    for (std::size_t i = 0; i < r.candidates.size(); ++i) {
        o += std::string(i ? "," : "") + "{\"tree\":" + json_string(r.candidates[i].first) + ",\"keys\":[";
        for (std::size_t j = 0; j < r.candidates[i].second.size(); ++j)
            o += (j ? "," : "") + json_string(r.candidates[i].second[j]);
        o += "]}";
    }
    o += "],\"exist\":[";
    for (std::size_t i = 0; i < r.exist.size(); ++i) o += (i ? "," : "") + json_string(r.exist[i]);
    o += "]";
    if (xml) o += ",\"xml\":" + json_string(*xml);
    return o + "}";
}

}  // namespace fw::btxml
