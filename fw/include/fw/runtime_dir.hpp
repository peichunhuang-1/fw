#pragma once

// Separation between a read-only installed package directory (e.g. /opt/ros/<distro>/share/<pkg>) and its
// writable runtime directory (FW_RUNTIME_DIR, default ${XDG_DATA_HOME:-$HOME/.local/share}/fw/<pkg>).
//
// In development workspaces (writable folder without an installed fw_manifest.json), the runtime directory equals
// the project root so all existing workspace behavior stays unchanged.

#include <string>

namespace fw {

// Read <name> from <root>/package.xml, falling back to the folder's basename.
std::string package_name_from_root(const std::string& root);

// True when `root` looks like a read-only installed package share directory (has fw_manifest.json without
// CMakeLists.txt, or is not writable by the current user).
bool is_installed_package_root(const std::string& root);

// Default writable runtime directory for an installed package: ${XDG_DATA_HOME:-$HOME/.local/share}/fw/<pkg>.
std::string default_runtime_dir_for(const std::string& package_name);

// Resolve the effective writable runtime directory:
//   1. explicit_override (from --runtime-dir or launch arg runtime_dir:=)
//   2. FW_RUNTIME_DIR environment variable
//   3. default_runtime_dir_for(pkg) when is_installed_package_root(package_root)
//   4. package_root itself (development workspace mode)
std::string resolve_runtime_dir(const std::string& package_root, const std::string& explicit_override = {});

// Create `dir` if missing and verify write permission; returns false with an actionable error message otherwise.
bool ensure_writable_runtime_dir(const std::string& dir, std::string& error);

// Copy-on-write seed: if `runtime_root != package_root` and `<runtime_root>/<subdir>/<rel>` does not exist yet
// while `<package_root>/<subdir>/<rel>` exists, copy the read-only default into `<runtime_root>/<subdir>/<rel>`.
bool seed_runtime_file(const std::string& package_root, const std::string& runtime_root,
                       const std::string& subdir, const std::string& rel_path, std::string& error);

// Where a URI written inside a sub-graph instance resolves (plan 2026-12-07 §1.3 A, §6.1). Empty: the graph's own.
struct UriScope {
    // The instance, outermost first joined by '/' ("slam_left", "nav/left_ctrl"): out://, state:// and data:// of
    // a sub-graph are the instance's own, under <prefix>/<instance>/
    std::string instance;
    // An installed sub-graph's package (share/<package>), when it is not the placing project: config:// is read
    // there only; data:// and a plugin's files are read from the runtime directory first, then there
    std::string package_root;
    bool operator==(const UriScope& o) const { return instance == o.instance && package_root == o.package_root; }
    bool operator<(const UriScope& o) const {
        return instance != o.instance ? instance < o.instance : package_root < o.package_root;
    }
};

// Whether a URI prefix is an instance's own inside a sub-graph (out, state, data)
bool uri_prefix_per_instance(const std::string& prefix);

// Resolve a URI path (`config://`, `out://`, `state://`, `data://`, `bags://`, ...) against package_root (RO)
// and runtime_root (RW). Never modifies the filesystem (safe for read-only `fw check`). With a scope (a URI written
// in a sub-graph): out/state/data are under <prefix>/<instance>/ (a data:// read falls back to the shared
// <prefix>/<rel>, then to the installed package's); an installed package's config:// is its own, read-only, and its
// other files are read from runtime_root first, then from the package.
std::string resolve_uri_path(const std::string& package_root, const std::string& runtime_root,
                             const std::string& prefix, const std::string& rel_path, bool for_write,
                             const UriScope& scope = {});

// A data:// file or folder (rel without the prefix) a resource of a sub-graph instance opens: <rw>/data/<instance>/<rel>.
// Before its first use it is seeded by a copy of the shared default: <rw>/data/<rel>, else the installed package's
// data/<rel>, else <project_root>/data/<rel>. Returns the path; error set when the copy fails.
std::string seed_instance_data(const std::string& project_root, const std::string& runtime_root, const std::string& rel,
                               const UriScope& scope, std::string& error);

}  // namespace fw
