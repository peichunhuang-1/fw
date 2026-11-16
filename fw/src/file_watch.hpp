#pragma once

// Watching files for hot reload (§4.8 M4 S2): one thread per box. A file counts as changed once its writing is
// done: on Linux when the writer closes it (IN_CLOSE_WRITE) or a finished file is renamed into place (IN_MOVED_TO);
// its folder is watched, since an editor's save replaces the file. Removal counts too (the reader then reports it).
// Elsewhere (macOS, development only) the files are polled every 500 ms and count as changed once size and
// modification time held still for two polls; so is, on Linux, a file whose folder cannot be watched (it is not
// there yet, or the user's inotify watches are used up), which is said on stderr.

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fw::internal {

class FileWatcher {
public:
    // The files are watched once the constructor returns. changed(path) runs on the watcher thread, once per
    // change, with the path as given
    FileWatcher(std::vector<std::string> paths, std::function<void(const std::string&)> changed);
    ~FileWatcher();  // stops and joins
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fw::internal
