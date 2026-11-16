#pragma once

// Minimal test helper. The framework has no test dependency yet; switch to ament_cmake_gtest
// once the build moves to the ROS environment.

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace fwtest {

inline int& failures() {
    static int n = 0;
    return n;
}

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}

struct Register {
    Register(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

// FW_TEST_ONLY=<case name> runs one case (debugging)
inline int run_all() {
    const char* only = std::getenv("FW_TEST_ONLY");
    for (const auto& c : cases()) {
        if (only && std::string(only) != c.name) continue;
        const int before = failures();
        c.fn();
        std::printf("%s %s\n", failures() == before ? "[ ok ]" : "[FAIL]", c.name);
    }
    std::printf("%d failure(s)\n", failures());
    return failures() == 0 ? 0 : 1;
}

// For binaries whose cases leave a box needing a restart (stop_timeout exceeded, §5): its threads cannot be joined
// and may still run handlers, so the process leaves without running static destructors, as fw_container does
[[noreturn]] inline void exit_leaving_threads(int code) {
    std::fflush(nullptr);
    std::_Exit(code);
}

}  // namespace fwtest

#define TEST_CASE(name)                                       \
    static void name();                                       \
    static ::fwtest::Register name##_reg(#name, &name);       \
    static void name()

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            ++::fwtest::failures();                                                  \
            std::printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);   \
        }                                                                            \
    } while (0)
