// Changes to a YAML file that leave the rest of it as its author wrote it. The syntax tree only finds the place; the
// change is made to those bytes of the text, because printing the tree again would touch every line that is aligned by
// hand, and lose its comments. What an item owns of the text, and what becomes of its comments when it is taken out or
// written somewhere else, is said here and nowhere else. The rules:
//   1. An item owns its own text, the comment after it on its last line (in { }, after its comma; of a block scalar,
//      after its | or >), and the comment lines right above it: no blank line between, indented at least as far as it.
//      A comment with a blank line under it is about more than one item, and no item owns it. Nor does an item of a
//      graph file's list (an edge, a tap) own what is above it: such a line often heads several. A tree file's are
//      nodes.
//   2. Taking an item out takes what it owns and nothing else; every other line stays as it is.
//   3. A line with a comment is never joined to the next: the comment would swallow the rest, and the file would no
//      longer read as it did.
//   4. Written somewhere else, an item keeps what it owns: on its lines among lines; inside { }, on lines of their own.
//   5. Without a comment nothing of this shows: a { } is written again from its items and a moved item fits on one
//      line.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fw_cli::yaml_text {

// What is wrong with an edit, as it is said to the user
struct EditError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Node;
struct Pair;
// A node and its place in the text, in bytes: [start, end). An anchor or a tag is not in it.
struct Node {
    enum class Kind { scalar, map, seq, alias };
    Kind kind = Kind::scalar;
    bool flow = false;   // a map or a list written in { } or [ ]
    bool plain = false;  // a scalar without quotes, not a block one
    bool block = false;  // a | or > scalar
    std::size_t start = 0, end = 0;
    std::string value;        // a scalar's
    std::vector<Pair> pairs;  // a map's
    std::vector<Node> items;  // a list's

    bool scalar() const { return kind == Kind::scalar; }
    bool map() const { return kind == Kind::map; }
    bool seq() const { return kind == Kind::seq; }
    bool null() const;  // a plain scalar that reads as null, or nothing at all
    bool is_true() const;
    bool string() const;                          // a scalar that reads as text: not a number, a truth value or null
    bool written() const { return end > start; }  // false: the value of "key:" alone
    std::size_t size() const { return map() ? pairs.size() : items.size(); }
};
struct Pair {
    Node key, value;
    const std::string& name() const { return key.value; }
};

// The pair of this name; null when m is not a map (or is null), or has none
const Pair* pair_of(const Node* m, std::string_view key);
const Node* value_of(const Node* m, std::string_view key);
inline const Node* value_of(const Pair* p) { return p ? &p->value : nullptr; }
bool is_empty(const Node* v);                             // no value, null, {} or []
std::optional<std::string> scalar_string(const Node* v);  // a scalar's text; none when it is null or no scalar

struct Splice {
    std::size_t start, end;
    std::string text;
};
using Splices = std::vector<Splice>;
std::string spliced(const std::string& text, Splices splices);

enum class File { graph, tree };

// A text, its syntax tree and where its comments are. Moved never: the pointers into root are what the edits work with
class Doc {
public:
    explicit Doc(std::string text, File file = File::graph);  // EditError when it is not YAML, or its top is not a map
    Doc(const Doc&) = delete;
    Doc& operator=(const Doc&) = delete;

    const std::string text;
    const Node* root() const { return root_ ? &*root_ : nullptr; }  // null: there is nothing in the text
    bool has_comment(std::size_t start, std::size_t end) const;
    std::vector<std::string> comments_in(std::size_t start, std::size_t end) const;  // each as written ("# ...")

    std::size_t line_start(std::size_t at) const;
    std::size_t next_line(std::size_t at) const;
    std::size_t column(const Node& n) const { return n.start - line_start(n.start); }
    std::size_t colon_after(const Node& key) const;
    // Where the node's own text ends: a collection's range in lines also takes in the comments after it
    std::size_t content_end(const Node& n) const;
    std::size_t content_end(const Pair& p) const { return content_end(p.value); }

    std::size_t source_start(const Node& scalar) const;  // where its text starts: a block scalar's under its | or >
    // Another value written over a node. The comment after a block scalar's | or > stays, after the value
    Splice over(const Node& n, const std::string& value) const;

    // What an item owns (rule 1)
    struct Span {
        std::size_t start = 0, end = 0;          // its own text
        std::size_t cut_start = 0, cut_end = 0;  // all it owns, and its comma in { }: what taking it out removes
        std::vector<std::string> above;          // the comment lines above it, each as written ("# ...")
        std::string trailing;                    // the comment after it on its last line ("# ..."), or ""
        bool commented = false;
    };
    Span span(const Node& coll, std::size_t item) const;

    // The items `drop` chooses, taken out of the collection under `key` (null at the top): when nothing stays, the
    // collection says so with {} or []
    Splices cut(const Node& coll, const Node* key, const std::function<bool(std::size_t)>& drop) const;
    Splices cut(const Node& map, const Node* key, const Pair& item) const;

    // `line` put in the map or the list at `path`, whose maps may not exist yet; for a list it starts with "- "
    Splices place(const std::vector<std::string>& path, const std::string& line) const;
    Splices insert_into(const Node& coll, const std::vector<std::string>& path, const std::string& line) const;
    Splice insert_line(std::size_t after, const std::string& line) const;  // a whole line, under the one `after` is on
    const char* eol() const { return eol_; }

    // A map's entry as `place` takes it where it goes: inside `into` (the { } on the way there), or among lines
    std::string moved_entry(const Node& map, std::size_t item, const Node* into) const;
    // A map's entry as one of a map in lines: "<name>: <value in { }>", the lines of its own with its comments
    std::string flow_entry(const Node& map, std::size_t item) const;
    // Anything on the way to `path` written between { } means that what goes there goes inside it
    const Node* flow_on_the_way(const std::vector<std::string>& path) const;

private:
    std::optional<Node> root_;
    std::vector<std::size_t> comments_;
    File file_;
    const char* eol_ = "\n";

    std::size_t comment_above(std::size_t at, bool listed) const;
    std::string header_comment(const Node& n) const;  // the one after a block scalar's | or >, or ""
    Splices append_to(const Node& coll, const std::string& item) const;
    Splice fill(const Node& parent, const Pair& pair, const std::vector<std::string>& path,
                const std::string& line) const;
    std::string nested_lines(const std::vector<std::string>& path, const std::string& line, std::size_t column) const;
    std::string flow_text(const Node& n, std::size_t from, std::size_t indent) const;
    // [start, end) on one line, where n is what may have texts over several in it: each of those in quotes, with \n
    std::string on_one_line(const Node& n, std::size_t start, std::size_t end) const;
    std::string flow_scalar(const Node& n, bool requote) const;
};

// Written so that YAML reads it back as the same text, in a list on lines of its own or between [ ]
std::string scalar_text(const std::string& s, bool in_flow);
// The same, with quotes wherever a value without them could be misread: 'true' and '1.0' are text here
std::string plain_or_quoted(const std::string& s, bool in_flow);
std::string quoted(const std::string& s);  // as a JSON string
// A value as a person typed it, for a place in { }: as it is when YAML reads it as itself there (text, a number, true,
// null), else in quotes: {goal} would be a map, "{goal}" is a text
std::string value_text(const std::string& typed);

// The lines of s that are not the first, moved to `column`, keeping how far in each is from the others
std::string reindented(const std::string& s, std::size_t column);

// How a file is written apart from its text: a byte order mark, and lines that all end as on Windows. An edit is made
// on the text without them, and they are put back
class Form {
public:
    explicit Form(std::string& text);  // takes them off
    std::string back(const std::string& text) const;

private:
    bool mark_ = false, windows_ = false;
};

}  // namespace fw_cli::yaml_text
