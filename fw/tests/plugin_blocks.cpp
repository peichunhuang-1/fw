// A block library loaded at run time by test_loader.

#include "fw/fw.hpp"

namespace {
void plugin_negate(const int& x, int& y) { y = -x; }
}  // namespace

FW_REGISTER_ALGORITHM(plugin_negate, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
