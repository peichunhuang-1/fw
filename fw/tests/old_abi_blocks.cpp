// A block library built against an older fw ABI (§5): it refers to that version's anchor, which this framework does
// not define, so loading it must fail at dlopen, before its registration (whose descriptor layout could differ) runs.
// Its own anchor reference stands in for the headers of fw ABI 7.

#include "fw/fw.hpp"

extern "C" const char fw_abi_v7;
namespace {
[[maybe_unused]] __attribute__((used)) const void* const old_anchor_ref = &fw_abi_v7;

void old(const int& x, int& y) { y = x; }
}  // namespace

FW_REGISTER_ALGORITHM(old, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
