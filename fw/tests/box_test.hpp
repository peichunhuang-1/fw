#pragma once

// What the tests of a running box share: waiting for something to come true, the box's log, a folder of the test's own.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "fw/container.hpp"
#include "fw/priority.hpp"

namespace fwtest {

// Whether f came true, asked every 2 ms. The limit is only how long a failure takes: long enough for a loaded machine.
template <class F>
bool wait_until(F&& f, std::chrono::milliseconds limit = std::chrono::seconds(10)) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!f()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

// Whether this process may use real-time scheduling (docker/test.sh says how it is let)
inline bool realtime_permitted() {
    std::string why = "Linux only";
#if defined(__linux__)
    fw::BoxPriority p;
    p.realtime = 10;
    std::thread([&] { why = fw::apply_priority(p); }).join();
#endif
    return why.empty();
}

// What a box logs, kept: Options::log = logs.sink()
struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;

    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& line) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(line);
        };
    }
    // The lines with this text in them
    int count(const std::string& part) {
        std::lock_guard<std::mutex> lk(mu);
        return static_cast<int>(std::count_if(lines.begin(), lines.end(),
                                              [&](const std::string& l) { return l.find(part) != std::string::npos; }));
    }
    bool contains(const std::string& part) { return count(part) > 0; }
    // As contains; what was logged instead is printed: for CHECK(logs.has(...))
    bool has(const std::string& part) {
        if (contains(part)) return true;
        std::lock_guard<std::mutex> lk(mu);
        std::printf("    missing log: %s\n", part.c_str());
        for (const auto& l : lines) std::printf("       have: %s\n", l.c_str());
        return false;
    }
};

// An empty folder of this process's own, removed with it
struct TempFolder {
    std::filesystem::path root;

    explicit TempFolder(const std::string& name)
        : root(std::filesystem::temp_directory_path() / ("fw_" + name + "_" + std::to_string(::getpid()))) {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    ~TempFolder() { std::filesystem::remove_all(root); }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    std::string path(const std::string& rel) const { return (root / rel).string(); }
    // In place: open, write, close. Its folder is made when there is none.
    void write(const std::string& rel, const std::string& text) const {
        std::filesystem::create_directories((root / rel).parent_path());
        std::ofstream(root / rel, std::ios::binary) << text;
    }
    std::string read(const std::string& rel) const {
        std::ifstream f(root / rel, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), {}};
    }
};

}  // namespace fwtest
