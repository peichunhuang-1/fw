#include "fw/loader.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

#include "fw/data_file.hpp"
#include "fw/registry.hpp"

namespace fw {

namespace {
// The ABI version of the fw_abi_v<N> a dlopen error names as missing (fw/descriptor.hpp): the library was built
// against fw ABI N. Linux: "undefined symbol: fw_abi_v7"; macOS: "Symbol not found: _fw_abi_v7"
std::optional<std::string> anchor_version(const std::string& error) {
    static const std::string anchor = "fw_abi_v";
    for (auto at = error.find(anchor); at != std::string::npos; at = error.find(anchor, at + 1)) {
        auto end = at + anchor.size();
        while (end < error.size() && std::isdigit(static_cast<unsigned char>(error[end]))) ++end;
        if (end > at + anchor.size()) return error.substr(at + anchor.size(), end - at - anchor.size());
    }
    return std::nullopt;
}
}  // namespace

LibraryLoad load_library(const std::string& path) {
    LibraryLoad r;
    auto& reg = Registry::instance();
    const auto names_before = reg.names();
    const auto validators_before = data::file_validators();
    const auto errors_before = reg.errors().size();

    // Libraries stay loaded for the life of the process: descriptors point into them.
    void* const lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char* e = dlerror();
        const std::string what = e ? e : "unknown error";
        if (const auto v = anchor_version(what))
            r.errors.push_back("cannot load '" + path + "': built against fw ABI " + *v + ", the framework is ABI " +
                               std::to_string(kAbiVersion) + "; rebuild it with this framework version (" + what + ")");
        else r.errors.push_back("cannot load '" + path + "': " + what);
        return r;
    }
    // It brings libfw_testing (src/testing.cpp): built with a test's fake contexts
    if (dlsym(lib, "fw_testing_marker")) {
        r.errors.push_back("cannot load '" + path +
                           "': it links fw::testing, which is for tests only; take it (and fw/testing.hpp) out of the "
                           "blocks, and build the test with fw_add_test()");
        return r;
    }
    const auto added = [](const std::vector<std::string>& before, const std::vector<std::string>& now) {
        std::vector<std::string> out;
        for (const auto& n : now)
            if (std::find(before.begin(), before.end(), n) == before.end()) out.push_back(n);
        return out;
    };
    r.blocks = added(names_before, reg.names());
    r.validators = added(validators_before, data::file_validators());
    const auto errors = reg.errors();
    for (std::size_t i = errors_before; i < errors.size(); ++i) r.errors.push_back("'" + path + "': " + errors[i]);
    r.ok = r.errors.empty();
    return r;
}

}  // namespace fw
