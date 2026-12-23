// Finds what fw spec apply changes in a C++ file: functions, classes, struct bodies, the arguments of a macro. It reads
// text, not C++: what it cannot place for certain it does not report. `blanked` is the file's text with its comments
// blanked (blank_comments), so an offset is the same in both.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "source_text.hpp"

namespace fw_cli {

struct MethodDecl {
    std::string name;
    std::size_t param_open = 0, param_close = 0;  // the parentheses
    int line = 0;
    std::vector<std::string> raw_params;
};
struct ClassScope {
    bool found = false;
    std::size_t open_brace = 0, close_brace = 0;
    std::size_t public_insert_at = 0;  // where a new public method goes
    bool needs_public_label = false;
    std::vector<MethodDecl> methods;
};

// The functions declared directly in [range_start, range_end): a class's body, or free functions
std::vector<MethodDecl> scan_methods_in_range(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                                              std::size_t range_start, std::size_t range_end,
                                              bool skip_top_namespaces = false);
// The class or struct of that name before limit
ClassScope find_class_scope(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                            const std::string& name, std::size_t limit);
// The braces of `struct <name> { ... }` in [from, to)
bool find_struct_body_in(const std::string& blanked, std::size_t from, std::size_t to, const std::string& name,
                         std::size_t& open_brace, std::size_t& close_brace);
// The closing brace of the innermost namespace around pos; npos in the global one
std::size_t find_enclosing_ns_close(const std::string& blanked, std::size_t pos);
// The arguments of the macro call in [macro_start, macro_end)
std::vector<SourceSpan> macro_arg_spans(const std::string& blanked, std::size_t macro_start, std::size_t macro_end);

}  // namespace fw_cli
