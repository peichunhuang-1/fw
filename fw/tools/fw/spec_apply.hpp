// The parts of fw spec apply: spec_apply.cpp decides what kind of edit a changed spec is and runs the command,
// spec_apply_block.cpp rewrites a block's registration and class, spec_apply_struct.cpp a struct, a .msg, an enum, a
// service or a file validator. Both rewrite only what changed and add their edits to the plan.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "spec.hpp"

namespace fw_cli {

bool is_class_block(const SpecView& v);
inline bool type_same(const ViewType& a, const ViewType& b) { return a.id == b.id && a.cpp == b.cpp; }
// The name after the renames
std::string map_rename(const std::string& name, const std::map<std::string, std::string>& renamed_to);

// Refuses a spec that leaves out handlers and would lose by it what the file has: an input that the file declares in
// its handler's clause, or a handler that fw would write itself. The problem gives the handlers that say what the file
// has
void refuse_left_out(const Shown& old_shown, const SpecView& new_view, EditPlan& plan);
void plan_block_edits(const std::string& root, const Shown& old_shown, const std::string& raw, const SpecView& new_view,
                      const std::map<std::string, std::string>& unsaved, EditPlan& plan);
void plan_struct_edits(const std::string& root, const Shown& old_shown, const std::string& raw,
                       const SpecView& new_view, const std::map<std::string, std::string>& unsaved, EditPlan& plan);
// A FW_PARAMS field has two defaults, its member initializer and DEFAULT(...): refuses changing one when the two
// disagreed before
void check_params_dual_defaults(const Shown& old_shown, const std::string& file_text, const SpecView& new_view,
                                const std::vector<RenamePair>& renames, EditPlan& plan);

// The project's own types: their C++ names, headers and libraries
void know_own_types(const std::string& root, const std::map<std::string, std::string>& unsaved, ScaffoldTypes& types);
// The wanted #include lines the file (its path in the project, its text) does not have, after the last one before
// limit; never one of itself
void add_missing_includes(const std::string& rel, const std::string& raw, std::size_t limit,
                          const std::vector<std::string>& wanted, std::vector<RawEdit>& edits);
// CMakeLists.txt and package.xml, as the change needs them
void add_build_edits(const BuildNeeds& needs, const std::vector<BuildFileChange>& changes, EditPlan& plan);

}  // namespace fw_cli
