#pragma once

// The built-in nodes of behavior trees (§4.13): their class and the parameters each takes (tree_file.cpp parses them,
// tree_check.cpp names them in its hints)

#include <string>
#include <vector>

#include "fw/tree_file.hpp"

namespace fw::internal {

// Built-in nodes (§4.13) and the parameters each takes
struct Builtin {
    const char* kind;
    TreeNodeClass cls;
    std::vector<std::string> params;
};

inline const std::vector<Builtin>& builtins() {
    static const std::vector<Builtin> table = {
        {"Sequence", TreeNodeClass::control, {}},
        {"AsyncSequence", TreeNodeClass::control, {}},
        {"SequenceWithMemory", TreeNodeClass::control, {}},
        {"ReactiveSequence", TreeNodeClass::control, {}},
        {"Fallback", TreeNodeClass::control, {}},
        {"AsyncFallback", TreeNodeClass::control, {}},
        {"ReactiveFallback", TreeNodeClass::control, {}},
        {"Parallel", TreeNodeClass::control, {"success_count", "failure_count"}},
        {"ParallelAll", TreeNodeClass::control, {"max_failures"}},
        {"IfThenElse", TreeNodeClass::control, {}},
        {"WhileDoElse", TreeNodeClass::control, {}},
        {"Switch2", TreeNodeClass::control, {"variable", "case_1", "case_2"}},
        {"Switch3", TreeNodeClass::control, {"variable", "case_1", "case_2", "case_3"}},
        {"Switch4", TreeNodeClass::control, {"variable", "case_1", "case_2", "case_3", "case_4"}},
        {"Switch5", TreeNodeClass::control, {"variable", "case_1", "case_2", "case_3", "case_4", "case_5"}},
        {"Switch6", TreeNodeClass::control, {"variable", "case_1", "case_2", "case_3", "case_4", "case_5", "case_6"}},
        {"Inverter", TreeNodeClass::decorator, {}},
        {"ForceSuccess", TreeNodeClass::decorator, {}},
        {"ForceFailure", TreeNodeClass::decorator, {}},
        {"Repeat", TreeNodeClass::decorator, {"num_cycles"}},
        {"RetryUntilSuccessful", TreeNodeClass::decorator, {"num_attempts"}},
        {"KeepRunningUntilFailure", TreeNodeClass::decorator, {}},
        {"Timeout", TreeNodeClass::decorator, {"duration"}},
        {"Delay", TreeNodeClass::decorator, {"delay"}},
        {"RunOnce", TreeNodeClass::decorator, {"then_skip"}},
        {"SkipUnlessUpdated", TreeNodeClass::decorator, {"entry"}},
        {"WaitValueUpdate", TreeNodeClass::decorator, {"entry"}},
        {"SubTree", TreeNodeClass::subtree, {}},
        {"AlwaysSuccess", TreeNodeClass::leaf, {}},
        {"AlwaysFailure", TreeNodeClass::leaf, {}},
        {"Sleep", TreeNodeClass::leaf, {"duration"}},
        {"SetBlackboard", TreeNodeClass::leaf, {"value", "output_key"}},
    };
    return table;
}

inline const Builtin* find_builtin(const std::string& kind) {
    for (const auto& b : builtins())
        if (kind == b.kind) return &b;
    return nullptr;
}

// How many children a built-in node takes; max -1: no limit
struct ChildLimits {
    int min = 0, max = 0;
};

inline ChildLimits child_limits(const Builtin& b) {
    const std::string k = b.kind;
    switch (b.cls) {
        case TreeNodeClass::decorator: return {1, 1};
        case TreeNodeClass::control:
            if (k == "IfThenElse" || k == "WhileDoElse") return {2, 3};
            if (k.rfind("Switch", 0) == 0) return {k[6] - '0' + 1, k[6] - '0' + 1};  // one per case, then the default
            return {1, -1};
        default: return {0, 0};
    }
}

// What a built-in node's parameter is (the same name means the same thing on every node, §4.13)
enum class ParamForm {
    count,     // an integer (num_cycles, num_attempts: -1 forever; success_count, failure_count, max_failures)
    duration,  // with a unit (500ms), or 0
    flag,      // true / false
    key,       // a key's name, no braces (entry, output_key)
    key_ref,   // "{key}" (Switch variable)
    value,     // a literal or "{key}" (SetBlackboard value)
    literal,   // a literal of the variable's type (Switch case_N)
};

struct ParamInfo {
    ParamForm form = ParamForm::literal;
    bool required = true;
    const char* def = "";  // the default when not required, as written in a tree file
};

inline ParamInfo param_info(const std::string& p) {
    if (p == "num_cycles" || p == "num_attempts") return {ParamForm::count, true, ""};
    if (p == "success_count") return {ParamForm::count, false, "-1"};
    if (p == "failure_count" || p == "max_failures") return {ParamForm::count, false, "1"};
    if (p == "duration" || p == "delay") return {ParamForm::duration, true, ""};
    if (p == "then_skip") return {ParamForm::flag, false, "true"};
    if (p == "entry" || p == "output_key") return {ParamForm::key, true, ""};
    if (p == "variable") return {ParamForm::key_ref, true, ""};
    if (p == "value") return {ParamForm::value, true, ""};
    return {ParamForm::literal, true, ""};  // case_N
}

inline const char* param_form_name(ParamForm f) {
    switch (f) {
        case ParamForm::count: return "count";
        case ParamForm::duration: return "duration";
        case ParamForm::flag: return "flag";
        case ParamForm::key: return "key";
        case ParamForm::key_ref: return "key_ref";
        case ParamForm::value: return "value";
        case ParamForm::literal: return "literal";
    }
    return "literal";
}

inline const char* node_class_name(TreeNodeClass c) {
    switch (c) {
        case TreeNodeClass::control: return "control";
        case TreeNodeClass::decorator: return "decorator";
        case TreeNodeClass::leaf: return "leaf";
        case TreeNodeClass::subtree: return "subtree";
    }
    return "leaf";
}

}  // namespace fw::internal
