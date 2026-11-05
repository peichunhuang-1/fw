#include "file_watch.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include <sys/stat.h>

#ifdef __linux__
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace fw::internal {

namespace fs = std::filesystem;

namespace {

// Size, modification time and inode: what tells a file changed
struct Stamp {
    bool exists = false;
    long long size = 0, mtime_ns = 0, inode = 0;
    bool operator==(const Stamp& o) const {
        return exists == o.exists && size == o.size && mtime_ns == o.mtime_ns && inode == o.inode;
    }
    bool operator!=(const Stamp& o) const { return !(*this == o); }
};

Stamp stamp_of(const std::string& path) {
    struct stat st {};
    Stamp s;
    if (::stat(path.c_str(), &st) != 0) return s;
    s.exists = true;
    s.size = static_cast<long long>(st.st_size);
#ifdef __APPLE__
    s.mtime_ns = static_cast<long long>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    s.mtime_ns = static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    s.inode = static_cast<long long>(st.st_ino);
    return s;
}

}  // namespace

struct FileWatcher::Impl {
    std::vector<std::string> paths;
    std::function<void(const std::string&)> changed;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::condition_variable cv;
#ifdef __linux__
    int inotify = -1;
    int wake = -1;  // eventfd: stop
#endif

    std::map<int, std::string> dir_of;                  // Linux: watch descriptor -> folder
    std::map<std::string, std::set<std::string>> named;  // Linux: folder/name -> paths as given
    std::map<std::string, Stamp> seen;                   // polling: the version last reported

    void watch_linux();
    void run_linux();
    void run_poll();
};

#ifdef __linux__
// In the constructor, so the files are watched once it returns
void FileWatcher::Impl::watch_linux() {
    // Each file's folder, and its real folder when it is a symlink to another place: a name there -> the paths
    for (const auto& p : paths) {
        std::error_code ec;
        std::vector<fs::path> where{fs::path(p).lexically_normal()};
        const auto real = fs::weakly_canonical(fs::path(p), ec);
        if (!ec && real != where[0]) where.push_back(real);
        for (const auto& f : where) {
            const std::string dir = f.parent_path().string();
            const int wd = inotify_add_watch(inotify, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM);
            if (wd >= 0) dir_of[wd] = dir;
            named[dir + "/" + f.filename().string()].insert(p);
        }
    }
}

void FileWatcher::Impl::run_linux() {
    alignas(inotify_event) char buf[16384];
    pollfd fds[2] = {{inotify, POLLIN, 0}, {wake, POLLIN, 0}};
    while (!stop) {
        if (::poll(fds, 2, -1) <= 0) continue;
        if (fds[1].revents) break;
        const ssize_t n = ::read(inotify, buf, sizeof buf);
        std::set<std::string> hit;  // one call per path per batch of events
        for (ssize_t off = 0; off < n;) {
            const auto* ev = reinterpret_cast<const inotify_event*>(buf + off);
            off += static_cast<ssize_t>(sizeof(inotify_event) + ev->len);
            if (!ev->len) continue;
            auto d = dir_of.find(ev->wd);
            if (d == dir_of.end()) continue;
            auto it = named.find(d->second + "/" + ev->name);
            if (it != named.end()) hit.insert(it->second.begin(), it->second.end());
        }
        for (const auto& p : hit)
            if (!stop) changed(p);
    }
}
#endif

void FileWatcher::Impl::run_poll() {
    std::map<std::string, Stamp> pending;  // a change not yet still for two polls
    std::unique_lock<std::mutex> lk(mu);
    while (!cv.wait_for(lk, std::chrono::milliseconds(500), [this] { return stop.load(); })) {
        for (const auto& p : paths) {
            const Stamp now = stamp_of(p);
            if (now == seen[p]) {
                pending.erase(p);
                continue;
            }
            auto it = pending.find(p);
            if (it == pending.end() || it->second != now) {  // still changing: wait for it to hold still
                pending[p] = now;
                continue;
            }
            pending.erase(it);
            seen[p] = now;
            lk.unlock();
            changed(p);
            lk.lock();
        }
    }
}

FileWatcher::FileWatcher(std::vector<std::string> paths, std::function<void(const std::string&)> changed)
    : impl_(std::make_unique<Impl>()) {
    impl_->paths = std::move(paths);
    impl_->changed = std::move(changed);
    Impl* i = impl_.get();
#ifdef __linux__
    i->inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    i->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (i->inotify >= 0 && i->wake >= 0) {
        i->watch_linux();
        i->thread = std::thread([i] { i->run_linux(); });
        return;
    }
#endif
    for (const auto& p : i->paths) i->seen[p] = stamp_of(p);  // the baseline, before the constructor returns
    i->thread = std::thread([i] { i->run_poll(); });
}

FileWatcher::~FileWatcher() {
    impl_->stop = true;
    impl_->cv.notify_all();
#ifdef __linux__
    if (impl_->wake >= 0) {
        const std::uint64_t one = 1;
        [[maybe_unused]] auto r = ::write(impl_->wake, &one, sizeof one);
    }
#endif
    if (impl_->thread.joinable()) impl_->thread.join();
#ifdef __linux__
    if (impl_->inotify >= 0) ::close(impl_->inotify);
    if (impl_->wake >= 0) ::close(impl_->wake);
#endif
}

}  // namespace fw::internal
