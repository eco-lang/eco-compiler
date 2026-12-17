//===- Watch.hpp - Polling for changes under --watch --------------------------===//
//
// `--watch` reruns the tests when a file changes. elm-test-rs uses the `notify` crate; eco-test polls instead
// (no dependency): every 500 ms it compares the modification time and size of every file under the watched
// paths (elm.json, the source directories and tests/; `elm-stuff` directories skipped) with the last
// snapshot.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_WATCH_H
#define ECO_TEST_WATCH_H

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Elm::EcoTest {

// The state of the watched files: each path with its modification time (in the file clock's ticks) and size.
using Snapshot = std::map<std::string, std::pair<int64_t, uintmax_t>>;

// Takes a snapshot of every file at or under `roots`.
Snapshot takeSnapshot(const std::vector<std::filesystem::path>& roots);

// Blocks until a snapshot of `roots` differs from `since`, polling every `interval`, and returns the new one.
Snapshot waitForChange(const std::vector<std::filesystem::path>& roots, const Snapshot& since,
                       std::chrono::milliseconds interval = std::chrono::milliseconds(500));

} // namespace Elm::EcoTest

#endif // ECO_TEST_WATCH_H
