#include "fw/param_file.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <yaml-cpp/yaml.h>

#include "text.hpp"

namespace fw {

namespace internal {
ParamNode param_node(const YAML::Node& y) {
    ParamNode n;
    n.line = y.Mark().line + 1;
    n.column = y.Mark().column + 1;
    switch (y.Type()) {
        case YAML::NodeType::Scalar:
            n.kind = ParamNode::Kind::scalar;
            n.scalar = y.Scalar();
            n.quoted = y.Tag() == "!";  // yaml-cpp tags a quoted scalar "!", a plain one "?"
            break;
        case YAML::NodeType::Sequence:
            n.kind = ParamNode::Kind::sequence;
            for (const auto& x : y) n.items.push_back(param_node(x));
            break;
        case YAML::NodeType::Map:
            n.kind = ParamNode::Kind::map;
            for (const auto& kv : y) {
                n.keys.push_back({kv.first.Scalar(), kv.first.Mark().line + 1, kv.first.Mark().column + 1});
                n.items.push_back(param_node(kv.second));
            }
            break;
        default: n.kind = ParamNode::Kind::null;
    }
    return n;
}
}  // namespace internal

namespace {

void canonical(const ParamNode& n, std::string& out) {
    switch (n.kind) {
        case ParamNode::Kind::null: out += "~"; break;
        case ParamNode::Kind::scalar:
            out += '"';
            for (char c : n.scalar) out += (c == '"' || c == '\\') ? std::string("\\") + c : std::string(1, c);
            out += '"';
            break;
        case ParamNode::Kind::sequence:
            out += '[';
            for (std::size_t i = 0; i < n.items.size(); ++i) {
                if (i) out += ',';
                canonical(n.items[i], out);
            }
            out += ']';
            break;
        case ParamNode::Kind::map:
            out += '{';
            for (std::size_t i = 0; i < n.items.size(); ++i) {
                if (i) out += ',';
                ParamNode k;
                k.kind = ParamNode::Kind::scalar;
                k.scalar = n.keys[i].name;
                canonical(k, out);
                out += ':';
                canonical(n.items[i], out);
            }
            out += '}';
            break;
    }
}

}  // namespace

ParamNode parse_param_yaml(const std::string& text, const std::string& file) {
    YAML::Node y;
    try {
        y = YAML::Load(text);
    } catch (const YAML::Exception& e) {
        throw std::runtime_error(file + ":" + std::to_string(e.mark.line + 1) + ":" +
                                 std::to_string(e.mark.column + 1) + ": " + e.msg);
    }
    ParamNode n = internal::param_node(y);
    if (n.kind == ParamNode::Kind::null) n.line = n.column = 0;
    return n;
}

ParamNode load_param_file(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error(path + ": cannot be read");
    std::ostringstream ss;
    ss << f.rdbuf();
    return parse_param_yaml(ss.str(), path);
}

const ParamNode* param_pointer(const ParamNode& root, std::string_view pointer, std::string& error) {
    const ParamNode* n = &root;
    std::string walked;
    std::size_t i = 0;
    if (pointer.empty()) return n;
    if (pointer[0] != '/') {
        error = "'#" + std::string(pointer) + "' is not a JSON Pointer (it starts with /)";
        return nullptr;
    }
    while (i < pointer.size()) {
        const std::size_t next = pointer.find('/', i + 1);
        std::string token(
            pointer.substr(i + 1, next == std::string_view::npos ? std::string_view::npos : next - i - 1));
        for (std::size_t p; (p = token.find("~1")) != std::string::npos;) token.replace(p, 2, "/");
        for (std::size_t p; (p = token.find("~0")) != std::string::npos;) token.replace(p, 2, "~");
        const ParamNode* child = nullptr;
        if (n->kind == ParamNode::Kind::map) {
            for (std::size_t k = 0; k < n->keys.size(); ++k)
                if (n->keys[k].name == token) child = &n->items[k];
        } else if (n->kind == ParamNode::Kind::sequence && !token.empty() &&
                   token.find_first_not_of("0123456789") == std::string::npos) {
            const std::size_t k = std::stoul(token);
            if (k < n->items.size()) child = &n->items[k];
        }
        if (!child) {
            error = "'" + token + "' not found" + (walked.empty() ? std::string() : " under '" + walked + "'");
            return nullptr;
        }
        walked += "/" + token;
        n = child;
        if (next == std::string_view::npos) break;
        i = next;
    }
    return n;
}

namespace {
// Text that reads as itself without quotes, alone and inside [ ] and { }. What this leaves out is never a number,
// true or null: in quotes it is the same value
bool plain_anywhere(const std::string& s) {
    if (s.empty() || s.front() == ' ' || s.back() == ' ') return false;
    if (s.front() == '-' && s.find_first_of("0123456789.") != 1) return false;  // "-", "- a", "---"
    if (s.compare(0, 3, "...") == 0 || s.compare(0, 3, internal::kByteOrderMark) == 0) return false;
    return std::none_of(s.begin(), s.end(), [](unsigned char c) {
        return c < 0x20 || std::string_view(",[]{}:?#&*!|>'\"%@`").find(static_cast<char>(c)) != std::string_view::npos;
    });
}
std::string flow_scalar(const std::string& s, bool quoted) {
    return quoted || !plain_anywhere(s) ? detail::quoted_text(s) : s;
}
}  // namespace

std::string param_flow(const ParamNode& n) {
    switch (n.kind) {
        case ParamNode::Kind::null: return "null";
        case ParamNode::Kind::scalar: return flow_scalar(n.scalar, n.quoted);
        case ParamNode::Kind::sequence: {
            std::string s = "[";
            for (std::size_t i = 0; i < n.items.size(); ++i) s += (i ? ", " : "") + param_flow(n.items[i]);
            return s + "]";
        }
        case ParamNode::Kind::map: {
            std::string s = "{";
            for (std::size_t i = 0; i < n.items.size(); ++i)
                s += (i ? ", " : "") + flow_scalar(n.keys[i].name, false) + ": " + param_flow(n.items[i]);
            return s + "}";
        }
    }
    return {};
}

std::string param_canonical(const ParamNode& n) {
    std::string out;
    canonical(n, out);
    return out;
}

}  // namespace fw
