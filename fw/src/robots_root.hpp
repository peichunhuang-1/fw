#pragma once

// Fixed robots root resolution (plan 2026-12-20):
//   Host fixed root:      ~/<host_assets_rel>/robots  (managed by fw_sim; read-only in fw)
//   Container mountpoint: <robots_root> (/robots)
// Single source of truth for graph_file.cpp, fw robots, and fw doctor.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "fw/sim_protocol.hpp"

namespace fw::internal {

struct RobotsRootInfo {
    std::filesystem::path dir;  // effective directory on this filesystem
    std::string status;         // "env", "mounted_ro", "mounted_rw", "mounted", "unmounted", "host_native"
    bool in_container = false;
    bool available = false;     // dir exists as a directory
};

inline bool running_in_container() {
    std::error_code ec;
    return std::filesystem::exists("/.dockerenv", ec) || std::filesystem::exists("/run/.containerenv", ec);
}

// Inspects Linux /proc/self/mountinfo for a mount at `target`:
// returns "mounted_ro", "mounted_rw", or "" if not a mountpoint (or mountinfo unavailable).
inline std::string mountinfo_status(const std::string& target) {
    std::ifstream in("/proc/self/mountinfo");
    if (!in) return {};
    std::string line;
    std::string found;
    while (std::getline(in, line)) {
        // Fields: 1:id 2:parent 3:major:minor 4:root 5:mount_point 6:mount_options ... - fs_type source super_options
        std::istringstream ss(line);
        std::string f1, f2, f3, f4, mp, opts;
        if (!(ss >> f1 >> f2 >> f3 >> f4 >> mp >> opts)) continue;
        if (mp != target) continue;
        bool ro = false;
        std::istringstream os(opts);
        for (std::string tok; std::getline(os, tok, ',');) {
            if (tok == "ro") ro = true;
        }
        found = ro ? "mounted_ro" : "mounted_rw";
    }
    return found;
}

inline std::string fixed_host_robots_display() {
    return std::string("~/") + sim_protocol::host_robots_rel;
}

inline std::string fixed_host_worlds_display() {
    return std::string("~/") + sim_protocol::host_worlds_rel;
}

inline std::string fixed_devcontainer_mount() {
    return std::string("source=${localEnv:HOME}/") + sim_protocol::host_robots_rel + ",target=" +
           sim_protocol::robots_root + ",type=bind,readonly";
}

inline std::string fixed_devcontainer_init_command() {
    const std::string r = std::string("${localEnv:HOME}/") + sim_protocol::host_robots_rel;
    const std::string w = std::string("${localEnv:HOME}/") + sim_protocol::host_worlds_rel;
    return "mkdir -p \"" + r + "\" \"" + w + "\" && chmod o+rx \"" + r + "\" \"" + w + "\"";
}

inline RobotsRootInfo resolve_robots_root() {
    namespace fs = std::filesystem;
    RobotsRootInfo out;
    out.in_container = running_in_container();
    std::error_code ec;
    const std::string target = sim_protocol::robots_root;

    if (const char* env = std::getenv("FW_ASSETS_DIR"); env && *env) {
        out.dir = fs::path(env) / "robots";
        out.status = "env";
        out.available = fs::is_directory(out.dir, ec);
        return out;
    }

    if (out.in_container) {
        out.dir = target;
        const std::string ms = mountinfo_status(target);
        if (!ms.empty()) {
            out.status = ms;
            out.available = fs::is_directory(out.dir, ec);
        } else if (fs::is_directory(out.dir, ec)) {
            out.status = "mounted";
            out.available = true;
        } else {
            out.status = "unmounted";
            out.available = false;
        }
        return out;
    }

    // Native host (outside container): use /robots if present, else $HOME/<host_assets_rel>/robots
    if (fs::is_directory(target, ec)) {
        out.dir = target;
        const std::string ms = mountinfo_status(target);
        out.status = ms.empty() ? "mounted" : ms;
        out.available = true;
        return out;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        out.dir = fs::path(home) / sim_protocol::host_robots_rel;
    } else {
        out.dir = target;
    }
    out.status = "host_native";
    out.available = fs::is_directory(out.dir, ec);
    return out;
}

}  // namespace fw::internal
