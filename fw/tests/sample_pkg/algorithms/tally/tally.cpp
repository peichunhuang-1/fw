// A block with a shared resource, for the editor's tests
#include "fw/fw.hpp"

namespace sample {
struct Counts {
    int total = 0;
};
}  // namespace sample
FW_REGISTER_TYPE(sample::Counts, "sample/Counts")

namespace {
void tally(const int& x, fw::Write<sample::Counts> counts) { counts->total += x; }
}  // namespace

FW_REGISTER_ALGORITHM(tally, INPUTS(("x", int, trigger)), RESOURCES(("counts", sample::Counts, write)));
