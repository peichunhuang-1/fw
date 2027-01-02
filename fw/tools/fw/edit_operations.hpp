// The operations of fw graph edit and fw tree edit: a name, what it takes, and the text it makes of a text. From here
// come their arguments on the command line and in JSON, the checks of them, and the list the help prints.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../src/json.hpp"
#include "yaml_text.hpp"

namespace fw_cli {

using fw::internal::Json;
using yaml_text::EditError;

// What an operation takes. In JSON: text a string, number a whole number, flag true or false, list an array of
// strings, map an object of strings, edges an array of {"from", "to"}. On the command line all are written as text:
// list a,b,c; map a=x,b=y; edges a.out->b.in,...
struct Parameter {
    enum class Kind { text, number, flag, list, map, edges };
    const char* name;
    Kind kind;
    bool required;
    const char* about;
};
// An operation's arguments, whose names and kinds run_operations has checked
class Arguments {
public:
    explicit Arguments(const Json& j) : j_(j) {}
    bool given(const char* name) const { return fw::internal::has(j_, name); }  // null too
    bool null(const char* name) const { return given(name) && fw::internal::member(j_, name).is_null(); }
    std::optional<std::string> text(const char* name) const {
        const Json& v = fw::internal::member(j_, name);
        if (v.is_string()) return v.get<std::string>();
        if (v.is_number_integer()) return std::to_string(v.get<std::int64_t>());
        return std::nullopt;
    }
    std::string need(const char* name) const { return text(name).value_or(""); }
    bool flag(const char* name, bool def) const { return fw::internal::bool_or(j_, name, def); }
    std::vector<std::string> list(const char* name) const { return fw::internal::strings_of(j_, name); }
    std::vector<std::pair<std::string, std::string>> map(const char* name) const {
        std::vector<std::pair<std::string, std::string>> out;
        const Json& v = fw::internal::member(j_, name);
        if (v.is_object())
            for (const auto& [k, x] : v.items())
                if (x.is_string()) out.emplace_back(k, x.get<std::string>());
        return out;
    }
    std::vector<std::pair<std::string, std::string>> edges(const char* name) const {
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& e : fw::internal::list_of(j_, name))
            out.emplace_back(fw::internal::str_or(e, "from"), fw::internal::str_or(e, "to"));
        return out;
    }

private:
    const Json& j_;
};

struct Operation {
    const char* name;
    std::vector<Parameter> parameters;
    const char* about;
    std::function<std::string(const std::string& text, const Arguments& a)> run;
};

const Operation* find_operation(const std::vector<Operation>& all, const std::string& name);

// ops: [{"op": "connect", "from": ..., "to": ...}, ...], each in turn on what the one before left. The text as it is
// then, or an EditError and nothing of it
std::string run_operations(const std::vector<Operation>& all, std::string text, const Json& ops);

// "<name>=<value>" of the command line, into the JSON of the operation; an empty value is null. An EditError when op
// has no such parameter, or the value is not of its kind
void read_argument(const Operation& op, const std::string& argument, Json& out);

// The operations and what each takes, as the help shows them; json: the same for a program
std::string operation_list(const std::vector<Operation>& all, bool json);

// ---- fw graph edit and fw tree edit, as commands ----

int edit_failed(const std::string& command, const std::string& why);  // said on stderr: 1
// Writes a file that is not there yet, in a folder that is made for it when it has to be
int new_file(const std::string& command, const std::string& file, const std::string& text);
// What the editor reads: {"text": ...} or {"error": ...}, and 0 in both cases. Anything else is a bug
int edit_answer(const Json& j);
std::string all_of_stdin();

// fw <what> edit <file>: one operation with its arguments (args), several from a file (ops_file; -: stdin), or the
// text and the operations on stdin (json), where no file is read or written
int edit_file(const std::string& what, const std::string& file, const std::vector<std::string>& args,
              const std::string& ops_file, bool json, const std::vector<Operation>& operations,
              const std::function<std::string(const std::string& text, const Json& ops)>& edit);

}  // namespace fw_cli
