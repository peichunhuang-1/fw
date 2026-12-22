#pragma once

// Writing values back into a YAML file without touching anything else (fw params commit): comments, order, quoting and
// layout of every other line stay as the user wrote them.
//
//   - a scalar (any quoting) or a one-line flow list [1, 2] is replaced where it is
//   - a block list (one item per line) becomes a one-line flow list; comments inside it are gone (reported in notes)
//   - a key the file does not have (the field used its DEFAULT) is added as the last entry of its map, indented as
//     its siblings; missing maps on the way are added too
//
// The result is parsed again and must equal the old document with exactly these values set; otherwise nothing is
// returned (an error explains), so a file is never written wrong.

#include <string>
#include <vector>

namespace fw {

struct YamlEdit {
    std::string pointer;  // JSON Pointer into the document ("/left/kp")
    std::string value;    // the new value as YAML flow text ("612.5", "[1, 2]", "\"text\"")
};

// The edited text; throws std::runtime_error("<file>: ...") when an edit cannot be made or the result would differ
std::string edit_yaml(const std::string& text, const std::vector<YamlEdit>& edits, const std::string& file,
                      std::vector<std::string>* notes = nullptr);

}  // namespace fw
