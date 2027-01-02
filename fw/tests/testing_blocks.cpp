// A block library that uses the fake contexts of tests: load_library must refuse it

#include "fw/testing.hpp"

namespace {
void with_fakes(const int& x, int& y) { y = x + static_cast<int>(fw::testing::FakeContext("with_fakes").threads()); }
}  // namespace

FW_REGISTER_ALGORITHM(with_fakes, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
