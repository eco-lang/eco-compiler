//===- WatchService.hpp - File system watcher thread for FileSystem -----===//
//
// A program that asks to be told when files change needs something that notices the change while the program is
// busy doing other things. This component is that watcher: it turns changes under a watched path into `WatchEvent`
// values, which the eco thread, the one that runs the Elm scheduler, collects with `drain`.
//
// A watch is one request to observe one path, identified by the id `add` returns. A watch of a file observes the
// file itself. A non-recursive watch of a directory observes the directory and its direct entries, and a recursive
// one observes the whole tree below it. A watched path that is a symbolic link is followed, but links found below it
// are not. Every event has one of two kinds: *Changed*, an entry's contents or attributes changed, and *Moved*, an
// entry was created, deleted, renamed or replaced. An event names the entry by its path relative to the watched
// path, or names no path when it is about the watched path itself or reports lost changes.
//
// There are two ways to notice a change, and the service uses one of them for its whole life.
//
//   * inotify, the Linux kernel's own change reports. It is used on Linux unless the environment variable
//     `ECO_SYSTEM_WATCH_POLL` is set to anything other than empty or `0`. inotify watches one directory at a time,
//     so a recursive watch needs an inotify watch on every directory of its tree, and most of the code is about
//     keeping that set right as directories appear, move and vanish.
//   * Poll mode, on other POSIX systems, and on Linux when the variable asks for it. Once a second it takes a
//     snapshot of every watched tree (the type, inode, size, mtime and ctime of each entry) and compares it with
//     the last one. Changes that cancel out between two snapshots are not seen.
//
// On Windows nothing is watched: `add` returns 0.
//
// The modes differ in what they report:
//
//   * Kinds. In inotify mode an attribute change or a modification is Changed, and a create, delete or move is
//     Moved. In poll mode an entry that appeared, disappeared, or has a different inode or type is Moved, and any
//     other difference is Changed, except on a directory, whose other differences are not reported.
//   * New directories. In an inotify recursive watch, a directory that is created or moved in is watched with its
//     whole tree, and the entries found in it are reported as Moved after the directory's own event. Entries created
//     before its inotify watch was added are therefore reported too, and one may be reported twice. A directory that
//     is renamed or moved out stops being reported under its old path, and a renamed one is reported under its new.
//     Because `drain` handles a rename only after it has happened, a directory already in the tree may be reported
//     under its new path while later changes inside it are not. That can happen, for instance, when it is moved into
//     a directory that was itself just created, moved in or renamed, or when two directories are exchanged in one
//     step.
//   * Lost changes. When the kernel's queue of changes overflows, it drops some. Every watch then gets one Moved
//     event with no path, which means that the reader must look at the watched path again. The service does not look
//     again itself, so a directory whose creation was among the lost changes is left unwatched.
//   * The watched path itself. inotify follows the file or directory, not its name. When that is deleted, the watch
//     reports a Moved with no path and then nothing more, apart from overflows, even if the path is created again.
//     The kernel counts a file or directory as deleted only when no hard link to it is left and nothing has it open.
//     When a file loses a link, by a deletion or by another file being renamed over it, that is itself reported as a
//     Changed with no path. When the watched file or directory is itself renamed, the watch reports a Moved with no
//     path and goes on reporting changes to it, but directories that appear in it afterwards are looked for under the
//     old path. Poll mode follows the name. When `stat` fails on the path, for instance because nothing is there any
//     more, it reports one Moved with no path and the watch is finished, even if the path reappears. When the next
//     snapshot finds a different inode or type there, it reports a Moved with no path and goes on.
//   * Symbolic links below the watched path. Poll mode reports a change to a link itself under the relative path of
//     the link's target, if the target can be resolved, so a link and a target in the same tree are confused with
//     each other. inotify mode does the same only for the links it finds in a new directory.
//
// The service is never destroyed and its threads are never joined. It takes no liveness hold (`HoldKind` in
// `platform/Liveness.hpp`), so an active watch does not by itself keep the program running. Whoever adds a watch
// that should do so must take one.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_FILESYSTEM_WATCH_SERVICE_HPP
#define ECO_SYSTEM_FILESYSTEM_WATCH_SERVICE_HPP

#include "platform/TestHooks.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Eco::System::Fs {

/// One change noticed under a watched path.
struct WatchEvent {
    int64_t watchId = 0;
    int kind = 0;           ///< 0 for Changed, 1 for Moved: `KIND_CHANGED` and `KIND_MOVED` of `FileSystemManager`.
    /// False when the event is about the watched path itself or reports lost changes; `path` is then empty.
    bool hasPath = false;
    std::string path;       ///< Relative to the watched path, with `/` separators.
};

/// The process's one file watcher, which owns every watch and the queue of events they produce. It is obtained from
/// `instance`.
///
/// `add`, `remove` and `drain` use state that no lock guards, so they must all be called on the eco thread. Once the
/// service exists, `instance` and `hasEvents` may be called from any thread.
class WatchService {
public:
    /// Returns the service, creating it on the first call. The reference is valid until the process ends.
    ///
    /// The first call must be made on the eco thread, because it may also be the first use of
    /// `Elm::Platform::Scheduler::instance()`, which requires that. On Linux it reads `ECO_SYSTEM_WATCH_POLL` to choose
    /// between inotify and poll mode; later changes to the variable have no effect.
    static WatchService& instance();

    /// Starts watching `path`, and its whole tree when `recursive` is true. Returns a new watch id, which is
    /// greater than 0, or 0 when the path cannot be watched, for instance because it does not exist or the
    /// watcher thread cannot be started. A failed watch produces no events, and the reason is not given.
    ///
    /// It walks the whole tree of a recursive watch before returning, and in poll mode it also reads the entries of
    /// a non-recursive one. The call still succeeds when part of the tree is left out. That is so for a directory
    /// below `path` that the kernel refuses to watch, for the entries of a directory that may not be read, and, after
    /// any other error in the walk, for everything not yet visited.
    int64_t add(const std::string& path, bool recursive);

    /// Stops watch `id`. An unknown id is ignored. In poll mode a later `drain` may still return events of the
    /// watch, some of them queued after this call returns.
    void remove(int64_t id);

    /// Appends every event queued since the last call to `out`, and empties the queue. In inotify mode this is
    /// also where a directory that appeared inside a recursive watch starts to be watched, so it may walk a tree.
    void drain(std::vector<WatchEvent>& out);

    /// Returns whether anything is queued for `drain`. It takes no lock, so it can serve as the `ready` function of
    /// a scheduler async source. After a true result `drain` may still yield no events, since some inotify records
    /// stand for none.
    bool hasEvents() const;

#if ECO_TEST_HOOKS
    /// Queues the inotify record `(wd, mask, name)` as if the kernel had reported it, and wakes the scheduler. The
    /// next `drain` turns it into events in inotify mode, and discards it otherwise. It is for tests, and may be
    /// called from any thread that does not hold the scheduler's lock.
    void injectRawForTest(int wd, uint32_t mask, const std::string& name);
    /// Queues the record that reports an overflow of the kernel's inotify queue (`wd` -1, `mask` `IN_Q_OVERFLOW`, no
    /// name), as `injectRawForTest` does. It is for tests, because a real overflow is hard to provoke. Except on
    /// Linux it does nothing.
    void injectQueueOverflowForTest();
#endif

    /// The service's state, defined in the source file.
    struct Impl;

private:
    /// Creates the service and chooses its mode. It starts no thread; `add` does.
    WatchService();
    Impl* impl_;   ///< Owned and never null. Never freed, because the watcher threads use it.
};

} // namespace Eco::System::Fs

#endif // ECO_SYSTEM_FILESYSTEM_WATCH_SERVICE_HPP
