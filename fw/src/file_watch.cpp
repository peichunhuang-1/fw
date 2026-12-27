#include "file_watch.hpp"
#include "file_stamp.hpp"
#include "threads.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#ifdef __linux__
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace fw::internal {

namespace fs = std::filesystem;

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

    std::map<int, std::string> dir_of;                   // Linux: watch descriptor -> folder
    std::map<std::string, std::set<std::string>> named;  // Linux: folder/name -> paths as given
    std::vector<std::string> polled;             // the paths polled: all of them, or on Linux those inotify refused
    std::map<std::string, FileStamp> seen;       // polling: the version last reported
    std::map<std::string, FileStamp> unsettled;  // polling: a change not yet still for two polls

    void watch_linux();
    void run_linux();
    void run_poll();
    void poll_once();
};

constexpr auto kPollEvery = std::chrono::milliseconds(500);

#ifdef __linux__
// In the constructor, so the files are watched once it returns
void FileWatcher::Impl::watch_linux() {
    // Each file's folder, and its real folder when it is a symlink to another place: a name there -> the paths
    for (const auto& p : paths) {
        std::error_code ec;
        std::vector<fs::path> where{fs::path(p).lexically_normal()};
        const auto real = fs::weakly_canonical(fs::path(p), ec);
        if (!ec && real != where[0]) where.push_back(real);
        std::string refused;  // why a folder of it is not watched
        for (const auto& f : where) {
            const std::string dir = f.parent_path().string();
            const int wd = inotify_add_watch(inotify, dir.c_str(),
                                             IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM);
            if (wd >= 0) dir_of[wd] = dir;
            else if (refused.empty())
                refused = dir + ": " + std::strerror(errno) +
                          (errno == ENOSPC
                               ? " (the user's inotify watches are used up: raise fs.inotify.max_user_watches)"
                               : "");
        }
        if (!refused.empty()) {  // not left unwatched without a word: polled instead, as where there is no inotify
            std::fprintf(stderr, "fw: %s is checked for changes every %d ms instead of being watched: %s\n", p.c_str(),
                         static_cast<int>(kPollEvery.count()), refused.c_str());
            polled.push_back(p);
            continue;
        }
        for (const auto& f : where) named[f.parent_path().string() + "/" + f.filename().string()].insert(p);
    }
}

void FileWatcher::Impl::run_linux() {
    alignas(inotify_event) char buf[16384];
    pollfd fds[2] = {{inotify, POLLIN, 0}, {wake, POLLIN, 0}};
    auto next_poll = std::chrono::steady_clock::now() + kPollEvery;
    while (!stop) {
        const int got = ::poll(fds, 2, polled.empty() ? -1 : static_cast<int>(kPollEvery.count()));
        if (fds[1].revents) break;
        if (!polled.empty() && std::chrono::steady_clock::now() >= next_poll) {
            poll_once();
            next_poll = std::chrono::steady_clock::now() + kPollEvery;
        }
        if (got <= 0 || !fds[0].revents) continue;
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

// On the watcher thread, without mu: seen and unsettled are its own
void FileWatcher::Impl::poll_once() {
    for (const auto& p : polled) {
        if (stop) return;
        const FileStamp now = file_stamp(p);
        if (now == seen[p]) {
            unsettled.erase(p);
            continue;
        }
        auto it = unsettled.find(p);
        if (it == unsettled.end() || it->second != now) {  // still changing: wait for it to hold still
            unsettled[p] = now;
            continue;
        }
        unsettled.erase(it);
        seen[p] = now;
        changed(p);
    }
}

void FileWatcher::Impl::run_poll() {
    std::unique_lock<std::mutex> lk(mu);
    while (!cv.wait_for(lk, kPollEvery, [this] { return stop.load(); })) {
        lk.unlock();
        poll_once();
        lk.lock();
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
        for (const auto& p : i->polled) i->seen[p] = file_stamp(p);  // the baseline, before the constructor returns
        i->thread = std::thread([i] {
            internal::set_thread_name("fw:watch");
            i->run_linux();
        });
        return;
    }
#endif
    i->polled = i->paths;
    for (const auto& p : i->polled) i->seen[p] = file_stamp(p);  // the baseline, before the constructor returns
    i->thread = std::thread([i] {
        internal::set_thread_name("fw:watch");
        i->run_poll();
    });
}

FileWatcher::~FileWatcher() {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->stop = true;
    }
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
