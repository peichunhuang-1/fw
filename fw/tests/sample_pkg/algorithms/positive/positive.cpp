// A BT condition (§4.13), for the tree editor's tests: it only goes in a tree, never on a graph's palette
#include "fw/fw.hpp"

namespace {
fw::bt::Status positive(const int& x) { return x > 0 ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE; }
}  // namespace

FW_REGISTER_BT_CONDITION(positive, INPUTS(("x", int, latest)));
