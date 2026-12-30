#include "EcoSpeculation.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Elm::gc {
unsigned availableCpus();   // Its contract is in allocator/GCHelperPool.hpp.
}

namespace eco::jit {

namespace {

/// Reads the unsigned number at the start of the file `path` into `out`. Returns
/// false and leaves `out` unchanged if the file cannot be read or does not start
/// with a number, as when it holds `max`.
bool readNumber(const std::string &path, uint64_t &out) {
    FILE *f = std::fopen(path.c_str(), "r");
    if (!f)
        return false;
    unsigned long long v = 0;
    const bool ok = std::fscanf(f, "%llu", &v) == 1;
    std::fclose(f);
    if (ok)
        out = (uint64_t)v;
    return ok;
}

#if defined(__linux__)
/// Returns the contents of the file `path`, or an empty string if it cannot be
/// opened. A read error ends the text early. `path` must not be null.
std::string readText(const char *path) {
    std::string text;
    if (FILE *f = std::fopen(path, "r")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
            text.append(buf, n);
        std::fclose(f);
    }
    return text;
}
#endif

} // namespace

uint64_t cgroupMemoryHeadroom(const std::string &cgroupRoot, const std::string &procSelfCgroup) {
    std::string path;
    bool found = false;
    size_t start = 0;
    while (start < procSelfCgroup.size()) {
        size_t end = procSelfCgroup.find('\n', start);
        if (end == std::string::npos)
            end = procSelfCgroup.size();
        if (procSelfCgroup.compare(start, 3, "0::") == 0) {
            path = procSelfCgroup.substr(start + 3, end - start - 3);
            found = true;
            break;
        }
        start = end + 1;
    }
    if (!found || path.empty() || path[0] != '/')
        return UINT64_MAX;
    uint64_t headroom = UINT64_MAX;
    for (;;) {
        const std::string dir = cgroupRoot + (path == "/" ? std::string() : path);
        uint64_t max = 0, current = 0;
        if (readNumber(dir + "/memory.max", max) && readNumber(dir + "/memory.current", current))
            headroom = std::min(headroom, max > current ? max - current : 0);
        if (path == "/")
            break;
        const size_t slash = path.find_last_of('/');
        path = slash == 0 ? std::string("/") : path.substr(0, slash);
    }
    return headroom;
}

SpeculatePolicy resolveSpeculatePolicy(SpeculatePolicy requested, bool lazy, unsigned threads,
                                       std::string &error) {
    SpeculatePolicy p = requested;
    if (p == SpeculatePolicy::Default) {
        if (const char *v = std::getenv("ECO_RUN_SPECULATE")) {
            if (!parseSpeculatePolicy(v, p)) {
                error = std::string("ECO_RUN_SPECULATE: expected off, plan or refs, got '") + v + "'";
                return SpeculatePolicy::Off;
            }
        } else {
            p = kDefaultSpeculatePolicy;
        }
    }
    if (speculativeThreadCount(threads, lazy, p) == 0)
        return SpeculatePolicy::Off;
    return p;
}

unsigned speculativeThreadCount(unsigned threads, bool lazy, SpeculatePolicy policy) {
    if (!lazy || policy == SpeculatePolicy::Off || policy == SpeculatePolicy::Default ||
        threads < 2)
        return 0;
    // Only half, because the speculative threads compete with thread 0, which
    // compiles for first calls while the program waits.
    return std::min(std::max(1u, (threads - 1) / 2), availableCpuCount() - 1);
}

unsigned availableCpuCount() { return std::max(1u, Elm::gc::availableCpus()); }

uint64_t availableMemoryBytes() {
#if defined(__linux__)
    uint64_t avail = UINT64_MAX;
    if (FILE *f = std::fopen("/proc/meminfo", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
                avail = (uint64_t)kb * 1024;
                break;
            }
        }
        std::fclose(f);
    }
    avail = std::min(avail, cgroupMemoryHeadroom("/sys/fs/cgroup", readText("/proc/self/cgroup")));
    return avail;
#else
    return UINT64_MAX;
#endif
}

void setSpeculativePriority() {
#if defined(__linux__)
    // Linux keeps a nice value for each thread, and these calls take a thread id.
    const id_t tid = (id_t)syscall(SYS_gettid);
    // -1 is also a valid nice value, so only `errno` tells a failure.
    errno = 0;
    const int current = getpriority(PRIO_PROCESS, tid);
    if (current == -1 && errno != 0)
        return;
    (void)setpriority(PRIO_PROCESS, tid, std::min(19, current + kSpeculativeNice));
#endif
}

} // namespace eco::jit
