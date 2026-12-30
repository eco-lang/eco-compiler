// A file watcher that reports a change under the wrong path, or misses it, gives no error: the program simply acts on
// stale files. These tests drive `Fs::WatchService`, the watcher behind the FileSystem kernel, through situations
// where that is easy to get wrong: directories that are renamed, moved away or created all at once, a watched path
// that is a symbolic link or that is deleted, and an overflow of the kernel's queue of changes. They are part of
// `eco-system-core-test`.
//
// The service has two modes, inotify and poll, which `WatchService.hpp` describes. On Linux it chooses one when it is
// created, from the environment variable `ECO_SYSTEM_WATCH_POLL`. So each case is a child scenario
// (`ChildScenario.hpp`), a function run in a fresh process, started with that variable set to `0` for inotify or `1`
// for poll mode. The scenario calls the service directly. In inotify mode, once `add` has returned, the service adds
// and drops the watches of sub-directories only when the test calls `drain`, so the test decides which changes happen
// before that and which after. In poll mode the service looks once a second, and the test allows longer than that. The
// files are in new directories under `/tmp`, which may stay behind when a scenario gives up early.
//
// A child that reaches its verdict prints `DEFECT=0` when it saw what it should and `DEFECT=1` when it did not,
// followed by what it saw, and exits with 0. A child that ends before its verdict does not exit with 0. Its setup may
// have failed, or the events from the service may not be what the scenario requires before it judges, so this too can
// be a fault of the service. The test passes only when the child exits with 0 and prints `DEFECT=0`, and the message of
// a failure includes what the child printed.
//
// What the scenarios check:
//
//   * `watch/rename-dir` (inotify): a file created in a renamed sub-directory is reported under the new path and not
//     under the old one.
//   * `watch/move-out` (inotify): a file created in a sub-directory that was moved out of the watched tree is not
//     reported.
//   * `watch/symlink-root` (both modes): when the watched path is a symbolic link to a directory, a file created in
//     that directory is reported.
//   * `watch/root-vanishes` (both modes): deleting the watched directory gives a Moved event with no path, which in
//     poll mode is the only event, and creating it again gives no events.
//   * `watch/queue-overflow` (inotify): an injected overflow record gives each of two watches a Moved event with no
//     path.
//   * `watch/new-tree` (inotify): when a tree of directories with a file in it is created before `drain` can watch any
//     of it, each of its entries is reported.
//
// The first, second and last of these situations are also tested from Elm programs, `FileWatchRenameDirTest.elm`,
// `FileWatchMoveOutTest.elm` and `FileWatchNewTreeTest.elm` in `test/eco-system/src`. There the program does not
// control when `drain` runs.
//
// The scenarios run only on Linux. `watch/queue-overflow` needs a build with `ECO_TEST_HOOKS`, and fails without it.
//
// Among what is not tested: poll mode on the systems where it is the only mode; renames, moves and new trees in poll
// mode; the kind of the events that carry a path; `remove`; a watch of a single file; and a real overflow.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/FileSystem/WatchService.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using Eco::System::Fs::WatchEvent;
using Eco::System::Fs::WatchService;

// --- Helpers used inside the child scenarios ---------------------------------------------------------------

/// Creates a new, empty directory under `/tmp` and returns its path, or an empty string on failure. The caller must
/// delete it.
std::string makeTempDir() {
    char tmpl[] = "/tmp/eco-watch-g11-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    return d ? std::string(d) : std::string();
}

/// Creates the file `p`, or empties it if it exists, and writes `text` to it. A failure is not reported.
void writeFile(const std::string& p, const char* text) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

/// Blocks the calling thread for `ms` milliseconds.
void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

/// Waits up to `waitMs` milliseconds until something is queued, then `settleMs` more so that the rest of a burst can
/// arrive, and drains the service once. Returns the events of watch `id`, or of every watch when `id` is 0. The events
/// of other watches are discarded.
std::vector<WatchEvent> waitDrain(int64_t id, int waitMs, int settleMs = 100) {
    auto& w = WatchService::instance();
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    while (!w.hasEvents() && std::chrono::steady_clock::now() < until) sleepMs(5);
    sleepMs(settleMs);
    std::vector<WatchEvent> all, mine;
    w.drain(all);
    for (auto& e : all)
        if (id == 0 || e.watchId == id) mine.push_back(e);
    return mine;
}

/// Waits for `ms` milliseconds, drains the service once, and returns the events of watch `id`. The events of other
/// watches are discarded. Unlike `waitDrain` it always waits the full time, which gives poll mode time to look.
std::vector<WatchEvent> drainAfter(int64_t id, int ms) {
    sleepMs(ms);
    std::vector<WatchEvent> all, mine;
    WatchService::instance().drain(all);
    for (auto& e : all)
        if (e.watchId == id) mine.push_back(e);
    return mine;
}

/// Formats `evs` for a message, as `[moved a, changed -]`, where `-` stands for an event with no path.
std::string show(const std::vector<WatchEvent>& evs) {
    std::string s = "[";
    for (size_t i = 0; i < evs.size(); ++i) {
        if (i) s += ", ";
        s += evs[i].kind == 1 ? "moved " : "changed ";
        s += evs[i].hasPath ? evs[i].path : std::string("-");
    }
    return s + "]";
}

/// Returns whether some event in `evs`, of either kind, carries exactly the path `p`.
bool hasPath(const std::vector<WatchEvent>& evs, const std::string& p) {
    return std::any_of(evs.begin(), evs.end(), [&](const WatchEvent& e) { return e.hasPath && e.path == p; });
}

/// Returns whether some event in `evs`, of either kind, carries a path in which `p` occurs anywhere.
bool hasPathContaining(const std::vector<WatchEvent>& evs, const std::string& p) {
    return std::any_of(evs.begin(), evs.end(),
                       [&](const WatchEvent& e) { return e.hasPath && e.path.find(p) != std::string::npos; });
}

/// Prints `DEFECT=1` if `defect` is true and `DEFECT=0` if not, followed on the same line by `how`, which says what was
/// seen. The parent looks for `DEFECT=0` in the output. Returns the scenario's exit status, which is 0 either way.
int verdict(bool defect, const std::string& how) {
    std::printf("DEFECT=%d %s\n", defect ? 1 : 0, how.c_str());
    std::fflush(stdout);
    return 0;
}

/// Reports on stderr that the scenario gives up before its verdict, because of `what`. That can be a failed setup, or
/// events from the service that are not what the scenario requires before it judges. Returns the exit status for that,
/// which makes the parent's check fail.
int precondition(const std::string& what) {
    std::fprintf(stderr, "precondition failed: %s\n", what.c_str());
    std::fflush(stderr);
    return 3;
}

// --- Parent side ---------------------------------------------------------------------------------------------

/// The addition to a child's environment that selects inotify mode.
const std::vector<std::pair<std::string, std::string>> kInotify = {{"ECO_SYSTEM_WATCH_POLL", "0"}};
/// The addition to a child's environment that selects poll mode.
const std::vector<std::pair<std::string, std::string>> kPoll = {{"ECO_SYSTEM_WATCH_POLL", "1"}};

/// Runs scenario `name` in a child process with `env` added to the environment, and checks that it exits with 0 and
/// prints `DEFECT=0`. A child still running after `timeoutMs` milliseconds is killed, and the check fails.
void runPlain(const std::string& name, const std::vector<std::pair<std::string, std::string>>& env,
              int timeoutMs = 30000) {
    std::printf("cross-check %s\n", name.c_str());
    auto r = ChildScenario::runChildScenario(name, env, timeoutMs);
    CHECK_MSG(r.ok() && r.out.find("DEFECT=0") != std::string::npos,
              name + ": " + r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
}

/// Renames a sub-directory of a recursive inotify watch and then creates a file in it. The verdict is good when the
/// file is reported as `b/x`, its path after the rename, and not as `a/x`. The events of the rename itself are only
/// printed.
///
/// It guards against a watch that keeps the relative path a directory had when it was first seen.
int scenarioRenameDir() {
    initCoreRuntime();
    const std::string d = makeTempDir();
    if (d.empty()) return precondition("mkdtemp");
    auto& w = WatchService::instance();
    const int64_t id = w.add(d, true);
    if (id <= 0) return precondition("add returned " + std::to_string(id));
    fs::create_directory(d + "/a");
    auto e1 = waitDrain(id, 2000);   // this drain adds the inotify watch on a
    if (!hasPath(e1, "a")) return precondition("no event for a: " + show(e1));
    fs::rename(d + "/a", d + "/b");
    auto e2 = waitDrain(id, 2000);   // this drain replaces the path a with b
    writeFile(d + "/b/x", "x");
    auto e3 = waitDrain(id, 2000);
    fs::remove_all(d);
    if (!hasPathContaining(e3, "x")) return precondition("no event for the file x: " + show(e3));
    const bool defect = hasPath(e3, "a/x") || !hasPath(e3, "b/x");
    return verdict(defect, "after rename " + show(e2) + "; file events " + show(e3) + " (expected b/x)");
}

/// Moves a sub-directory out of a recursive inotify watch and then creates a file in it. The verdict is good when no
/// path containing `/x` is reported.
///
/// A second file, `marker`, is created in the watched directory afterwards. Its event shows that the watch still works
/// and that an earlier record about `x` would have arrived too. Nothing here shows that the sub-directory was being
/// watched before the move, and if it was not, the verdict is good as well.
int scenarioMoveOut() {
    initCoreRuntime();
    const std::string r = makeTempDir();
    const std::string o = makeTempDir();
    if (r.empty() || o.empty()) return precondition("mkdtemp");
    auto& w = WatchService::instance();
    const int64_t id = w.add(r, true);
    if (id <= 0) return precondition("add returned " + std::to_string(id));
    fs::create_directory(r + "/sub");
    auto e1 = waitDrain(id, 2000);   // this drain adds the inotify watch on sub
    if (!hasPath(e1, "sub")) return precondition("no event for sub: " + show(e1));
    fs::rename(r + "/sub", o + "/gone");
    auto e2 = waitDrain(id, 2000);
    writeFile(o + "/gone/x", "x");
    sleepMs(300);
    writeFile(r + "/marker", "m");
    auto e3 = waitDrain(id, 2000, 200);
    fs::remove_all(r);
    fs::remove_all(o);
    if (!hasPath(e3, "marker")) return precondition("no event for marker: " + show(e3));
    const bool defect = hasPathContaining(e3, "/x");
    return verdict(defect, "after move-out " + show(e2) + "; then " + show(e3) + " (expected only marker)");
}

/// Watches a symbolic link to a directory, not recursively, and creates a file in the directory. The verdict is good
/// when the file is reported under its name.
///
/// It guards against a poll mode that examines the link itself instead of following it, and so sees no directory.
int scenarioSymlinkRoot() {
    initCoreRuntime();
    const std::string t = makeTempDir();
    if (t.empty()) return precondition("mkdtemp");
    fs::create_directory(t + "/d");
    std::error_code ec;
    fs::create_directory_symlink(t + "/d", t + "/L", ec);
    if (ec) return precondition("symlink: " + ec.message());
    auto& w = WatchService::instance();
    const int64_t id = w.add(t + "/L", false);
    if (id <= 0) return precondition("add(L) returned " + std::to_string(id));
    sleepMs(100);
    writeFile(t + "/d/f", "f");
    // Long enough for several polls, which come once a second.
    std::vector<WatchEvent> evs;
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(3500);
    while (!hasPath(evs, "f") && std::chrono::steady_clock::now() < until) {
        auto more = waitDrain(id, 200, 0);
        evs.insert(evs.end(), more.begin(), more.end());
    }
    fs::remove_all(t);
    return verdict(!hasPath(evs, "f"), "events of the watch on L -> d after writing d/f: " + show(evs) +
                                           " (expected one for f)");
}

/// Deletes the directory of a recursive watch and creates it again with the same contents. The verdict is good when
/// nothing is reported after it is created again, since the deletion ends the watch.
///
/// That the deletion gives a Moved event with no path is checked as a precondition. So is, in poll mode, that this is
/// the only event. In inotify mode other events are allowed, such as those of the deleted entries.
///
/// In poll mode the first wait should end about half a second after one poll and half a second before the next. A poll
/// that came while the directory was half deleted would add events and fail the precondition.
int scenarioRootVanishes() {
    initCoreRuntime();
    const char* pm = std::getenv("ECO_SYSTEM_WATCH_POLL");
    const bool poll = pm && std::string(pm) == "1";
    const std::string t = makeTempDir();
    if (t.empty()) return precondition("mkdtemp");
    const std::string d = t + "/d";
    auto build = [&] {
        fs::create_directories(d + "/s");
        writeFile(d + "/a", "a");
        writeFile(d + "/s/b", "b");
    };
    build();
    auto& w = WatchService::instance();
    const int64_t id = w.add(d, true);
    if (id <= 0) return precondition("add returned " + std::to_string(id));
    auto e1 = drainAfter(id, 1500);
    fs::remove_all(d);
    auto e2 = drainAfter(id, 1500);
    const bool pathlessMoved = std::any_of(e2.begin(), e2.end(),
                                           [](const WatchEvent& e) { return e.kind == 1 && !e.hasPath; });
    if (!pathlessMoved) return precondition("no path-less Moved after removing the root: " + show(e2));
    if (poll && e2.size() != 1) return precondition("poll: expected exactly one event after removal: " + show(e2));
    build();
    auto e3 = drainAfter(id, 2500);
    fs::remove_all(t);
    return verdict(!e3.empty(), std::string(poll ? "poll" : "inotify") + ": before " + show(e1) + "; removal " +
                                    show(e2) + "; after re-creation " + show(e3) + " (expected none)");
}

/// Injects the record by which the kernel says that its inotify queue overflowed, and looks for a Moved event with no
/// path for each of two watches. Further events do not spoil the verdict.
///
/// It guards against dropping the record because its watch descriptor, -1, belongs to no watch. Without
/// `ECO_TEST_HOOKS` the injection is not compiled, and the scenario reports a failed precondition.
int scenarioQueueOverflow() {
    initCoreRuntime();
#if ECO_TEST_HOOKS
    const std::string d1 = makeTempDir();
    const std::string d2 = makeTempDir();
    if (d1.empty() || d2.empty()) return precondition("mkdtemp");
    auto& w = WatchService::instance();
    const int64_t id1 = w.add(d1, false);
    const int64_t id2 = w.add(d2, false);
    if (id1 <= 0 || id2 <= 0) return precondition("add failed");
    sleepMs(50);
    std::vector<WatchEvent> junk;
    w.drain(junk);
    w.injectQueueOverflowForTest();
    if (!w.hasEvents()) return precondition("the injected record is not queued");
    auto evs = waitDrain(0, 1000, 50);
    fs::remove_all(d1);
    fs::remove_all(d2);
    auto pathless = [&](int64_t id) {
        return std::any_of(evs.begin(), evs.end(),
                           [&](const WatchEvent& e) { return e.watchId == id && e.kind == 1 && !e.hasPath; });
    };
    return verdict(!(pathless(id1) && pathless(id2)),
                   "events after an injected overflow: " + show(evs) + " (expected a path-less Moved for each of "
                   "watches " + std::to_string(id1) + " and " + std::to_string(id2) + ")");
#else
    return precondition("ECO_TEST_HOOKS is 0 in this build: injectQueueOverflowForTest is not compiled");
#endif
}

/// Creates three nested directories with a file in the innermost, all before the first `drain`, in a recursive inotify
/// watch. The verdict is good when all four entries are reported by the next two drains. An entry may be reported more
/// than once.
///
/// Until the first `drain` only the watched directory itself has an inotify watch, so the kernel reports only the
/// outermost new directory. The service has to find the other entries itself.
int scenarioNewTree() {
    initCoreRuntime();
    const std::string d = makeTempDir();
    if (d.empty()) return precondition("mkdtemp");
    auto& w = WatchService::instance();
    const int64_t id = w.add(d, true);
    if (id <= 0) return precondition("add returned " + std::to_string(id));
    fs::create_directories(d + "/a/b/c");
    writeFile(d + "/a/b/c/f", "f");
    auto evs = waitDrain(id, 2000);
    auto more = waitDrain(id, 300);   // events from the inotify watches that the first drain added
    evs.insert(evs.end(), more.begin(), more.end());
    fs::remove_all(d);
    if (!hasPath(evs, "a")) return precondition("no event for a: " + show(evs));
    const bool defect = !hasPath(evs, "a/b") || !hasPath(evs, "a/b/c") || !hasPath(evs, "a/b/c/f");
    return verdict(defect, "events " + show(evs) + " (expected a, a/b, a/b/c, a/b/c/f)");
}

/// Runs every scenario in this file, each in the mode or modes that the file comment gives for it.
void testWatchGuards() {
    runPlain("watch/rename-dir", kInotify);
    runPlain("watch/move-out", kInotify);
    runPlain("watch/symlink-root", kInotify);
    runPlain("watch/symlink-root", kPoll);
    runPlain("watch/root-vanishes", kInotify);
    runPlain("watch/root-vanishes", kPoll);
    runPlain("watch/queue-overflow", kInotify);
    runPlain("watch/new-tree", kInotify);
}

}  // namespace

void runWatchTests() {
#if defined(__linux__)
    testWatchGuards();
#endif
}

void registerWatchScenarios() {
    ChildScenario::add("watch/rename-dir", scenarioRenameDir);
    ChildScenario::add("watch/move-out", scenarioMoveOut);
    ChildScenario::add("watch/symlink-root", scenarioSymlinkRoot);
    ChildScenario::add("watch/root-vanishes", scenarioRootVanishes);
    ChildScenario::add("watch/queue-overflow", scenarioQueueOverflow);
    ChildScenario::add("watch/new-tree", scenarioNewTree);
}
