//===- Watch.hpp - Polling for changes under --watch --------------------------===//
//
// `eco-test --watch` reruns the tests when the project's files change, and this component tells it when they seem to
// have. It polls, so it needs no file-notification library.
//
// A snapshot records the modification time and size of each file found under a list of paths, the roots. The caller
// takes one and later waits for a new one that differs from it. Nothing else about a file is compared, so an edit
// that leaves both its time and its size as they were is not noticed. A file that appears or disappears is a change
// too, because the snapshots then list different paths. The caller may take the first snapshot before it uses the
// files, so that the wait also finds a change made during their use, if the files still differ from the snapshot by
// then. A file or directory that cannot be read is left out of a snapshot, so this too can look like a change.
//
// `watchRoots` in `FrontEnd.hpp` chooses the roots for a project.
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

/// The state of a set of files at the time they were looked at: the path of each, with its modification time and
/// its size in bytes.
///
/// The time is a count of the file clock's ticks since that clock's epoch. A path begins with the root it was
/// found under, as the caller gave it, so only snapshots of the same roots can usefully be compared.
using Snapshot = std::map<std::string, std::pair<int64_t, uintmax_t>>;

/// Returns a snapshot of the regular files at or under `roots`, each of which may be a file or a directory.
///
/// Symbolic links are followed, to files and to directories. Directories named `elm-stuff` below a root are skipped,
/// because builds and test runs write there and would look like changes, but a root of that name is not. No error is
/// reported. A root that does not exist, a directory that may not be read, and a file whose time or size cannot be
/// read are left out. Any other error while listing directories ends the walk of that root, and the files not yet
/// reached are left out.
Snapshot takeSnapshot(const std::vector<std::filesystem::path>& roots);

/// Blocks the calling thread until a snapshot of `roots` differs from `since`, and returns the new snapshot.
///
/// `since` should be a snapshot of the same `roots`. The files are looked at after each sleep of `interval`, the
/// first time included, so the call takes at least that long even if they have already changed. There is no
/// time limit and no way to cancel the wait.
Snapshot waitForChange(const std::vector<std::filesystem::path>& roots, const Snapshot& since,
                       std::chrono::milliseconds interval = std::chrono::milliseconds(500));

} // namespace Elm::EcoTest

#endif // ECO_TEST_WATCH_H
