// Loading block libraries and the ABI check (§5).

#include <cstring>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/loader.hpp"

namespace {
int last = 0;
void record(const int& x) { last = x; }
}  // namespace

FW_REGISTER_ALGORITHM(record, INPUTS(("x", int, trigger)));

TEST_CASE(load_plugin_and_run) {
    auto r = fw::load_library(FW_TEST_PLUGIN);
    CHECK(r.ok);
    CHECK(r.blocks == std::vector<std::string>{"plugin_negate"});

    fw::GraphSpec g;
    g.add("n", "plugin_negate").add("r", "record").connect("n.y", "r.x");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("n.x", fw::make_msg(5, fw::Time{}));
    CHECK(c.wait_quiescent(std::chrono::seconds(1)));
    CHECK(last == -5);
    CHECK(c.shutdown() == fw::Result::ok);
}

TEST_CASE(missing_library) {
    auto r = fw::load_library("/nonexistent/libnothing.so");
    CHECK(!r.ok && !r.errors.empty());
}

TEST_CASE(abi_mismatch_rejected) {
    fw::BlockDescriptor d;
    d.name = "from_other_toolchain";
    d.abi = fw::AbiTag{fw::kAbiVersion, fw::kAbiTag.arch, "gcc99"};
    CHECK(!fw::Registry::instance().add(d));
    CHECK(fw::Registry::instance().find("from_other_toolchain") == nullptr);
    bool reported = false;
    for (const auto& e : fw::Registry::instance().errors())
        reported |= e.find("'from_other_toolchain' rejected") != std::string::npos;
    CHECK(reported);
}

int main() { return fwtest::run_all(); }
