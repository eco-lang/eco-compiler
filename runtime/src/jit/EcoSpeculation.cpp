//===- EcoSpeculation.cpp - Speculative lowering: policy, budgets, priority =//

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
unsigned availableCpus();   // GCHelperPool.hpp
}

namespace eco::jit {

namespace {

// Reads the first unsigned number of the file `path`; false if it holds none
// (for example "max").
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
// Returns the whole file `path`, or "" if it cannot be read.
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
    // The cgroup v2 line is "0::<path>".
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
    // Half of the other threads (SP-4, step 9: with all of them, T - 1, the demand thread
    // lowered at about twice the time per op on Bench at -O2; Risks row 7's fallback).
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
    // The process's own cgroup v2 and every cgroup above it (cgroup v1 is not read).
    avail = std::min(avail, cgroupMemoryHeadroom("/sys/fs/cgroup", readText("/proc/self/cgroup")));
    return avail;
#else
    return UINT64_MAX;
#endif
}

void setSpeculativePriority() {
#if defined(__linux__)
    // Relative to the thread's own nice (inherited from the process), so a
    // speculative thread is always below thread 0 and the mutator, also under
    // `nice` or with CAP_SYS_NICE (06 review S5). Best effort: a failure
    // leaves the thread at the process's priority.
    const id_t tid = (id_t)syscall(SYS_gettid);
    errno = 0;
    const int current = getpriority(PRIO_PROCESS, tid);
    if (current == -1 && errno != 0)
        return;
    (void)setpriority(PRIO_PROCESS, tid, std::min(19, current + kSpeculativeNice));
#endif
}

} // namespace eco::jit
