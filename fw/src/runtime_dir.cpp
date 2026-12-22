#include "fw/runtime_dir.hpp"

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fw {
namespace {
namespace fs = std::filesystem;
}  // namespace

std::string package_name_from_root(const std::string& root) {
    if (root.empty()) return {};
    std::ifstream in(fs::path(root) / "package.xml");
    if (in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string xml = ss.str();
        const auto b = xml.find("<name>"), e = xml.find("</name>");
        if (b != std::string::npos && e != std::string::npos && e > b) {
            std::string n = xml.substr(b + 6, e - b - 6);
            const auto s = n.find_first_not_of(" \t\r\n");
            if (s != std::string::npos) return n.substr(s, n.find_last_not_of(" \t\r\n") - s + 1);
        }
    }
    return fs::path(root).lexically_normal().filename().string();
}

bool is_installed_package_root(const std::string& root) {
    if (root.empty()) return false;
    std::error_code ec;
    const fs::path p(root);
    // An installed share/<pkg> directory contains fw_manifest.json (and no CMakeLists.txt)
    if (fs::is_regular_file(p / "fw_manifest.json", ec) && !fs::exists(p / "CMakeLists.txt", ec)) return true;
    // Or if the directory itself exists and is not writable by the current user
    if (fs::is_directory(p, ec) && ::access(p.c_str(), W_OK) != 0) return true;
    return false;
}

std::string default_runtime_dir_for(const std::string& package_name) {
    const std::string pkg = package_name.empty() ? "default" : package_name;
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
        return (fs::path(xdg) / "fw" / pkg).lexically_normal().string();
    if (const char* home = std::getenv("HOME"); home && *home)
        return (fs::path(home) / ".local" / "share" / "fw" / pkg).lexically_normal().string();
    return (fs::path("/tmp") / "fw" / pkg).lexically_normal().string();
}

std::string resolve_runtime_dir(const std::string& package_root, const std::string& explicit_override) {
    if (!explicit_override.empty()) return fs::absolute(fs::path(explicit_override)).lexically_normal().string();
    if (const char* env = std::getenv("FW_RUNTIME_DIR"); env && *env)
        return fs::absolute(fs::path(env)).lexically_normal().string();
    if (package_root.empty()) return {};
    if (is_installed_package_root(package_root)) return default_runtime_dir_for(package_name_from_root(package_root));
    return package_root;
}

bool ensure_writable_runtime_dir(const std::string& dir, std::string& error) {
    if (dir.empty()) {
        error = "runtime directory is empty; set FW_RUNTIME_DIR or pass --runtime-dir <dir>";
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::path(dir), ec);
    if (ec) {
        error = "cannot create runtime directory '" + dir + "' (" + ec.message() +
                "); set FW_RUNTIME_DIR, --runtime-dir <dir>, or launch argument runtime_dir:=<dir>";
        return false;
    }
    if (::access(dir.c_str(), W_OK) != 0) {
        error = "runtime directory '" + dir + "' is not writable (" + std::strerror(errno) +
                "); set FW_RUNTIME_DIR, --runtime-dir <dir>, or launch argument runtime_dir:=<dir>";
        return false;
    }
    return true;
}

namespace {

// Copy a default file or folder to dst (made owner-writable), creating dst's folders
bool copy_default(const fs::path& src, const fs::path& dst, std::string& error) {
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            error = "cannot create " + dst.parent_path().string() + ": " + ec.message();
            return false;
        }
    }
    if (fs::is_directory(src, ec)) {
        fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
    } else {
        fs::copy_file(src, dst, fs::copy_options::skip_existing, ec);
    }
    if (ec) {
        error = "cannot copy default " + src.string() + " to " + dst.string() + ": " + ec.message();
        return false;
    }
    // Ensure copied file is owner-writable even when the installed source had 0444/0644 under root
    if (!fs::is_directory(dst, ec)) {
        fs::permissions(dst, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::add, ec);
    }
    return true;
}

}  // namespace

bool seed_runtime_file(const std::string& package_root, const std::string& runtime_root, const std::string& subdir,
                       const std::string& rel_path, std::string& error) {
    if (package_root.empty() || runtime_root.empty() || package_root == runtime_root || rel_path.empty()) return true;
    std::error_code ec;
    const fs::path src = fs::path(package_root) / subdir / rel_path;
    const fs::path dst = fs::path(runtime_root) / subdir / rel_path;
    if (fs::exists(dst, ec) || !fs::exists(src, ec)) return true;
    return copy_default(src, dst, error);
}

bool uri_prefix_per_instance(const std::string& prefix) {
    return prefix == "out" || prefix == "state" || prefix == "data";
}

namespace {

std::string resolve_scoped(const std::string& package_root, const std::string& runtime_root, const std::string& prefix,
                           const std::string& rel_path, bool for_write, const UriScope& scope) {
    std::error_code ec;
    const fs::path rw_base = fs::path(runtime_root.empty() ? package_root : runtime_root) / prefix;
    const std::string& shared_ro = scope.package_root.empty() ? package_root : scope.package_root;
    if (!scope.instance.empty() && uri_prefix_per_instance(prefix)) {
        const fs::path own = rw_base / scope.instance / rel_path;
        if (prefix != "data" || for_write || fs::exists(own, ec)) return own.string();
        for (const fs::path& p : {rw_base / rel_path, fs::path(shared_ro) / prefix / rel_path})
            if (fs::exists(p, ec)) return p.string();
        return own.string();
    }
    // An installed package's file, outside the instance's own: config:// is the package's only
    if (prefix == "config") return (fs::path(scope.package_root) / prefix / rel_path).string();
    if (prefix == "out" || prefix == "state" || prefix == "bags") return (rw_base / rel_path).string();
    const fs::path rw = rw_base / rel_path;
    if (for_write || fs::exists(rw, ec)) return rw.string();
    const fs::path ro = fs::path(scope.package_root) / prefix / rel_path;
    return fs::exists(ro, ec) ? ro.string() : rw.string();
}

}  // namespace

std::string seed_instance_data(const std::string& project_root, const std::string& runtime_root, const std::string& rel,
                               const UriScope& scope, std::string& error) {
    const fs::path rw = fs::path(runtime_root.empty() ? project_root : runtime_root) / "data";
    std::string own_rel = rel;
    if (!own_rel.empty() && own_rel.back() == '/') own_rel.pop_back();
    const fs::path own = rw / scope.instance / own_rel;
    std::error_code ec;
    if (scope.instance.empty() || fs::exists(own, ec)) return (rw / scope.instance / rel).string();
    for (const fs::path& base :
         {rw, fs::path(scope.package_root.empty() ? project_root : scope.package_root) / "data"}) {
        const fs::path src = base / own_rel;
        if (!fs::exists(src, ec)) continue;
        if (!copy_default(src, own, error)) return {};
        break;
    }
    return (rw / scope.instance / rel).string();
}

std::string resolve_uri_path(const std::string& package_root, const std::string& runtime_root,
                             const std::string& prefix, const std::string& rel_path, bool for_write,
                             const UriScope& scope) {
    if ((!scope.instance.empty() && uri_prefix_per_instance(prefix)) || !scope.package_root.empty())
        return resolve_scoped(package_root, runtime_root, prefix, rel_path, for_write, scope);
    if (runtime_root.empty() || runtime_root == package_root) return package_root + "/" + prefix + "/" + rel_path;
    if (prefix == "out" || prefix == "state" || prefix == "bags") return runtime_root + "/" + prefix + "/" + rel_path;
    std::error_code ec;
    const fs::path rw = fs::path(runtime_root) / prefix / rel_path;
    const fs::path ro = fs::path(package_root) / prefix / rel_path;
    if (prefix == "config") {
        if (for_write) return rw.string();
        return fs::exists(rw, ec) ? rw.string() : ro.string();
    }
    if (prefix == "data") {
        // Data files with backups/clean marks live in runtime_root/data/; read-only fallback if not seeded yet
        if (for_write || fs::exists(rw, ec)) return rw.string();
        return fs::exists(ro, ec) ? ro.string() : rw.string();
    }
    if (for_write) return rw.string();
    return fs::exists(rw, ec) ? rw.string() : ro.string();
}

}  // namespace fw
