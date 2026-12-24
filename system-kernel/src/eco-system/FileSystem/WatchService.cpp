//===- WatchService.cpp - File system watcher thread for FileSystem -----===//
//
// Each mode has one detached thread, which `add` starts when it is first needed. One queue, guarded by
// `qMutex`, carries what the thread finds to `drain`.
//
// The inotify thread only reads. It queues three parts of each record, uninterpreted, as a *raw record*: a watch
// descriptor (*wd*, the kernel's number for one inotify watch), a mask of what happened, and a name. `drain` turns raw
// records into events and adds and removes inotify watches as directories come and go, so the tables that map wds to
// watches are used on the eco thread alone and need no lock.
//
// The poll thread builds finished events. It shares the table of poll watches, `pwatches`, with `add` and `remove`
// under `pMutex`. It walks the file system with no lock held, and takes `pMutex` to list the watches and again to
// compare and store each new snapshot.
//
// Queueing a record wakes the scheduler loop, after `qMutex` is released, so the scheduler's lock is never taken
// under it. `qMutex` is not taken under `pMutex` either.
//
//===----------------------------------------------------------------------===//

#include "eco-system/FileSystem/WatchService.hpp"

#include "platform/Scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <fcntl.h>
#include <sys/inotify.h>
#endif

namespace Eco::System::Fs {

namespace {

using ::Elm::Platform::Scheduler;

/// One item of the queue. When `mapped` is false it is a raw inotify record, in `wd`, `mask` and `name`. When
/// `mapped` is true it is a finished event from poll mode, in `ev`, and the other members are unused.
struct Raw {
    bool mapped = false;
    int wd = -1;
    uint32_t mask = 0;
    std::string name;
    WatchEvent ev;
};

#if !defined(_WIN32)
/// What poll mode compares of one entry between two snapshots.
struct Sig {
    uint64_t ino = 0;
    uint32_t type = 0;   ///< The file type bits of `st_mode`, such as `S_IFDIR`.
    int64_t mtimeNs = 0;
    int64_t ctimeNs = 0;
    int64_t size = 0;
    /// Returns whether nothing that is compared differs.
    bool operator==(const Sig& o) const {
        return ino == o.ino && type == o.type && mtimeNs == o.mtimeNs && ctimeNs == o.ctimeNs &&
               size == o.size;
    }
};
/// The state of a watched tree at one moment: each entry's `Sig` by its path relative to the watched path, which is
/// itself under "".
using Snapshot = std::map<std::string, Sig>;

/// Fills `s` with the state of `p`. A symbolic link is described itself, or followed when `follow` is true. Returns
/// false, leaving `s` unchanged, when the `stat` or `lstat` call fails.
bool sigOf(const std::string& p, Sig& s, bool follow = false) {
    struct stat sb;
    if ((follow ? ::stat(p.c_str(), &sb) : ::lstat(p.c_str(), &sb)) != 0) return false;
    s.ino = static_cast<uint64_t>(sb.st_ino);
    s.type = static_cast<uint32_t>(sb.st_mode & S_IFMT);
#if defined(__APPLE__)
    s.mtimeNs = static_cast<int64_t>(sb.st_mtimespec.tv_sec) * 1000000000 + sb.st_mtimespec.tv_nsec;
    s.ctimeNs = static_cast<int64_t>(sb.st_ctimespec.tv_sec) * 1000000000 + sb.st_ctimespec.tv_nsec;
#else
    s.mtimeNs = static_cast<int64_t>(sb.st_mtim.tv_sec) * 1000000000 + sb.st_mtim.tv_nsec;
    s.ctimeNs = static_cast<int64_t>(sb.st_ctim.tv_sec) * 1000000000 + sb.st_ctim.tv_nsec;
#endif
    s.size = static_cast<int64_t>(sb.st_size);
    return true;
}

/// Replaces `out` with a snapshot of `root` and, if it is a directory, its direct entries, or the whole tree below it
/// when `recursive` is true. `root` is followed if it is a symbolic link, as inotify follows it. Returns false, with
/// `out` empty, when `stat` fails on `root`. Entries whose path or state cannot be determined, the entries of a
/// directory that may not be read, and any after an iteration error are left out.
///
/// A symbolic link below `root` is not followed: its own state is recorded. `fs::relative` resolves links, however,
/// so the state of a link whose target can be resolved is filed under the target's relative path, where it can take
/// the place of the target's own entry or be replaced by it.
bool takeSnapshot(const std::string& root, bool recursive, Snapshot& out) {
    out.clear();
    Sig rootSig;
    if (!sigOf(root, rootSig, /*follow=*/true)) return false;
    out[""] = rootSig;
    if (rootSig.type != S_IFDIR) return true;
    namespace fs = std::filesystem;
    std::error_code ec;
    auto addEntry = [&](const fs::path& p) {
        std::error_code rec;
        fs::path rel = fs::relative(p, fs::path(root), rec);
        if (rec) return;
        Sig s;
        if (sigOf(p.string(), s)) out[rel.generic_string()] = s;
    };
    if (recursive) {
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) addEntry(it->path());
    } else {
        fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) addEntry(it->path());
    }
    return true;
}
#endif

} // namespace

struct WatchService::Impl {
    /// `Scheduler::instance()`, which is never destroyed. `WatchService`'s constructor sets it, and it is not null
    /// after that.
    Scheduler* sched = nullptr;

    // --- The queue ---
    std::mutex qMutex;
    std::deque<Raw> queue;           ///< Guarded by `qMutex`.
    std::atomic<size_t> queued{0};   ///< The length of `queue`. Changed under `qMutex`, and read without it.

    /// Queues `r` and wakes the scheduler loop. Any thread that holds neither `qMutex` nor the scheduler's lock may
    /// call it.
    void push(Raw r) {
        {
            std::lock_guard<std::mutex> lk(qMutex);
            queue.push_back(std::move(r));
            queued.fetch_add(1, std::memory_order_acq_rel);
        }
        sched->notifyWorkAvailableFromAsync();
    }

    // Used on the eco thread only.
    int64_t nextId = 1;
    bool pollMode = false;   ///< Not changed once the service is constructed.

#if defined(__linux__)
    // --- inotify mode: all of it used on the eco thread only, except `inotifyThread` ---
    int inotifyFd = -1;   ///< -1 until `startInotify` succeeds, and never closed after that.
    /// One watch's use of a wd, for the directory or file at relative path `rel` within the watch.
    struct WdUse {
        int64_t watchId;
        std::string rel;   ///< Empty for the watched path itself.
    };
    /// One watch in inotify mode, with the wds it uses.
    struct InotifyWatch {
        std::string root;   ///< The path given to `add`. It does not change when what it names is renamed.
        bool recursive = false;
        std::vector<int> wds;
    };
    /// Every use of each wd. The kernel gives one wd per file or directory, so one may serve several watches: two
    /// of the same directory, or two whose trees overlap. A watch uses a wd at most once.
    std::unordered_map<int, std::vector<WdUse>> wdUses;
    std::unordered_map<int64_t, InotifyWatch> iwatches;   ///< By watch id.

    /// The inotify events asked for on every watched directory or file.
    static constexpr uint32_t kMask = IN_ATTRIB | IN_CREATE | IN_MODIFY | IN_DELETE | IN_DELETE_SELF |
                                      IN_MOVE_SELF | IN_MOVED_FROM | IN_MOVED_TO;

    /// Makes sure that the inotify instance and its reader thread exist. Returns false if either cannot be created,
    /// in which case neither is kept and a later call tries again.
    bool startInotify() {
        if (inotifyFd >= 0) return true;
        int fd = ::inotify_init1(IN_CLOEXEC);
        if (fd < 0) return false;
        inotifyFd = fd;
        try {
            std::thread([this, fd] { inotifyThread(fd); }).detach();
        } catch (...) {
            ::close(fd);
            inotifyFd = -1;
            return false;
        }
        return true;
    }

    /// Queues the wd, mask and name of every record read from `fd`, until a read fails with anything but `EINTR`. Such
    /// a failure is not reported: the existing watches go silent, and later ones are accepted but report nothing.
    ///
    /// It runs on the reader thread and touches no watch table.
    void inotifyThread(int fd) {
        alignas(struct inotify_event) char buf[64 * 1024];
        for (;;) {
            ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0) {
                if (errno == EINTR) continue;
                return;
            }
            for (char* p = buf; p < buf + n;) {
                auto* e = reinterpret_cast<struct inotify_event*>(p);
                Raw r;
                r.wd = e->wd;
                r.mask = e->mask;
                if (e->len) r.name = std::string(e->name);   // `len` counts padding NULs, so it is not the length
                push(std::move(r));
                p += sizeof(struct inotify_event) + e->len;
            }
        }
    }

    /// Adds an inotify watch on the directory or file `abs` for watch `id`, whose events are then reported under
    /// relative path `rel`. `id` must be in `iwatches`. Returns false if the kernel refuses it.
    ///
    /// If watch `id` already uses the wd, the use keeps its first `rel`. That can happen when a directory is found
    /// both by its own record and by a walk of its parent. A renamed directory loses its old `rel` when `dropSubtree`
    /// handles its `IN_MOVED_FROM` record. If a walk finds it in its new place before that, the use keeps the old
    /// `rel`, and the record then drops that use.
    bool addDir(int64_t id, const std::string& abs, const std::string& rel) {
        int wd = ::inotify_add_watch(inotifyFd, abs.c_str(), kMask);
        if (wd < 0) return false;
        auto& uses = wdUses[wd];
        for (auto& u : uses)
            if (u.watchId == id) return true;
        uses.push_back(WdUse{id, rel});
        iwatches[id].wds.push_back(wd);
        return true;
    }

    /// Adds inotify watches, for watch `id`, on every directory below `abs`, whose relative path within the watch is
    /// `rel`. Symbolic links are neither watched nor descended into. A directory that the kernel refuses to watch is
    /// passed over, but the walk still goes into it if it can be read. An error in the walk itself ends it, leaving the
    /// rest unwatched.
    ///
    /// Unless `found` is null, the relative path within the watch of each entry seen below `abs`, of any type, is
    /// appended to it in walk order. A symbolic link whose target can be resolved appears there under the path of its
    /// target, because `fs::relative` resolves links. An entry for which `fs::relative` fails is left out.
    ///
    /// The caller must have added the watch on `abs` itself first. Each directory that the kernel agrees to watch is
    /// then watched before its entries are listed, so an entry created too late for the listing is reported by the
    /// watch instead.
    void addTree(int64_t id, const std::string& abs, const std::string& rel, std::vector<std::string>* found) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::recursive_directory_iterator it(abs, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code rec;
            fs::path r = fs::relative(it->path(), fs::path(abs), rec);
            if (rec) continue;
            std::string sub = rel.empty() ? r.generic_string() : rel + "/" + r.generic_string();
            if (found) found->push_back(sub);
            std::error_code sec;
            if (!it->is_directory(sec) || it->is_symlink(sec)) continue;
            addDir(id, it->path().string(), sub);
        }
    }

    /// Stops watch `id` watching the directory at relative path `rel` and everything below it. Does nothing when
    /// `rel` is empty, so it never drops the watched path itself.
    ///
    /// It is for a directory that was renamed or moved away, which the kernel goes on reporting wherever it now is.
    /// If an `IN_MOVED_TO` record reports its new place, and comes on a wd that watch `id` still uses when `mapInotify`
    /// handles it, `mapInotify` then tries to add it again under its new path.
    void dropSubtree(int64_t id, const std::string& rel) {
        if (rel.empty()) return;
        auto w = iwatches.find(id);
        if (w == iwatches.end()) return;
        const std::string prefix = rel + "/";
        std::vector<int> keep;
        for (int wd : w->second.wds) {
            bool under = false;
            auto u = wdUses.find(wd);
            if (u != wdUses.end()) {
                for (auto& use : u->second) {
                    if (use.watchId == id && !use.rel.empty() &&
                        (use.rel == rel || use.rel.compare(0, prefix.size(), prefix) == 0)) {
                        under = true;
                        break;
                    }
                }
            }
            if (under) dropWd(id, wd, /*rmWatch=*/true);
            else keep.push_back(wd);
        }
        w->second.wds = std::move(keep);
    }

    /// Removes watch `id`'s use of `wd` from `wdUses`. When no use is left the wd is forgotten and, if `rmWatch`,
    /// removed from the kernel. The watch's own list, `InotifyWatch::wds`, is left for the caller to update.
    void dropWd(int64_t id, int wd, bool rmWatch) {
        auto it = wdUses.find(wd);
        if (it == wdUses.end()) return;
        auto& uses = it->second;
        for (size_t i = 0; i < uses.size();) {
            if (uses[i].watchId == id) uses.erase(uses.begin() + static_cast<long>(i));
            else ++i;
        }
        if (uses.empty()) {
            if (rmWatch) ::inotify_rm_watch(inotifyFd, wd);
            wdUses.erase(it);
        }
    }

    /// Appends to `out` the events that the raw record `r` stands for, and updates the watches to match it.
    ///
    /// Most records give one event for each watch that uses the wd. A queue overflow gives one Moved with no path for
    /// every watch. These give none: a record whose wd no watch uses any more; an `IN_IGNORED` record, which says
    /// that the kernel has dropped the wd, so it is forgotten here too; any other record with no bit of `kMask`; and,
    /// for a watch that uses the wd below its root, a record with no name, which is about that directory itself and
    /// which the parent directory's wd reports by name.
    ///
    /// In a recursive watch, a directory that was created or moved in is watched with its whole tree, unless the
    /// kernel refuses it or it has gone, and except in the case of a renamed directory that `addDir` describes. A
    /// Moved for every entry found in it follows its own event. A directory that was moved away or renamed is dropped
    /// with its whole tree.
    void mapInotify(const Raw& r, std::vector<WatchEvent>& out) {
        if (r.mask & IN_Q_OVERFLOW) {   // tested before the wd is looked up, because its wd is -1
            std::vector<int64_t> ids;
            for (auto& [id, w] : iwatches) ids.push_back(id);
            std::sort(ids.begin(), ids.end());
            for (int64_t id : ids) out.push_back(WatchEvent{id, 1, false, std::string()});
            return;
        }
        auto it = wdUses.find(r.wd);
        if (it == wdUses.end()) return;
        std::vector<WdUse> uses = it->second;   // a copy, because the tables change below
        if (r.mask & IN_IGNORED) {
            for (auto& u : uses) {
                auto w = iwatches.find(u.watchId);
                if (w != iwatches.end()) {
                    auto& v = w->second.wds;
                    for (size_t i = 0; i < v.size();) {
                        if (v[i] == r.wd) v.erase(v.begin() + static_cast<long>(i));
                        else ++i;
                    }
                }
            }
            wdUses.erase(r.wd);
            return;
        }
        bool rename = (r.mask & (IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_MOVED_FROM |
                                 IN_MOVED_TO)) != 0;
        bool change = (r.mask & (IN_ATTRIB | IN_MODIFY)) != 0;
        if (!rename && !change) return;
        bool self = r.name.empty();
        for (auto& u : uses) {
            auto w = iwatches.find(u.watchId);
            if (w == iwatches.end()) continue;
            if (self && !u.rel.empty()) continue;
            WatchEvent ev;
            ev.watchId = u.watchId;
            ev.kind = rename ? 1 : 0;
            std::vector<std::string> found;
            if (!self) {
                ev.hasPath = true;
                ev.path = u.rel.empty() ? r.name : u.rel + "/" + r.name;
                const bool dirRecord = w->second.recursive && (r.mask & IN_ISDIR);
                if (dirRecord && (r.mask & IN_MOVED_FROM)) dropSubtree(u.watchId, ev.path);
                if (dirRecord && (r.mask & (IN_CREATE | IN_MOVED_TO))) {
                    std::string abs = w->second.root + "/" + ev.path;
                    if (addDir(u.watchId, abs, ev.path)) addTree(u.watchId, abs, ev.path, &found);
                }
            }
            const int64_t watchId = ev.watchId;
            out.push_back(std::move(ev));
            for (auto& f : found) out.push_back(WatchEvent{watchId, 1, true, std::move(f)});
        }
    }
#endif

#if !defined(_WIN32)
    // --- Poll mode ---
    /// One watch in poll mode.
    struct PollWatch {
        std::string root;
        bool recursive = false;
        Snapshot snap;       ///< Taken by `add`, and replaced at each poll.
        bool gone = false;   ///< `stat` failed on the watched path at some poll. The watch is no longer polled.
    };
    std::mutex pMutex;
    std::map<int64_t, PollWatch> pwatches;   ///< By watch id. Guarded by `pMutex`.
    bool pollThreadStarted = false;          ///< Used on the eco thread only.

    /// Makes sure that the poll thread is running. Returns false if it cannot be started, and a later call then
    /// tries again.
    bool startPollThread() {
        if (pollThreadStarted) return true;
        try {
            std::thread([this] { pollThread(); }).detach();
        } catch (...) {
            return false;
        }
        pollThreadStarted = true;
        return true;
    }

    /// Polls for ever: sleeps for a second, then takes a new snapshot of every watch that is not finished and queues
    /// the differences from its last one. It runs on the poll thread.
    ///
    /// A snapshot is taken with `pMutex` released, so a slow walk does not hold up `add` or `remove`. A watch removed
    /// during the walk gives no events, but one removed after the comparison may still have its events queued.
    void pollThread() {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::vector<std::pair<int64_t, std::pair<std::string, bool>>> todo;
            {
                std::lock_guard<std::mutex> lk(pMutex);
                for (auto& [id, w] : pwatches)
                    if (!w.gone) todo.push_back({id, {w.root, w.recursive}});
            }
            for (auto& [id, spec] : todo) {
                Snapshot now;
                bool exists = takeSnapshot(spec.first, spec.second, now);
                std::vector<WatchEvent> evs;
                {
                    std::lock_guard<std::mutex> lk(pMutex);
                    auto it = pwatches.find(id);
                    if (it == pwatches.end()) continue;
                    Snapshot& old = it->second.snap;
                    if (!exists) {
                        // The watch is finished. Its entry stays in the table until `remove` erases it.
                        WatchEvent ev;
                        ev.watchId = id;
                        ev.kind = 1;
                        evs.push_back(ev);
                        it->second.gone = true;
                    } else {
                        for (auto& [rel, sig] : now) {
                            auto o = old.find(rel);
                            if (o == old.end() || o->second.ino != sig.ino || o->second.type != sig.type) {
                                evs.push_back(WatchEvent{id, 1, !rel.empty(), rel});   // added or replaced
                            } else if (!(o->second == sig) && sig.type != S_IFDIR) {
                                // A directory's times change when an entry is added or removed, so its own differences
                                // are not reported.
                                evs.push_back(WatchEvent{id, 0, !rel.empty(), rel});
                            }
                        }
                        for (auto& [rel, sig] : old)
                            if (!now.count(rel) && !rel.empty()) evs.push_back(WatchEvent{id, 1, true, rel});
                    }
                    old = std::move(now);
                }
                for (auto& ev : evs) {
                    Raw r;
                    r.mapped = true;
                    r.ev = std::move(ev);
                    push(std::move(r));
                }
            }
        }
    }
#endif
};

WatchService& WatchService::instance() {
    static WatchService* s = new WatchService();   // never destroyed, because the detached threads use it
    return *s;
}

WatchService::WatchService() : impl_(new Impl()) {
    impl_->sched = &Scheduler::instance();
#if defined(__linux__)
    const char* poll = std::getenv("ECO_SYSTEM_WATCH_POLL");
    impl_->pollMode = poll && *poll && std::strcmp(poll, "0") != 0;
#elif !defined(_WIN32)
    impl_->pollMode = true;
#endif
}

int64_t WatchService::add(const std::string& path, bool recursive) {
#if defined(_WIN32)
    (void)path;
    (void)recursive;
    return 0;
#else
    Impl& m = *impl_;
#if defined(__linux__)
    if (!m.pollMode) {
        if (!m.startInotify()) return 0;
        int64_t id = m.nextId++;
        m.iwatches[id] = Impl::InotifyWatch{path, recursive, {}};
        if (!m.addDir(id, path, "")) {
            m.iwatches.erase(id);
            return 0;
        }
        if (recursive) m.addTree(id, path, "", nullptr);
        return id;
    }
#endif
    Impl::PollWatch w;
    w.root = path;
    w.recursive = recursive;
    if (!takeSnapshot(path, recursive, w.snap)) return 0;
    if (!m.startPollThread()) return 0;
    int64_t id = m.nextId++;
    {
        std::lock_guard<std::mutex> lk(m.pMutex);
        m.pwatches[id] = std::move(w);
    }
    return id;
#endif
}

void WatchService::remove(int64_t id) {
#if !defined(_WIN32)
    Impl& m = *impl_;
#if defined(__linux__)
    if (!m.pollMode) {
        auto it = m.iwatches.find(id);
        if (it == m.iwatches.end()) return;
        std::vector<int> wds = it->second.wds;
        m.iwatches.erase(it);
        for (int wd : wds) m.dropWd(id, wd, /*rmWatch=*/true);
        return;
    }
#endif
    std::lock_guard<std::mutex> lk(m.pMutex);
    m.pwatches.erase(id);
#else
    (void)id;
#endif
}

void WatchService::drain(std::vector<WatchEvent>& out) {
    std::deque<Raw> raws;
    {
        std::lock_guard<std::mutex> lk(impl_->qMutex);
        raws.swap(impl_->queue);
        impl_->queued.store(0, std::memory_order_release);
    }
    for (auto& r : raws) {
        if (r.mapped) {
            out.push_back(std::move(r.ev));
            continue;
        }
#if defined(__linux__)
        impl_->mapInotify(r, out);
#endif
    }
}

bool WatchService::hasEvents() const {
    return impl_->queued.load(std::memory_order_acquire) > 0;
}

#if ECO_TEST_HOOKS
void WatchService::injectRawForTest(int wd, uint32_t mask, const std::string& name) {
    Raw r;
    r.wd = wd;
    r.mask = mask;
    r.name = name;
    impl_->push(std::move(r));
}

void WatchService::injectQueueOverflowForTest() {
#if defined(__linux__)
    injectRawForTest(-1, IN_Q_OVERFLOW, "");
#endif
}
#endif

} // namespace Eco::System::Fs
