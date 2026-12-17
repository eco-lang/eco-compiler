//===- Watch.cpp - Polling for changes under --watch --------------------------===//

#include "Watch.hpp"

#include <system_error>
#include <thread>

namespace Elm::EcoTest {

namespace fs = std::filesystem;

namespace {

// Adds `path` to `out` when it is a regular file.
void addFile(const fs::path& path, Snapshot& out) {
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) {
        return;
    }
    const uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        return;
    }
    out[path.string()] = {static_cast<int64_t>(time.time_since_epoch().count()), size};
}

} // namespace

Snapshot takeSnapshot(const std::vector<fs::path>& roots) {
    Snapshot snapshot;
    std::error_code ec;
    for (const fs::path& root : roots) {
        if (fs::is_regular_file(root, ec)) {
            addFile(root, snapshot);
            continue;
        }
        if (!fs::is_directory(root, ec)) {
            continue;
        }
        constexpr auto walk =
            fs::directory_options::skip_permission_denied | fs::directory_options::follow_directory_symlink;
        for (fs::recursive_directory_iterator it(root, walk, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec) && it->path().filename() == "elm-stuff") {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) {
                addFile(it->path(), snapshot);
            }
        }
    }
    return snapshot;
}

Snapshot waitForChange(const std::vector<fs::path>& roots, const Snapshot& since, std::chrono::milliseconds interval) {
    for (;;) {
        std::this_thread::sleep_for(interval);
        Snapshot now = takeSnapshot(roots);
        if (now != since) {
            return now;
        }
    }
}

} // namespace Elm::EcoTest
