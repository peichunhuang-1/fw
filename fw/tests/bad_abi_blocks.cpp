// A block library whose descriptor carries another ABI: fw manifest must fail (F4)

#include "fw/fw.hpp"

namespace {
void bad(const int& x, int& y) { y = x; }

fw::BlockDescriptor with_other_abi(fw::BlockDescriptor d) {
    d.abi = fw::AbiTag{fw::kAbiVersion, fw::kAbiTag.arch, "gcc99"};
    return d;
}
}  // namespace

FW_DETAIL_REGISTER(with_other_abi(::fw::detail::build_function<&bad>("bad" FW_DETAIL_CLAUSES(INPUTS(("x", int, trigger)), OUTPUTS(("y", int))))))
