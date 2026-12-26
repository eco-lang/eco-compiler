//===- EcoRunCacheTest.cpp - The eco-run object cache's store -------------===//
//
// eco-run keeps compiled objects on disk and runs them again in later runs. If a key left out something that changes
// an object, or a damaged file were accepted, a later run would execute the wrong machine code. These tests exercise
// the cache, `eco::run::cache`, by itself, without a compiler.
//
//   usage: eco-run-cache-test <scratch dir>
//          eco-run-cache-test --child <case> <dir>   (started by the test itself)
//
// This is a program of its own and not part of the `test` binary. It is not built on Windows. The cache's source is
// compiled into it with `ECO_RUN_CACHE_TESTING`, which adds the functions that hold back or wait for the cache's
// threads. The cases that start a child process run `/proc/self/exe`, so they pass only where that exists.
//
// It prints `PASS <case>` or `FAIL <case>: <why>` for each case, and then `<n> passed, <m> failed`. It exits with 1 if
// a case failed and with 2 if the arguments are wrong. Most cases do not check that the cache could be opened, so the
// program crashes if it could not.
//
// A case that needs files has a directory of its own under the scratch directory. Objects and facts are made-up bytes,
// not machine code. The engine key comes from the fixed values of `baseInputs`, often with the environment of this
// process in place of the fixed one. EcoRunCache.h explains the cache's terms, among them entry, engine key, keyed
// variable, last-run record and report.
//
// The groups of cases, in the order in which they run:
//
// - `keyCases`: which inputs change the engine key and the entry key, and which variables turn the cache off.
// - `headerCases`: a header that is encoded can be decoded, and eight kinds of bad header are refused.
// - `entryCases`: an entry with one bit flipped, cut short, one byte too long or of another kind is a miss and is
//   deleted.
// - `storeCases`: storing and finding entries, file permissions, symbolic links, and the writer's limits and exit.
// - `evictCases`: which files the cleaning deletes and which it keeps.
// - `recordCases`: the last-run record, the settings that changed since it, and reading ahead.
// - `raceCase`: eight caches in one directory that store, look up and clean at the same time.
// - `reviewCases`: FIFOs in place of files, an entry above the size limit, a changed environment, cleaning in a run
//   that stores nothing, the size limit over several builds, and a directory exchanged while the cache is open.
// - `configCase`: the switches and the size limit that `resolveConfig` reads.
// - `hotCases`: tier-1 objects, which are entries of a kind of their own.
// - `programCases`: the items of prepared programs.
// - `runProfileCacheCases`: how the cache reads, writes, names and deletes run profiles.
// - `runProfileLibraryCases`: the format and the merging of run profiles. These are in EcoRunProfileTest.cpp.
//
// Among what this program does not test: entries whose header names another key, except by chance (see
// `EntryWrongKeyOrKind`); `Cache::loadFailed` for an entry; `Cache::streamModule`; which files are read ahead; a cache
// on a network file system; and two processes that store in one directory at the same time.
//
//===----------------------------------------------------------------------===//

#include "EcoRunCache.h"
#include "Spawn.hpp"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/Endian.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace cache = eco::run::cache;

/// Runs the cases for the run profile's format and merging, and calls `result` with the name, the outcome and the
/// reason of each. Defined in EcoRunProfileTest.cpp.
void runProfileLibraryCases(const std::function<void(const std::string &, bool, const std::string &)> &result);
using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::Digest;
using eco::jit::LowerReason;
using eco::jit::ProgramItem;
using eco::jit::ProgramKey;
using eco::jit::UnitCacheKey;

namespace {

/// The number of cases that have passed and failed so far.
int passed = 0, failed = 0;
/// The scratch directory that the command line names. Empty in a child process.
std::string root;

/// Prints and counts the outcome of the case `name`. `why` is printed only if `ok` is false.
void result(const std::string &name, bool ok, const std::string &why = "") {
    if (ok) {
        std::printf("PASS %s\n", name.c_str());
        ++passed;
    } else {
        std::printf("FAIL %s: %s\n", name.c_str(), why.c_str());
        ++failed;
    }
    std::fflush(stdout);
}

/// Returns the path of an empty directory for the case `name`, under `root` and with mode 0700. What an earlier run
/// left there is deleted. A failure to delete it is printed and otherwise ignored.
std::string caseDir(const std::string &name) {
    const std::string d = root + "/" + name;
    std::string cmd = "rm -rf '" + d + "'";
    if (std::system(cmd.c_str()) != 0)
        std::fprintf(stderr, "cannot remove %s\n", d.c_str());
    mkdir(d.c_str(), 0700);
    chmod(d.c_str(), 0700);
    return d;
}

/// Returns fixed inputs for an engine key. They name no real build. `HotKindKeys` compares digests that depend on every
/// value here except `PATH`.
cache::EngineInputs baseInputs() {
    cache::EngineInputs in;
    in.buildId = "00112233445566778899aabbccddeeff00112233";
    in.sharedLibraryIds = {"/lib/libc.so.6:abcd", "/lib/libm.so.6:none:10:20"};
    in.llvmVersion = "24.0.0git";
    in.triple = "x86_64-unknown-linux-gnu";
    in.cpu = "x86-64-v3";
    in.features = "";
    in.loweringLines = "optLevel=2\nflavour=Jit\nunitMaxOps=1024\nfunctionSections=1\n"
                       "dataSliceGlobals=2000\njitInlineTls=1\n";
    in.codegenLines = "codegen.dwarfUnwindAlways=0\ncodegen.useInitArray=1\n"
                      "codegen.functionSections=1\nlazy-call-forms=1\n";
    in.jitLinker = "jitlink";
    in.inlineTls = true;
    in.tlsBumpState = -16;
    in.tlsRootSp = -8;
    in.environment = {"PATH=/usr/bin", "ECO_INLINE_ALLOC=1"};
    return in;
}

/// Returns the engine key for `in`. Ends the program if a variable in it turns the cache off.
cache::EngineKey keyOf(const cache::EngineInputs &in) {
    auto k = cache::computeEngineKey(in);
    if (auto *e = std::get_if<cache::EngineKey>(&k))
        return *e;
    std::fprintf(stderr, "unexpected bypass: %s\n", std::get<std::string>(k).c_str());
    std::abort();
}

/// Returns the engine key for `baseInputs` with the environment that this process has now. A cache that is to store an
/// object or a program item needs such a key, because it stores them only while the keyed variables of the process are
/// those in its engine key.
cache::EngineKey processEngine() {
    cache::EngineInputs in = baseInputs();
    in.environment = cache::processEnvironment();
    return keyOf(in);
}

/// Opens a cache in `dir` with the size limit `maxBytes` in bytes, for the program named `program`. If `engine` is
/// null, the key is that of `processEngine`. The run profile is off. If the cache cannot be opened, prints the reason
/// and returns null.
std::unique_ptr<cache::Cache> openCache(const std::string &dir, uint64_t maxBytes = 1ull << 30,
                                        const cache::EngineKey *engine = nullptr,
                                        const std::string &program = "prog") {
    cache::Config cfg;
    cfg.enabled = true;
    cfg.dir = dir;
    cfg.maxBytes = maxBytes;
    cache::EngineKey e = engine ? *engine : processEngine();
    std::string why;
    auto c = cache::Cache::open(cfg, e, "00112233445566778899aabbccddeeff00112233", program, why);
    if (!c)
        std::fprintf(stderr, "open %s: %s\n", dir.c_str(), why.c_str());
    return c;
}

/// Returns the heads of the objects of kind `kind` in the last-run record that is on disk now in the cache directory
/// `d`, in the record's order. Returns an empty list if there is no record or it cannot be decoded. If there are
/// several records, one of them is used.
///
/// `Cache::lastRunHeads` cannot be used for this: it gives the record that was found when the cache was opened, not
/// the one that the present run has written.
std::vector<std::string> recordHeads(const std::string &d, CachedKind kind) {
    std::vector<std::string> heads;
    DIR *dir = opendir((d + "/v1/last").c_str());
    if (!dir)
        return heads;
    std::string path;
    while (dirent *e = readdir(dir)) {
        const std::string n = e->d_name;
        if (n.size() > 4 && n.substr(n.size() - 4) == ".run")
            path = d + "/v1/last/" + n;
    }
    closedir(dir);
    if (path.empty())
        return heads;
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    auto r = cache::decodeLastRunRecord(ss.str());
    if (!r)
        return heads;
    for (const auto &l : r->entries)
        if (l.kind == kind)
            heads.push_back(cache::unescapeProfileHead(l.head));
    return heads;
}

/// Opens a cache in `dir` as `openCache` does, but with the run-profile mode `mode`, the input file `input`, which may
/// be empty, and the default size limit.
std::unique_ptr<cache::Cache> openProfCache(const std::string &dir,
                                            cache::RunProfileMode mode = cache::RunProfileMode::Record,
                                            const std::string &input = "",
                                            const cache::EngineKey *engine = nullptr) {
    cache::Config cfg;
    cfg.enabled = true;
    cfg.dir = dir;
    cfg.profileMode = mode;
    cfg.inputPath = input;
    cache::EngineKey e = engine ? *engine : processEngine();
    std::string why;
    auto c = cache::Cache::open(cfg, e, "00112233445566778899aabbccddeeff00112233", "prog", why);
    if (!c)
        std::fprintf(stderr, "open %s: %s\n", dir.c_str(), why.c_str());
    return c;
}

/// Returns a snapshot taken `runMs` milliseconds after `main` started, with one observation for each of `units`. Each
/// unit is a name, from which its key is made, and whether the unit was hot. Only a hot one carries its name as head.
eco::run::cache::ProfileSnapshot profSnap(std::vector<std::pair<std::string, bool>> units, uint64_t runMs = 3000) {
    eco::run::cache::ProfileSnapshot s;
    s.runMs = runMs;
    for (auto &[name, hot] : units) {
        eco::run::cache::ProfileObservation o;
        const Digest d = llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(name));
        std::copy(d.begin(), d.end(), o.key.begin());
        o.verdict = hot ? eco::run::cache::ProfileVerdict::Hot : eco::run::cache::ProfileVerdict::Seen;
        o.ord = 1;
        o.firstMs = 5;
        o.hotMs = hot ? 50 : 0;
        o.head = hot ? name : "";
        s.observations.push_back(o);
    }
    return s;
}

/// Returns the BLAKE3 digest of `s`. It serves as the content digest of a made-up unit and as a source of distinct
/// names.
Digest contentOf(const std::string &s) { return llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(s)); }

/// Returns the key under which `c` stores the made-up unit named `unit`. `why` is the reason given for looking it up.
UnitCacheKey keyFor(cache::Cache &c, const std::string &unit, LowerReason why = LowerReason::Demand,
                    CachedKind kind = CachedKind::CodeUnit) {
    UnitCacheKey k = c.key(kind, unit, why, contentOf(unit), "moduleName=eco-unit-" + unit + "\n");
    k.objectName = "eco-unit-" + unit;
    return k;
}

/// Returns `n` bytes in a fixed pattern that starts with `seed`.
std::string bytesOf(size_t n, char seed) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i)
        s[i] = (char)(seed + i * 7);
    return s;
}

/// Returns a unit that holds copies of `object` and `facts`.
CachedUnit unitOf(const std::string &object, const std::string &facts) {
    CachedUnit u;
    u.object = llvm::MemoryBuffer::getMemBufferCopy(object, "x");
    u.facts = facts;
    return u;
}

/// Returns whether there is anything at the path `p`. A symbolic link counts even if its target is missing.
bool exists(const std::string &p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

/// Tests `cond` about every 10 ms until it holds or about `ms` milliseconds have passed. Returns whether it held.
bool waitFor(const std::function<bool()> &cond, int ms) {
    for (int i = 0; i < ms / 10; ++i) {
        if (cond())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return cond();
}

/// Returns the bytes of the file `p`, or an empty string if it cannot be read.
std::string readAll(const std::string &p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Replaces whatever is at the path `p` by a new file with the content `bytes` and the mode `mode`, whatever the
/// umask. The directory must exist. Errors are ignored, so a case that depends on the file has to notice if it is
/// missing.
void writeAllTo(const std::string &p, const std::string &bytes, mode_t mode = 0600) {
    unlink(p.c_str());
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd >= 0) {
        ssize_t w = write(fd, bytes.data(), bytes.size());
        (void)w;
        close(fd);
        chmod(p.c_str(), mode);
    }
}

/// Returns the bytes of a valid entry file with the kind `kind`, the entry key `key`, and the given object and facts.
std::string entryBytes(CachedKind kind, const Digest &key, const std::string &object,
                       const std::string &facts) {
    auto h = cache::encodeHeader(kind, key, llvm::arrayRefFromStringRef(object),
                                 llvm::arrayRefFromStringRef(facts));
    return std::string(h.begin(), h.end()) + object + facts;
}

/// Writes a valid entry for `key` to where `c` looks for it, without going through the cache, and creates the
/// directory it belongs in.
void putEntry(cache::Cache &c, const UnitCacheKey &key, const std::string &object,
              const std::string &facts, mode_t mode = 0600) {
    const std::string p = c.entryPath(key.digest);
    mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
    writeAllTo(p, entryBytes(key.kind, key.digest, object, facts), mode);
}

/// Returns the names in the directory `d`, in no particular order, or an empty list if it cannot be read.
std::vector<std::string> listDir(const std::string &d) {
    std::vector<std::string> out;
    if (DIR *dir = opendir(d.c_str())) {
        while (dirent *e = readdir(dir))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, ".."))
                out.emplace_back(e->d_name);
        closedir(dir);
    }
    return out;
}

/// Returns the paths of the files in the entry directories of every build in the cache directory `dir`, whatever their
/// names.
///
/// If `bad` is not null, the paths of those that are not valid entries are added to it: the header does not decode,
/// the digest of the object and the facts is wrong, or the file is not named after the key in the header.
std::vector<std::string> entryFiles(const std::string &dir, std::vector<std::string> *bad = nullptr) {
    std::vector<std::string> out;
    for (const std::string &id : listDir(dir + "/v1")) {
        if (id == "tmp" || id == "last")
            continue;
        for (const std::string &shard : listDir(dir + "/v1/" + id)) {
            if (shard.size() != 2)
                continue;
            for (const std::string &e : listDir(dir + "/v1/" + id + "/" + shard)) {
                const std::string p = dir + "/v1/" + id + "/" + shard + "/" + e;
                out.push_back(p);
                if (bad) {
                    std::string b = readAll(p);
                    auto h = cache::decodeHeader(llvm::arrayRefFromStringRef(b), b.size());
                    bool ok = (bool)h;
                    if (!h)
                        llvm::consumeError(h.takeError());
                    else {
                        llvm::BLAKE3 p2;
                        p2.update(llvm::arrayRefFromStringRef(llvm::StringRef(b).drop_front(128)));
                        ok = p2.final() == h->payloadDigest && cache::toHex(h->key) + ".o" == e;
                    }
                    if (!ok)
                        bad->push_back(p);
                }
            }
        }
    }
    return out;
}

/// Sets the access and modification times of `p` to `secondsAgo` seconds before now, without following a symbolic
/// link.
void setMtime(const std::string &p, int64_t secondsAgo) {
    timespec ts[2];
    clock_gettime(CLOCK_REALTIME, &ts[0]);
    ts[0].tv_sec -= secondsAgo;
    ts[1] = ts[0];
    utimensat(AT_FDCWD, p.c_str(), ts, AT_SYMLINK_NOFOLLOW);
}

/// Returns the modification time of `p` in seconds since 1970, or -1 if there is nothing at `p`.
int64_t mtimeOf(const std::string &p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0 ? (int64_t)st.st_mtim.tv_sec : -1;
}

/// Runs this program as `--child <name> <dir>` and waits for it. The child has this process's environment with `env`
/// added.
///
/// Returns how it ended, and sets `ms` to the time it took in milliseconds, including its start. If it could not be
/// started, the result has neither `exited` nor `signaled` set.
Elm::platform::ChildExit runChild(const std::string &name, const std::string &dir,
                                  const std::vector<std::pair<std::string, std::string>> &env,
                                  long &ms) {
    Elm::platform::SpawnSpec spec;
    spec.program = "/proc/self/exe";
    spec.args = {"--child", name, dir};
    spec.shellKind = Elm::platform::kShellNone;
    spec.envMode = Elm::platform::kEnvMerge;
    spec.env = env;
    const auto t0 = std::chrono::steady_clock::now();
    Elm::platform::SpawnedChild c = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::Inherit, false);
    Elm::platform::ChildExit ex;
    if (c.err == 0)
        ex = Elm::platform::waitChild(c);
    ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
             .count();
    return ex;
}

// ========== Children ==========

/// Does the part of a case that needs a process of its own, and returns the exit status if it gets that far. `name`
/// says which part, and `dir` is the case's directory. Returns 2 for an unknown name.
///
/// - `drops` exits while the writer still has entries to store.
/// - `fsize` stores an entry above the process's limit on file sizes, and then passes that limit itself.
/// - `runprof-exit` exits with a run-profile snapshot that has not been written. The status is 0 if exactly one
///   snapshot was counted as dropped, and 4 otherwise.
/// - `prefetch-exit` opens a cache and exits.
int childMain(const std::string &name, const std::string &dir) {
    if (name == "drops") {
        auto c = openCache(dir);
        c->setTestHookBeforeWrite([] { std::this_thread::sleep_for(std::chrono::seconds(10)); });
        for (int i = 0; i < 100; ++i)
            c->linked(keyFor(*c, "u" + std::to_string(i)), LowerReason::Demand,
                      unitOf(bytesOf(4096, (char)i), "facts"));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));   // so that the writer has probably begun a store
        cache::Cache::processExiting();
        std::exit(0);
    }
    if (name == "fsize") {
        rlimit rl{4096, 4096};
        setrlimit(RLIMIT_FSIZE, &rl);
        auto c = openCache(dir);
        c->linked(keyFor(*c, "big"), LowerReason::Demand, unitOf(bytesOf(65536, 3), "facts"));
        c->waitIdleForTest(5000);
        // The cache's failed write must leave the default action of SIGXFSZ in place for the rest of the process. The
        // first write here is cut short at the limit, and the second raises the signal.
        const std::string p = dir + "/guest-write";
        int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        std::string big(16384, 'x');
        ssize_t w = write(fd, big.data(), big.size());
        w = write(fd, big.data(), big.size());
        (void)w;
        return 3;   // reached only if SIGXFSZ did not end the process
    }
    if (name == "runprof-exit") {
        // The writer does not write a snapshot before the reader is done, so holding the reader keeps it waiting.
        cache::Cache::setTestReaderHold([] { std::this_thread::sleep_for(std::chrono::seconds(10)); });
        auto c = openProfCache(dir);
        c->noteProfile(profSnap({{"x", true}}));
        const uint64_t pending = cache::Cache::processExiting();
        (void)pending;
        std::printf("dropped=%llu\n", (unsigned long long)c->counters().profileDropped);
        std::fflush(stdout);
        std::_Exit(c->counters().profileDropped == 1 ? 0 : 4);
    }
    if (name == "prefetch-exit") {
        auto c = openCache(dir);
        cache::Cache::processExiting();
        std::exit(0);
    }
    return 2;
}

// ========== Cases ==========

/// Checks which inputs of the engine key and the entry key count, and how the key's text is written.
void keyCases() {
    {
        // KeyTextOrderAndEscape: the lines of the text have the expected order, `PATH` is not among them, and
        // `escapeKeyValue` escapes special characters. The environments of `a` and `b` below have different keys even
        // without escaping, so they do not show that a newline in a value is escaped in the key.
        cache::EngineKey k = keyOf(baseInputs());
        const char *order[] = {"eco-run-cache-key=3\n", "eco-run-build=", "shared-libs=", "llvm=",
                               "triple=", "cpu=", "features=", "optLevel=", "codegen.dwarfUnwindAlways=",
                               "jit-linker=", "inline-tls=1", "inline-tls-offsets=-16,-8", "env:ECO_INLINE_ALLOC=1"};
        size_t at = 0;
        bool ok = true;
        std::string why;
        for (const char *o : order) {
            size_t p = k.text.find(o, at);
            if (p == std::string::npos) {
                ok = false;
                why += std::string(o) + " missing or out of order; ";
            } else {
                at = p;
            }
        }
        ok = ok && k.text.find("PATH") == std::string::npos;
        ok = ok && cache::escapeKeyValue("a\\b\nc\x01\xff") == "a\\\\b\\nc\\x01\\xff";
        cache::EngineInputs a = baseInputs(), b = baseInputs();
        a.environment = {"ECO_A=x\ny"};
        b.environment = {"ECO_A=x", "ECO_Y=1"};
        ok = ok && keyOf(a).digest != keyOf(b).digest;
        // A newline in a variable's name is escaped too. `envLines` holds the same lines as the text.
        cache::EngineInputs n = baseInputs();
        n.environment = {"ECO_A\nenv:ECO_B=1", "ECO_C=2"};
        const cache::EngineKey kn = keyOf(n);
        if (kn.text.find("env:ECO_A\\nenv:ECO_B=1\nenv:ECO_C=2\n") == std::string::npos ||
            kn.envLines != "env:ECO_A\\nenv:ECO_B=1\nenv:ECO_C=2\n") {
            ok = false;
            why += "a name with a newline is not escaped; ";
        }
        result("KeyTextOrderAndEscape", ok, why + k.text);
    }
    {
        const cache::EngineKey base = keyOf(baseInputs());
        // KeyComponent: each of these changes, made alone, changes the digest of the engine key. Each row holds a name
        // for the message and the change.
        std::vector<std::pair<std::string, std::function<void(cache::EngineInputs &)>>> rows = {
            {"eco-run-build", [](auto &i) { i.buildId += "0"; }},
            {"shared library", [](auto &i) { i.sharedLibraryIds[1] = "/lib/libm.so.6:none:10:21"; }},
            {"llvm", [](auto &i) { i.llvmVersion = "25"; }},
            {"triple", [](auto &i) { i.triple = "aarch64-apple-darwin"; }},
            {"cpu", [](auto &i) { i.cpu = "x86-64-v4"; }},
            {"features", [](auto &i) { i.features = "+avx512f"; }},
            {"optLevel", [](auto &i) { i.loweringLines.replace(9, 1, "0"); }},
            {"unitMaxOps", [](auto &i) { i.loweringLines = "optLevel=2\nflavour=Jit\nunitMaxOps=0\nfunctionSections=1\ndataSliceGlobals=2000\njitInlineTls=1\n"; }},
            {"dataSliceGlobals", [](auto &i) { i.loweringLines = "optLevel=2\nflavour=Jit\nunitMaxOps=1024\nfunctionSections=1\ndataSliceGlobals=0\njitInlineTls=1\n"; }},
            {"jitInlineTls", [](auto &i) { i.loweringLines = "optLevel=2\nflavour=Jit\nunitMaxOps=1024\nfunctionSections=1\ndataSliceGlobals=2000\njitInlineTls=0\n"; }},
            {"codegen", [](auto &i) { i.codegenLines = "codegen.dwarfUnwindAlways=1\n"; }},
            {"jit-linker", [](auto &i) { i.jitLinker = "rtdyld"; }},
            {"inline-tls", [](auto &i) { i.inlineTls = false; }},
            {"tls bump offset", [](auto &i) { i.tlsBumpState = -24; }},
            {"tls root offset", [](auto &i) { i.tlsRootSp = -32; }},
            {"keyed env value", [](auto &i) { i.environment[1] = "ECO_INLINE_ALLOC=0"; }},
            {"ECO_NEW_UNKNOWN", [](auto &i) { i.environment.push_back("ECO_NEW_UNKNOWN=1"); }},
            {"ECO_JIT_UNIT_MAX_OPS", [](auto &i) { i.environment.push_back("ECO_JIT_UNIT_MAX_OPS=0"); }},
            {"ECO_JIT_TLS", [](auto &i) { i.environment.push_back("ECO_JIT_TLS=0"); }},
            {"ECO_JIT_LINKER", [](auto &i) { i.environment.push_back("ECO_JIT_LINKER=rtdyld"); }},
            {"ECO_INLINE_BUMP_STATE", [](auto &i) { i.environment.push_back("ECO_INLINE_BUMP_STATE=0"); }},
        };
        bool ok = true;
        std::string why;
        for (auto &[name, change] : rows) {
            cache::EngineInputs in = baseInputs();
            change(in);
            if (keyOf(in).digest == base.digest) {
                ok = false;
                why += name + "; ";
            }
        }
        // The entry key depends on the kind, the content and the settings of the one lowering.
        const Digest c = contentOf("x");
        const Digest e0 = cache::entryKey(base, CachedKind::CodeUnit, c, "moduleName=a\n");
        if (e0 == cache::entryKey(base, CachedKind::DataUnit, c, "moduleName=a\n") ||
            e0 == cache::entryKey(base, CachedKind::CodeUnit, contentOf("y"), "moduleName=a\n") ||
            e0 == cache::entryKey(base, CachedKind::CodeUnit, c, "moduleName=b\n")) {
            ok = false;
            why += "entry key; ";
        }
        result("KeyComponent", ok, why);
    }
    {
        const cache::EngineKey base = keyOf(baseInputs());
        // KeyNotComponent: none of these variables, added alone, changes the digest of the engine key.
        const char *same[] = {"ECO_GC_MINOR_THREADS=3", "ECO_NURSERY_POISON=1", "ECO_RUN_CODE_SLAB_MB=1024",
                              "ECO_RUN_CACHE_MAX_SIZE=2G", "ECO_RUN_CACHE_REPORT=/x", "ECO_RUN_CACHE_SEED=1",
                              "ECO_RUN_CACHE_PRELOAD=1", "ECO_RUN_SPECULATE=plan", "ECO_RUN_UNIT_LOG=/x",
                              "ECO_JIT_EAGER=1", "ECO_LOWERING_STATS_CSV=/x", "ECO_LOWERING_TIMELINE=1",
                              "ECO_HOME=/h", "PATH=/other", "ECO_RUNNER_FLAGS=-O0", "ECO_HEAP_CONFIG=x.json",
                              "ECO_E2E_DEV_MODE=1", "ECO_RUN=/x/eco-run"};
        bool ok = true;
        std::string why;
        for (const char *v : same) {
            cache::EngineInputs in = baseInputs();
            in.environment.push_back(v);
            if (keyOf(in).digest != base.digest) {
                ok = false;
                why += std::string(v) + "; ";
            }
        }
        result("KeyNotComponent", ok, why);
    }
    {
        bool ok = true;
        std::string why;
        // KeyBypassPresence: with one of these variables set there is no engine key, and the reason names the
        // variable. An empty value and `0` count as set.
        for (const char *v : {"ECO_DUMP_LOWERED_MLIR=/x", "ECO_PAP_HISTO=", "ECO_CALL_CENSUS=0",
                              "ECO_CAP_INLINE_LIST=list.txt"}) {
            cache::EngineInputs in = baseInputs();
            in.environment.push_back(v);
            auto k = cache::computeEngineKey(in);
            const std::string name = llvm::StringRef(v).split('=').first.str();
            auto *s = std::get_if<std::string>(&k);
            if (!s || *s != name + " is set") {
                ok = false;
                why += name + "; ";
            }
        }
        result("KeyBypassPresence", ok, why);
    }
}

/// Checks the encoding and decoding of the header of an entry.
void headerCases() {
    {
        bool ok = true;
        std::string why;
        // HeaderRoundTrip: the kind, the key and both sizes come back from an encoded header, for objects of one byte
        // and of about 4096 bytes.
        for (size_t on : {1, 4095, 4096, 4097})
            for (size_t fn : {1, 300})
                for (CachedKind k : {CachedKind::CodeUnit, CachedKind::DataUnit}) {
                    const std::string o = bytesOf(on, 1), f = bytesOf(fn, 2);
                    const Digest key = contentOf(o + "k");
                    auto h = cache::encodeHeader(k, key, llvm::arrayRefFromStringRef(o),
                                                 llvm::arrayRefFromStringRef(f));
                    auto d = cache::decodeHeader(h, 128 + on + fn);
                    if (!d) {
                        why += llvm::toString(d.takeError()) + "; ";
                        ok = false;
                    } else if (d->kind != k || d->key != key || d->objectSize != on || d->factsSize != fn) {
                        ok = false;
                        why += "fields differ; ";
                    }
                }
        result("HeaderRoundTrip", ok, why);
    }
    {
        // HeaderHostile: a header with one bad field is refused although its digest is right. The header lies at the
        // very end of a readable page, so reading past it crashes. Only the refusal is checked, not its reason.
        const long page = sysconf(_SC_PAGESIZE);
        auto *mem = (uint8_t *)mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        mprotect(mem + page, page, PROT_NONE);
        uint8_t *h = mem + page - 128;
        const std::string o = bytesOf(100, 1), f = bytesOf(10, 2);
        using namespace llvm::support::endian;
        // Makes the digest of the header right again after a change.
        auto reseal = [&] {
            Digest d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(h, 96));
            std::memcpy(h + 96, d.data(), 32);
        };
        // One bad header: a name for the message, and the change that makes a good header bad.
        struct Row {
            const char *name;
            std::function<void()> patch;
        };
        std::vector<Row> rows = {
            {"objectSize 0", [&] { write64le(h + 48, 0); }},
            {"objectSize > file", [&] { write64le(h + 48, 1000); }},
            {"objectSize 2^63", [&] { write64le(h + 48, 1ull << 63); }},
            {"factsSize 0", [&] { write64le(h + 56, 0); }},
            {"factsSize 2^64-1", [&] { write64le(h + 56, UINT64_MAX); }},
            {"version 2", [&] { write32le(h + 8, 2); }},
            {"kind 0", [&] { write32le(h + 12, 0); }},
            {"kind 4", [&] { write32le(h + 12, 4); }},   // 3 is valid: `HotUnit`
        };
        bool ok = true;
        std::string why;
        for (Row &r : rows) {
            auto good = cache::encodeHeader(CachedKind::CodeUnit, contentOf("k"), llvm::arrayRefFromStringRef(o),
                                            llvm::arrayRefFromStringRef(f));
            std::memcpy(h, good.data(), 128);
            r.patch();
            reseal();
            auto d = cache::decodeHeader(llvm::ArrayRef<uint8_t>(h, 128), 128 + 100 + 10);
            if (d) {
                ok = false;
                why += std::string(r.name) + " accepted; ";
            } else {
                llvm::consumeError(d.takeError());
            }
        }
        munmap(mem, 2 * page);
        result("HeaderHostile", ok, why);
    }
}

/// Checks that a damaged entry, or one that is not what was asked for, is a miss and is deleted.
void entryCases() {
    const std::string object = bytesOf(64, 5), facts = "eco-unit-facts=1\n";
    {
        // Flips the lowest bit of each byte of an entry in turn, in the header, the object and the facts. Each such
        // file must be a miss and be deleted. The undamaged file must then be a hit.
        const std::string d = caseDir("EntryEveryByteFlip");
        auto c = openCache(d);
        UnitCacheKey k = keyFor(*c, "flip");
        const std::string good = entryBytes(k.kind, k.digest, object, facts);
        const std::string p = c->entryPath(k.digest);
        mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
        bool ok = true;
        std::string why;
        for (size_t i = 0; i < good.size(); ++i) {
            std::string bad = good;
            bad[i] ^= 0x01;
            writeAllTo(p, bad);
            if (c->lookup(k) || exists(p)) {
                ok = false;
                why += "offset " + std::to_string(i) + "; ";
                unlink(p.c_str());
            }
        }
        writeAllTo(p, good);
        ok = ok && c->lookup(k).has_value();
        result("EntryEveryByteFlip", ok, why);
    }
    {
        // Cuts an entry to every shorter length, and makes it one byte too long. Each such file must be a miss and be
        // deleted.
        const std::string d = caseDir("EntryEveryTruncation");
        auto c = openCache(d);
        UnitCacheKey k = keyFor(*c, "trunc");
        const std::string good = entryBytes(k.kind, k.digest, object, facts);
        const std::string p = c->entryPath(k.digest);
        mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
        bool ok = true;
        std::string why;
        for (size_t n = 0; n <= good.size(); ++n) {
            writeAllTo(p, n == good.size() ? good + "x" : good.substr(0, n));
            if (c->lookup(k) || exists(p)) {
                ok = false;
                why += std::to_string(n) + "; ";
                unlink(p.c_str());
            }
        }
        result("EntryEveryTruncation", ok, why);
    }
    {
        // An entry that is asked for as another kind must be a miss and be deleted.
        //
        // The first half is meant to check the same for an entry stored under the name of another key. But nothing
        // creates the directory for that name, so unless both keys begin with the same two digits the renaming fails,
        // and the lookup finds no file at all.
        const std::string d = caseDir("EntryWrongKeyOrKind");
        auto c = openCache(d);
        UnitCacheKey a = keyFor(*c, "a"), b = keyFor(*c, "b");
        putEntry(*c, a, object, facts);
        rename(c->entryPath(a.digest).c_str(), (c->entryPath(b.digest)).c_str());
        bool ok = !c->lookup(b) && !exists(c->entryPath(b.digest));
        putEntry(*c, a, object, facts);
        UnitCacheKey aData = a;
        aData.kind = CachedKind::DataUnit;
        ok = ok && !c->lookup(aData) && !exists(c->entryPath(a.digest));
        result("EntryWrongKeyOrKind", ok, "a renamed or re-kinded entry was accepted or kept");
    }
}

/// Checks storing and finding entries, which files and directories are trusted, and the limits and the exit of the
/// writer.
void storeCases() {
    const std::string facts = "eco-unit-facts=1\nbodies=0\n";
    {
        // An entry is a miss before it is stored and a hit afterwards, with the same bytes and the object's name as
        // the buffer's identifier. A hit on an entry whose modification time is two days old brings that time up to
        // date.
        const std::string d = caseDir("StoreHitMiss");
        auto c = openCache(d);
        UnitCacheKey k = keyFor(*c, "unit");
        bool ok = !c->lookup(k);
        const std::string object = bytesOf(5000, 9);
        c->linked(k, LowerReason::Demand, unitOf(object, facts));
        ok = ok && waitFor([&] { return exists(c->entryPath(k.digest)); }, 5000);
        auto hit = c->lookup(k);
        ok = ok && hit && hit->object->getBuffer() == object && hit->facts == facts &&
             hit->object->getBufferIdentifier() == "eco-unit-unit";
        setMtime(c->entryPath(k.digest), 2 * 86400);
        const int64_t old = mtimeOf(c->entryPath(k.digest));
        ok = ok && c->lookup(k).has_value();
        ok = ok && waitFor([&] { return mtimeOf(c->entryPath(k.digest)) > old + 86400; }, 5000);
        result("StoreHitMiss", ok, "store, hit or mtime refresh failed");
    }
    {
        // A unit that was looked up is not stored until `linked` is called with its object, and the miss is reported
        // with its reason. Another unit's `linked` starts the writer, so that it has a chance to store something
        // wrongly.
        const std::string d = caseDir("NoStoreWithoutLinked");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey k = keyFor(*c, "spec", LowerReason::Speculative);
        bool ok = !c->lookup(k);
        c->linked(keyFor(*c, "other"), LowerReason::Demand, std::nullopt);   // starts the writer
        c->waitIdleForTest(5000);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const std::string r = readAll(report);
        ok = ok && !exists(c->entryPath(k.digest)) && r.find("\nstore\t") == std::string::npos &&
             r.find("miss\tcode\t" + cache::toHex(k.digest) + "\tspec\tspeculative\tabsent") != std::string::npos;
        c->linked(k, LowerReason::Demand, unitOf(bytesOf(100, 1), facts));
        ok = ok && waitFor([&] { return exists(c->entryPath(k.digest)); }, 5000);
        result("NoStoreWithoutLinked", ok, r);
    }
    {
        // The object of a unit that `lookup` returned stays intact after its file has been deleted and the cache
        // destroyed.
        const std::string d = caseDir("StoreOwnedBuffers");
        std::optional<CachedUnit> hit;
        {
            auto c = openCache(d);
            UnitCacheKey k = keyFor(*c, "owned");
            putEntry(*c, k, bytesOf(3000, 4), facts);
            hit = c->lookup(k);
            unlink(c->entryPath(k.digest).c_str());
        }
        bool ok = hit && hit->object->getBuffer() == bytesOf(3000, 4);
        result("StoreOwnedBuffers", ok, "the buffer changed after unlink and drop");
    }
    {
        // A corrupt entry is deleted. But if another file has taken its name between the check and the deletion, that
        // file stays, and is a hit afterwards.
        const std::string d = caseDir("RejectDeletesOwnInode");
        auto c = openCache(d);
        UnitCacheKey k = keyFor(*c, "inode");
        const std::string good = entryBytes(k.kind, k.digest, bytesOf(50, 1), facts);
        std::string bad = good;
        bad[200 % bad.size()] ^= 1;
        const std::string p = c->entryPath(k.digest);
        putEntry(*c, k, bytesOf(50, 1), facts);
        writeAllTo(p, bad);
        bool ok = !c->lookup(k) && !exists(p);
        writeAllTo(p, bad);
        c->setTestHookBeforeUnlink([&] {
            writeAllTo(d + "/new", good);
            rename((d + "/new").c_str(), p.c_str());
        });
        ok = ok && !c->lookup(k) && exists(p);
        c->setTestHookBeforeUnlink(nullptr);
        ok = ok && c->lookup(k).has_value();
        result("RejectDeletesOwnInode", ok, "the replaced entry was deleted or the corrupt one kept");
    }
    {
        // A directory that its group or others can write to is refused, and no `v1` is created in it. A directory that
        // the cache creates itself, and `v1` in it, have mode 0700, even under a umask that would allow more.
        const std::string d = caseDir("PermDir");
        bool ok = true;
        std::string why;
        for (mode_t m : {0775, 0757}) {
            const std::string sub = d + "/m" + std::to_string(m);
            mkdir(sub.c_str(), 0700);
            chmod(sub.c_str(), m);
            cache::Config cfg;
            cfg.enabled = true;
            cfg.dir = sub;
            std::string whyNot;
            if (cache::Cache::open(cfg, keyOf(baseInputs()), "00112233445566778899", "p", whyNot) ||
                whyNot.find("not private") == std::string::npos) {
                ok = false;
                why += "mode " + std::to_string(m) + " accepted: " + whyNot + "; ";
            }
            if (exists(sub + "/v1")) {
                ok = false;
                why += "v1 created; ";
            }
        }
        const mode_t old = umask(002);
        auto c = openCache(d + "/fresh");
        umask(old);
        struct stat st;
        ok = ok && c && stat((d + "/fresh/v1").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700 &&
             stat((d + "/fresh").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700;
        result("PermDir", ok, why);
    }
    {
        // An entry that others can read is a hit. One that its group or others can write to is a miss and is deleted.
        const std::string d = caseDir("PermEntry");
        auto c = openCache(d);
        bool ok = true;
        for (mode_t m : {0644, 0664, 0666}) {
            UnitCacheKey k = keyFor(*c, "m" + std::to_string(m));
            putEntry(*c, k, bytesOf(40, 1), facts, m);
            const bool hit = c->lookup(k).has_value();
            const bool want = m == 0644;
            if (hit != want || exists(c->entryPath(k.digest)) != want)
                ok = false;
        }
        result("PermEntry", ok, "0644 must hit; 0664 and 0666 must be rejected and deleted");
    }
    {
        // A symbolic link to a valid entry is a miss. The link is deleted and its target is not.
        const std::string d = caseDir("SymlinkEntry");
        auto c = openCache(d);
        UnitCacheKey k = keyFor(*c, "link");
        const std::string target = d + "/elsewhere.o";
        writeAllTo(target, entryBytes(k.kind, k.digest, bytesOf(40, 1), facts));
        const std::string p = c->entryPath(k.digest);
        mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
        symlink(target.c_str(), p.c_str());
        bool ok = !c->lookup(k) && !exists(p) && exists(target);
        result("SymlinkEntry", ok, "the symlink was followed, kept, or its target removed");
    }
    // `privateOk` refuses another owner, and mode bits that let the group write. The owner is tested only here,
    // because the other cases create files as the user who runs them.
    result("OwnerPredicate", !cache::privateOk(1234, 040700, 1000) && cache::privateOk(1000, 040700, 1000) &&
                                 !cache::privateOk(1000, 040770, 1000) && cache::privateOk(1000, 0100644, 1000));
    {
        bool ok = true;
        // NetworkFsPredicate: `isNetworkFileSystem` accepts the first list of file system types and refuses the
        // second. A type that has its highest bit set may arrive as a negative number, so the first list is tried in
        // both forms.
        for (unsigned long t : {0x6969UL, 0x517bUL, 0xff534d42UL, 0xfe534d42UL, 0x5346414fUL, 0x73757245UL,
                                0x01021997UL, 0x65735546UL, 0x00c36400UL, 0x0bd00bd0UL, 0x47504653UL})
            ok = ok && cache::isNetworkFileSystem((long)(int32_t)(uint32_t)t) && cache::isNetworkFileSystem((long)t);
        for (unsigned long t : {0xef53UL, 0x58465342UL, 0x9123683eUL, 0x01021994UL, 0x794c7630UL})
            ok = ok && !cache::isNetworkFileSystem((long)t);
        result("NetworkFsPredicate", ok);
    }
    {
        // A process with 100 entries to store, whose writer is made to take 10 s for each, exits normally in less than
        // 5 s and leaves no invalid entry behind.
        const std::string d = caseDir("WriterDropsAtExit");
        long ms = 0;
        auto ex = runChild("drops", d, {}, ms);
        std::vector<std::string> bad;
        entryFiles(d, &bad);
        // Waiting for a single store would take 10 s, so 5 s tells the two apart and leaves a loaded machine time to
        // start the child.
        bool ok = ex.exited && ex.code == 0 && ms < 5000 && bad.empty();
        result("WriterDropsAtExit", ok, "exited " + std::to_string(ex.exited) + " code " + std::to_string(ex.code) +
                                            " after " + std::to_string(ms) + " ms, bad entries " + std::to_string(bad.size()));
    }
    {
        // 1000 units that four threads hand over at once are all stored within about 5 s, and every entry is valid.
        const std::string d = caseDir("WriterStoresSoon");
        auto c = openCache(d);
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&, t] {
                for (int i = 0; i < 250; ++i)
                    c->linked(keyFor(*c, "s" + std::to_string(t) + "-" + std::to_string(i)), LowerReason::Demand,
                              unitOf(bytesOf(4096, (char)(t + i)), facts));
            });
        for (auto &t : ts)
            t.join();
        std::vector<std::string> bad;
        bool ok = waitFor([&] { return entryFiles(d).size() == 1000; }, 5000);
        entryFiles(d, &bad);
        result("WriterStoresSoon", ok && bad.empty(), std::to_string(entryFiles(d).size()) + " entries, " +
                                                          std::to_string(bad.size()) + " bad");
    }
    {
        // While the writer is held, the cache declines an object that would take what is waiting above 256 MiB. Of
        // these seven objects of 64 MiB, at least two must be skipped.
        const std::string d = caseDir("WriterQueueBound");
        auto c = openCache(d);
        std::atomic<bool> release{false};
        c->setTestHookBeforeWrite([&] {
            while (!release.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });
        for (int i = 0; i < 7; ++i)
            c->linked(keyFor(*c, "q" + std::to_string(i)), LowerReason::Demand,
                      unitOf(std::string(64u << 20, (char)i), facts));
        const uint64_t skipped = c->counters().storeSkipped;
        release = true;
        c->waitIdleForTest(30000);
        result("WriterQueueBound", skipped >= 2, "store-skipped " + std::to_string(skipped));
    }
    {
        // In a process with a limit on file sizes, a store that passes the limit is reported as failed and leaves no
        // entry, and does not end the process. SIGXFSZ still ends it when the process passes the limit itself.
        const std::string d = caseDir("FileSizeLimit");
        const std::string report = d + "/report.tsv";
        long ms = 0;
        auto ex = runChild("fsize", d, {{"ECO_RUN_CACHE_REPORT", report}}, ms);
        const std::string r = readAll(report);
        bool ok = ex.signaled && ex.signal == SIGXFSZ && r.find("store-failed") != std::string::npos &&
                  r.find("File too large") != std::string::npos && entryFiles(d).empty();
        result("FileSizeLimit", ok, "signaled " + std::to_string(ex.signaled) + " signal " +
                                        std::to_string(ex.signal) + " exited " + std::to_string(ex.exited) +
                                        " code " + std::to_string(ex.code) + "; report: " + r);
    }
    {
        // An object larger than a quarter of the size limit is skipped.
        const std::string d = caseDir("EntryLargerThanQuarterCap");
        auto c = openCache(d, 1u << 20);
        UnitCacheKey k = keyFor(*c, "large");
        c->linked(k, LowerReason::Demand, unitOf(bytesOf(300 << 10, 1), facts));
        c->waitIdleForTest(5000);
        result("EntryLargerThanQuarterCap", c->counters().storeSkipped == 1 && !exists(c->entryPath(k.digest)));
    }
}

/// Checks what the cleaning deletes. `evictNowForTest` does all of it at once on the calling thread, so these cases do
/// not show when the writer cleans.
void evictCases() {
    const std::string facts = "eco-unit-facts=1\n";
    {
        // Four entries together pass the size limit. The oldest is kept because this run has used it, the second
        // oldest is deleted, and the other two stay.
        const std::string d = caseDir("EvictLru");
        auto c = openCache(d, 1u << 20);
        std::vector<UnitCacheKey> keys;
        for (int i = 0; i < 4; ++i) {
            keys.push_back(keyFor(*c, "lru" + std::to_string(i)));
            putEntry(*c, keys.back(), bytesOf(300 << 10, (char)i), facts);
            setMtime(c->entryPath(keys.back().digest), 1000 - i * 100);
        }
        bool ok = c->lookup(keys[0]).has_value();
        setMtime(c->entryPath(keys[0].digest), 1000);
        c->evictNowForTest();
        ok = ok && exists(c->entryPath(keys[0].digest)) && !exists(c->entryPath(keys[1].digest)) &&
             exists(c->entryPath(keys[2].digest)) && exists(c->entryPath(keys[3].digest));
        result("EvictLru", ok, "expected exactly the oldest unused entry removed");
    }
    {
        // The files of another build are deleted if its stamp is 20 minutes old and kept if it is one minute old. One
        // cleaning deletes 5000 of them, so the last of 5001 goes with the second.
        const std::string d = caseDir("EvictOtherBuilds");
        auto c = openCache(d, 1u << 30);
        const std::string old = d + "/v1/aaaaaaaaaaaaaaaa", young = d + "/v1/bbbbbbbbbbbbbbbb";
        for (const std::string &t : {old, young}) {
            mkdir(t.c_str(), 0700);
            mkdir((t + "/ab").c_str(), 0700);
        }
        for (int i = 0; i < 5001; ++i) {
            const std::string name = cache::toHex(contentOf("o" + std::to_string(i))) + ".o";
            writeAllTo(old + "/ab/" + name, "x");
        }
        writeAllTo(young + "/ab/" + cache::toHex(contentOf("y")) + ".o", "x");
        writeAllTo(old + "/stamp", "");
        writeAllTo(young + "/stamp", "");
        setMtime(old + "/stamp", 1200);
        setMtime(young + "/stamp", 60);
        c->evictNowForTest();
        const bool afterOne = exists(old) && listDir(old + "/ab").size() == 1;
        c->evictNowForTest();
        bool ok = afterOne && !exists(old) && exists(young + "/ab");
        result("EvictOtherBuilds", ok, "after one run " + std::to_string(listDir(old + "/ab").size()) + " left");
    }
    {
        // Files whose names the cache does not use stay, although they are more than a day old and the entries are over
        // the size limit, even in `v1` and in a directory for entries. So do directories with such names.
        const std::string d = caseDir("EvictOnlyOwnNames");
        auto c = openCache(d, 1u << 20);
        const std::string shard = d + "/v1/00112233445566778899aabbccddeeff00112233/ab";
        mkdir(shard.c_str(), 0700);
        const std::vector<std::string> keep = {d + "/README", d + "/x.o", d + "/v1/README", d + "/v1/x.o",
                                               shard + "/README", shard + "/x.o"};
        for (const std::string &p : keep) {
            writeAllTo(p, std::string(400 << 10, 'z'));
            setMtime(p, 100000);
        }
        mkdir((d + "/notes").c_str(), 0700);
        mkdir((d + "/v1/notes").c_str(), 0700);
        for (int i = 0; i < 4; ++i) {
            UnitCacheKey k = keyFor(*c, "own" + std::to_string(i));
            putEntry(*c, k, bytesOf(300 << 10, 1), facts);
        }
        c->evictNowForTest();
        bool ok = exists(d + "/notes") && exists(d + "/v1/notes");
        for (const std::string &p : keep)
            ok = ok && exists(p);
        result("EvictOnlyOwnNames", ok, "a foreign name was removed");
    }
    {
        // A temporary file two hours old and a last-run record 31 days old are deleted. A temporary file one minute
        // old and a record one day old stay.
        const std::string d = caseDir("EvictTmpAndLast");
        auto c = openCache(d);
        const std::string oldTmp = d + "/v1/tmp/12-0123456789abcdef.tmp", newTmp = d + "/v1/tmp/13-0123456789abcdef.tmp";
        const std::string oldRun = d + "/v1/last/" + cache::toHex(contentOf("old")) + ".run";
        const std::string newRun = d + "/v1/last/" + cache::toHex(contentOf("new")) + ".run";
        for (const std::string &p : {oldTmp, newTmp, oldRun, newRun})
            writeAllTo(p, "x");
        setMtime(oldTmp, 2 * 3600);
        setMtime(newTmp, 60);
        setMtime(oldRun, 31 * 86400);
        setMtime(newRun, 86400);
        c->evictNowForTest();
        result("EvictTmpAndLast", !exists(oldTmp) && exists(newTmp) && !exists(oldRun) && exists(newRun));
    }
}

/// Checks the last-run record and what the cache does with it when it is opened.
void recordCases() {
    {
        // A run's record lists the heads of the linked units of each kind in the order of linking. The run itself does
        // not see them through `lastRunHeads`. The next run with the same engine key does, and one with another engine
        // key does not.
        const std::string d = caseDir("LastRecordRoundTrip");
        bool ok = true;
        {
            auto c = openCache(d);
            const char *heads[] = {"main", "data0", "f", "g"};
            for (const char *h : heads) {
                const bool data = std::strcmp(h, "data0") == 0;
                c->linked(keyFor(*c, h, LowerReason::Demand, data ? CachedKind::DataUnit : CachedKind::CodeUnit),
                          LowerReason::Demand, std::nullopt);
            }
            c->waitIdleForTest(5000);
            ok = waitFor([&] { return recordHeads(d, CachedKind::CodeUnit).size() == 3; }, 3000);
            const auto heads2 = recordHeads(d, CachedKind::CodeUnit);
            ok = ok && heads2 == std::vector<std::string>{"main", "f", "g"} &&
                 recordHeads(d, CachedKind::DataUnit) == std::vector<std::string>{"data0"} &&
                 c->lastRunHeads(CachedKind::CodeUnit).empty();
        }
        {
            auto c = openCache(d);
            ok = ok && c->lastRunHeads(CachedKind::CodeUnit) == std::vector<std::string>{"main", "f", "g"};
        }
        cache::EngineInputs other = baseInputs();
        other.cpu = "znver4";
        const cache::EngineKey ok2 = keyOf(other);
        auto c2 = openCache(d, 1ull << 30, &ok2);
        ok = ok && c2->lastRunHeads(CachedKind::CodeUnit).empty();
        result("LastRecordRoundTrip", ok, "heads not in link order, or kept under another engine key");
    }
    {
        // `changedSettings` names the two lines that differ between the engine key and the one in the last-run record.
        const std::string d = caseDir("ChangedSettings");
        cache::EngineInputs a = baseInputs();
        a.loweringLines = "optLevel=0\n";
        a.environment = {"ECO_X=1"};
        const cache::EngineKey ka = keyOf(a);
        {
            auto c = openCache(d, 1ull << 30, &ka);
            c->linked(keyFor(*c, "main"), LowerReason::Demand, std::nullopt);
            c->waitIdleForTest(5000);
            waitFor([&] { return !recordHeads(d, CachedKind::CodeUnit).empty(); }, 3000);
        }
        cache::EngineInputs b = a;
        b.loweringLines = "optLevel=2\n";
        b.environment = {"ECO_X=2"};
        const cache::EngineKey kb = keyOf(b);
        auto c = openCache(d, 1ull << 30, &kb);
        bool ok = waitFor([&] { return !c->changedSettings().empty(); }, 3000);
        result("ChangedSettings", ok && c->changedSettings() == "optLevel, env:ECO_X", c->changedSettings());
    }
    {
        // With a record that names 100,000 entries whose files do not exist, the reader reports the end of its reading
        // ahead within about 10 s, and a child that opens the same cache and exits at once ends normally in less than
        // 5 s. That the exit interrupts the reading ahead is not checked.
        const std::string d = caseDir("PrefetchStops");
        const cache::EngineKey k = processEngine();
        {
            auto c = openCache(d);
            c->linked(keyFor(*c, "main"), LowerReason::Demand, std::nullopt);
            c->waitIdleForTest(5000);
            waitFor([&] { return !recordHeads(d, CachedKind::CodeUnit).empty(); }, 3000);
        }
        std::string record;
        for (const std::string &f : listDir(d + "/v1/last"))
            record = d + "/v1/last/" + f;
        std::string text = readAll(record);
        for (int i = 0; i < 100000; ++i)
            text += "code " + cache::toHex(contentOf("p" + std::to_string(i))) + " h" + std::to_string(i) + "\n";
        writeAllTo(record, text);
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        const auto t0 = std::chrono::steady_clock::now();
        auto c = openCache(d, 1ull << 30, &k);
        unsetenv("ECO_RUN_CACHE_REPORT");
        bool ok = waitFor([&] { return readAll(report).find("prefetch\t") != std::string::npos; }, 10000);
        const long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        long childMs = 0;
        auto ex = runChild("prefetch-exit", d, {}, childMs);
        ok = ok && ex.exited && ex.code == 0 && childMs < 5000;
        result("PrefetchStops", ok, "prefetch line after " + std::to_string(ms) + " ms; child " + std::to_string(childMs) + " ms");
    }
}

/// RaceSameKey: eight caches in one process store the same entry 50 times each, while four threads look it up and two
/// clean the directory. No lookup may return other bytes, and at the end there is at most one entry and no temporary
/// file.
///
/// A hit is not required, and neither is an entry: the cleaning deletes empty entry directories, and can do so between
/// the creation of one and the renaming of a file into it. The entry is far below the size limit and is never deleted
/// for that.
void raceCase() {
    const std::string d = caseDir("RaceSameKey");
    const std::string facts = "eco-unit-facts=1\n";
    std::vector<std::unique_ptr<cache::Cache>> caches;
    for (int i = 0; i < 8; ++i)
        caches.push_back(openCache(d, 1u << 20));
    UnitCacheKey k = keyFor(*caches[0], "race");
    const std::string object = bytesOf(1024, 7);
    std::atomic<bool> stop{false}, wrong{false};
    std::vector<std::thread> ts;
    for (int i = 0; i < 8; ++i)
        ts.emplace_back([&, i] {
            for (int n = 0; n < 50; ++n)
                caches[i]->linked(k, LowerReason::Demand, unitOf(object, facts));
        });
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i)
        readers.emplace_back([&, i] {
            while (!stop.load())
                if (auto h = caches[i]->lookup(k); h && (h->object->getBuffer() != object || h->facts != facts))
                    wrong = true;
        });
    for (int i = 0; i < 2; ++i)
        readers.emplace_back([&, i] {
            while (!stop.load())
                caches[6 + i]->evictNowForTest();
        });
    for (auto &t : ts)
        t.join();
    for (auto &c : caches)
        c->waitIdleForTest(30000);
    stop = true;
    for (auto &t : readers)
        t.join();
    const size_t entries = entryFiles(d).size(), tmp = listDir(d + "/v1/tmp").size();
    result("RaceSameKey", !wrong && entries <= 1 && tmp == 0,
           "wrong " + std::to_string(wrong.load()) + " entries " + std::to_string(entries) + " tmp " + std::to_string(tmp));
}

/// Runs `fn` on a thread of its own and returns whether it ended within about `ms` milliseconds.
///
/// If it did not, `unblock` is called to let it end. A thread that is still running about 2 s later is left behind,
/// and then uses whatever `fn` refers to after this function has returned.
bool finishesWithin(const std::function<void()> &fn, int ms, const std::function<void()> &unblock) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread t([fn, done] {
        fn();
        done->store(true);
    });
    const bool ok = waitFor([&] { return done->load(); }, ms);
    if (!ok) {
        unblock();
        if (!waitFor([&] { return done->load(); }, 2000)) {
            t.detach();
            return false;
        }
    }
    t.join();
    return ok;
}

/// Lets a thread that is blocked in opening the FIFO `p` for reading go on, by opening it for writing for a moment.
void unblockFifo(const std::string &p) {
    int fd = open(p.c_str(), O_WRONLY | O_NONBLOCK);
    if (fd >= 0)
        close(fd);
}

/// Checks the cache in situations that a plain run does not meet: odd files, changed settings and a changed directory.
void reviewCases() {
    const std::string facts = "eco-unit-facts=2\n";
    {
        // A FIFO at an entry's path is a miss and is deleted, and the lookup does not block on it.
        const std::string d = caseDir("EntryFifo");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey k = keyFor(*c, "fifo");
        const std::string p = c->entryPath(k.digest);
        mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
        mkfifo(p.c_str(), 0600);
        bool hit = true;
        const bool quick = finishesWithin([&] { hit = c->lookup(k).has_value(); }, 2000,
                                          [&] { unblockFifo(p); });
        const std::string r = readAll(report);
        result("EntryFifo", quick && !hit && !exists(p) &&
                                r.find("rejected:not a regular file") != std::string::npos,
               std::string(quick ? "" : "lookup blocked on the FIFO; ") + r);
    }
    {
        // With a FIFO at the path of the last-run record, opening the cache and asking for the record take less than
        // about 2 s and give no heads. `lastRunHeads` waits at most 2 s for the reader, so a reader that blocks on the
        // FIFO comes so close to the limit that this case may not notice it.
        const std::string d = caseDir("RecordFifo");
        {
            auto c = openCache(d);
            c->linked(keyFor(*c, "main"), LowerReason::Demand, std::nullopt);
            c->waitIdleForTest(5000);
            waitFor([&] { return !recordHeads(d, CachedKind::CodeUnit).empty(); }, 3000);
        }
        std::string record;
        for (const std::string &f : listDir(d + "/v1/last"))
            record = d + "/v1/last/" + f;
        unlink(record.c_str());
        mkfifo(record.c_str(), 0600);
        std::unique_ptr<cache::Cache> c;
        bool empty = false;
        const bool quick = finishesWithin(
            [&] {
                c = openCache(d);
                empty = c && c->lastRunHeads(CachedKind::CodeUnit).empty();
            },
            2000, [&] { unblockFifo(record); });
        result("RecordFifo", quick && empty, quick ? "heads from a FIFO" : "blocked on the FIFO");
    }
    {
        // An entry larger than this run's size limit is a miss, but its file stays and is a hit for a run with a larger
        // limit.
        const std::string d = caseDir("EntryAboveThisRunsCap");
        UnitCacheKey k;
        std::string p;
        {
            auto big = openCache(d, 1ull << 30);
            k = keyFor(*big, "large");
            big->linked(k, LowerReason::Demand, unitOf(bytesOf(3u << 20, 1), facts));
            big->waitIdleForTest(10000);
            p = big->entryPath(k.digest);
        }
        const bool stored = exists(p);
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto small = openCache(d, 1u << 20);
        unsetenv("ECO_RUN_CACHE_REPORT");
        const bool hit = small->lookup(k).has_value();
        auto again = openCache(d, 1ull << 30);
        const bool hitAgain = again->lookup(k).has_value();
        const std::string r = readAll(report);
        result("EntryAboveThisRunsCap", stored && !hit && exists(p) && hitAgain &&
                                            r.find("\ttoo-large\t") != std::string::npos,
               "stored " + std::to_string(stored) + " hit " + std::to_string(hit) + " kept " +
                   std::to_string(exists(p)) + " hit with the larger cap " + std::to_string(hitAgain) +
                   "; " + r);
    }
    {
        // Lowering reads the environment, so an object made after a keyed variable has changed may not be what its key
        // says. Once a store has found such a change, the rest of the run stores no object, even after the variable has
        // its old value again.
        const std::string d = caseDir("StoreSkippedAfterEnvironmentChange");
        unsetenv("ECO_INLINE_ALLOC");
        cache::EngineInputs in = baseInputs();
        in.environment = cache::processEnvironment();
        const cache::EngineKey e = keyOf(in);
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d, 1ull << 30, &e);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey before = keyFor(*c, "before"), during = keyFor(*c, "during"),
                     after = keyFor(*c, "after");
        c->linked(before, LowerReason::Demand, unitOf(bytesOf(100, 1), facts));
        setenv("ECO_INLINE_ALLOC", "0", 1);
        c->linked(during, LowerReason::Demand, unitOf(bytesOf(100, 2), facts));
        unsetenv("ECO_INLINE_ALLOC");
        c->linked(after, LowerReason::Demand, unitOf(bytesOf(100, 3), facts));
        c->waitIdleForTest(5000);
        const std::string r = readAll(report);
        result("StoreSkippedAfterEnvironmentChange",
               exists(c->entryPath(before.digest)) && !exists(c->entryPath(during.digest)) &&
                   !exists(c->entryPath(after.digest)) && c->counters().storeSkipped == 2 &&
                   r.find("store-skipped\tcode\t" + cache::toHex(during.digest) + "\tduring\t-\tenvironment changed") !=
                       std::string::npos,
               r);
    }
    {
        // A run that only has hits and stores nothing still deletes an old temporary file and the files of a build that
        // has not been used for a while. The writer does this here, not `evictNowForTest`.
        const std::string d = caseDir("CleanupWithoutStore");
        UnitCacheKey k;
        {
            auto c = openCache(d);
            k = keyFor(*c, "warm");
            putEntry(*c, k, bytesOf(100, 1), facts);
        }
        const std::string oldTmp = d + "/v1/tmp/12-0123456789abcdef.tmp";
        writeAllTo(oldTmp, "x");
        setMtime(oldTmp, 2 * 3600);
        const std::string other = d + "/v1/aaaaaaaaaaaaaaaa";
        mkdir(other.c_str(), 0700);
        mkdir((other + "/ab").c_str(), 0700);
        writeAllTo(other + "/ab/" + cache::toHex(contentOf("o")) + ".o", "x");
        writeAllTo(other + "/stamp", "");
        setMtime(other + "/stamp", 1200);
        auto c = openCache(d);
        const bool hit = c->lookup(k).has_value();
        c->linked(k, LowerReason::Demand, std::nullopt);
        const bool gone = waitFor([&] { return !exists(oldTmp) && !exists(other); }, 5000);
        result("CleanupWithoutStore", hit && gone && c->counters().stored == 0,
               "hit " + std::to_string(hit) + " tmp " + std::to_string(exists(oldTmp)) + " other tree " +
                   std::to_string(exists(other)));
    }
    {
        // The size limit covers the entries of all builds together. The other build's stamp is recent, so its files are
        // not deleted for their age, but its two oldest entries go because they are the oldest of all.
        const std::string d = caseDir("CapCountsEveryTree");
        auto c = openCache(d, 1u << 20);
        const std::string other = d + "/v1/bbbbbbbbbbbbbbbb";
        mkdir(other.c_str(), 0700);
        mkdir((other + "/cd").c_str(), 0700);
        std::vector<std::string> foreign;
        for (int i = 0; i < 3; ++i) {
            foreign.push_back(other + "/cd/" + cache::toHex(contentOf("f" + std::to_string(i))) + ".o");
            writeAllTo(foreign.back(), std::string(300 << 10, 'f'));
            setMtime(foreign.back(), 1000 - i);
        }
        writeAllTo(other + "/stamp", "");
        setMtime(other + "/stamp", 30);
        std::vector<UnitCacheKey> own;
        for (int i = 0; i < 2; ++i) {
            own.push_back(keyFor(*c, "own" + std::to_string(i)));
            putEntry(*c, own.back(), bytesOf(300 << 10, (char)i), facts);
            setMtime(c->entryPath(own.back().digest), 100);
        }
        c->evictNowForTest();
        const std::string total = std::to_string(entryFiles(d).size());
        bool ok = exists(other) && !exists(foreign[0]) && !exists(foreign[1]) && exists(foreign[2]) &&
                  exists(c->entryPath(own[0].digest)) && exists(c->entryPath(own[1].digest));
        result("CapCountsEveryTree", ok, total + " entries left");
    }
    {
        // After the cache's directory has been renamed and another one put in its place, the cache goes on using the
        // directory that it opened and checked, for storing and for looking up.
        const std::string d = caseDir("DirSwappedAfterOpen");
        const std::string cdir = d + "/c", moved = d + "/c-moved";
        auto c = openCache(cdir);
        UnitCacheKey k = keyFor(*c, "swap");
        const std::string rel = c->entryPath(k.digest).substr(cdir.size());
        rename(cdir.c_str(), moved.c_str());
        mkdir(cdir.c_str(), 0700);
        c->linked(k, LowerReason::Demand, unitOf(bytesOf(100, 1), facts));
        c->waitIdleForTest(5000);
        const bool landed = exists(moved + rel), leaked = exists(cdir + rel) || !listDir(cdir).empty();
        result("DirSwappedAfterOpen", landed && !leaked && c->lookup(k).has_value(),
               "in the checked dir " + std::to_string(landed) + ", in the swapped path " + std::to_string(leaked));
    }
}


// ========== Program items ==========

/// Returns the program key of an input file with the content `input` under the engine key `e`.
ProgramKey programKeyOf(const cache::EngineKey &e, const std::string &input) {
    return cache::computeProgramKey(e, contentOf(input), input.size());
}

/// Stores the program set of `key` in `c`: the module item with the content `module`, and then `items`, which must not
/// include the module. Waits up to about 10 s for the writer and returns the set id. Whether the items were stored is
/// not checked.
Digest storeSet(cache::Cache &c, const ProgramKey &key, const std::string &module,
                const std::vector<std::pair<ProgramItem, std::string>> &items) {
    c.store(key, ProgramItem::Module, Digest{}, module);
    const Digest set = cache::programSetId(module);
    for (const auto &[item, bytes] : items)
        c.store(key, item, set, bytes);
    c.waitIdleForTest(10000);
    return set;
}

/// Checks the program key and the storing, checking and deleting of program items.
void programCases() {
    {
        // ProgramKeyComponents: the text of the program key has the expected form. The digest changes with each of the
        // inputs of the engine key below, with the digest and the length of the input file and with the version of
        // each item, and does not change with three run-only variables.
        const cache::EngineKey e = keyOf(baseInputs());
        const ProgramKey base = programKeyOf(e, "module {}");
        bool ok = base.text.find("eco-run-program-key=1\nengine=" + e.hex() + "\ninput=") == 0 &&
                  base.text.find("\ninput-bytes=9\nitems=module:1 plan:1 facts:2 tierfacts:2 externs:1 "
                                 "manifest:2\n") != std::string::npos;
        std::string why = ok ? "" : "text: " + base.text + "; ";
        std::vector<std::pair<std::string, std::function<void(cache::EngineInputs &)>>> rows = {
            {"eco-run-build", [](auto &i) { i.buildId += "0"; }},
            {"shared library", [](auto &i) { i.sharedLibraryIds[0] += "0"; }},
            {"llvm", [](auto &i) { i.llvmVersion = "25"; }},
            {"triple", [](auto &i) { i.triple = "aarch64-apple-darwin"; }},
            {"cpu", [](auto &i) { i.cpu = "x86-64-v4"; }},
            {"features", [](auto &i) { i.features = "+avx512f"; }},
            {"lowering lines", [](auto &i) { i.loweringLines.replace(9, 1, "0"); }},
            {"codegen lines", [](auto &i) { i.codegenLines = "codegen.dwarfUnwindAlways=1\n"; }},
            {"jit-linker", [](auto &i) { i.jitLinker = "rtdyld"; }},
            {"inline-tls", [](auto &i) { i.inlineTls = false; }},
            {"tls bump offset", [](auto &i) { i.tlsBumpState = -24; }},
            {"tls root offset", [](auto &i) { i.tlsRootSp = -32; }},
            {"keyed env", [](auto &i) { i.environment.push_back("ECO_MLIR_FOLD=0"); }},
            {"ECO_JIT_UNIT_MAX_OPS", [](auto &i) { i.environment.push_back("ECO_JIT_UNIT_MAX_OPS=0"); }},
        };
        for (auto &[name, change] : rows) {
            cache::EngineInputs in = baseInputs();
            change(in);
            if (programKeyOf(keyOf(in), "module {}").digest == base.digest) {
                ok = false;
                why += name + "; ";
            }
        }
        if (programKeyOf(e, "module {} ").digest == base.digest ||
            programKeyOf(e, "module {]").digest == base.digest ||
            cache::computeProgramKey(e, contentOf("module {}"), 10).digest == base.digest) {
            ok = false;
            why += "input; ";
        }
        for (unsigned i = 0; i < eco::jit::kProgramItemCount; ++i) {
            eco::jit::ProgramItemVersions v = eco::jit::kProgramItemVersions;
            ++v[i];
            if (cache::computeProgramKey(e, contentOf("module {}"), 9, v).digest == base.digest) {
                ok = false;
                why += std::string("version of ") + eco::jit::programItemName((ProgramItem)i) + "; ";
            }
        }
        for (const char *v : {"ECO_RUN_UNIT_LOG=/x", "ECO_RUN_CACHE_PROGRAM=0", "ECO_GC_MINOR_THREADS=3"}) {
            cache::EngineInputs in = baseInputs();
            in.environment.push_back(v);
            if (programKeyOf(keyOf(in), "module {}").digest != base.digest) {
                ok = false;
                why += std::string("run-only ") + v + "; ";
            }
        }
        result("ProgramKeyComponents", ok, why);
    }
    {
        // An item of every kind is stored and read back, the module first, since its bytes give the set id that the
        // others need. `load` refuses to read the module, and program items are counted and stored apart from entries.
        const std::string d = caseDir("ProgramItemRoundTrip");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        const ProgramKey key = programKeyOf(processEngine(), "input");
        bool ok = !c->loadModule(key);
        const std::string module = bytesOf(70000, 3);
        std::vector<std::pair<ProgramItem, std::string>> items;
        for (unsigned i = 1; i < eco::jit::kProgramItemCount; ++i)
            items.push_back({(ProgramItem)i, bytesOf(100 + i, (char)i)});
        const Digest set = storeSet(*c, key, module, items);
        auto m = c->loadModule(key);
        ok = ok && m && m->bytes->getBuffer() == module && m->setId == set;
        for (const auto &[item, bytes] : items) {
            auto b = c->load(key, item, set);
            ok = ok && b && b->getBuffer() == bytes;
        }
        ok = ok && !c->load(key, ProgramItem::Module, set);
        const cache::Counters n = c->counters();
        ok = ok && n.programStored == 6 && n.programHits == 6 && n.programMisses == 1 && n.stored == 0 &&
             entryFiles(d).empty() && exists(c->programItemPath(key, ProgramItem::Plan));
        const std::string r = readAll(report);
        ok = ok && r.find("hit\tprogram-plan\t") != std::string::npos &&
             r.find("store\tprogram-module\t") != std::string::npos;
        result("ProgramItemRoundTrip", ok, r);
    }
    {
        // A module or plan that is damaged, of another kind or of another set is a miss and is deleted. The good files
        // are hits again once they are put back, and `loadFailed` then deletes the plan alone.
        const std::string d = caseDir("ProgramItemCorrupt");
        auto c = openCache(d);
        const ProgramKey key = programKeyOf(processEngine(), "corrupt");
        const std::string module = bytesOf(5000, 1);
        const Digest set = storeSet(*c, key, module, {{ProgramItem::Plan, bytesOf(300, 2)}});
        const std::string mp = c->programItemPath(key, ProgramItem::Module);
        const std::string pp = c->programItemPath(key, ProgramItem::Plan);
        const std::string goodModule = readAll(mp), goodPlan = readAll(pp);
        bool ok = !goodModule.empty() && !goodPlan.empty();
        std::string why;
        // Puts `bytes` at `path`, reads the item and records an error under `name` if it was a hit or the file is
        // still there. `isModule` chooses the module or the plan, and `asSet` is the set id to ask for the plan with.
        auto check = [&](const std::string &name, const std::string &path, const std::string &bytes, bool isModule,
                         const Digest &asSet) {
            writeAllTo(path, bytes);
            const bool hit = isModule ? c->loadModule(key).has_value() : (bool)c->load(key, ProgramItem::Plan, asSet);
            if (hit || exists(path)) {
                ok = false;
                why += name + (hit ? " hit; " : " kept; ");
            }
        };
        std::string flip = goodModule;
        flip[200] ^= 1;
        check("module payload", mp, flip, true, set);
        flip = goodModule;
        flip[20] ^= 1;
        check("module header", mp, flip, true, set);
        check("module truncated", mp, goodModule.substr(0, goodModule.size() - 1), true, set);
        flip = goodPlan;
        flip[goodPlan.size() - 2] ^= 1;   // in the trailer
        check("plan trailer", pp, flip, false, set);
        check("module of another kind", mp, goodPlan, true, set);
        check("plan of another set", pp, goodPlan, false, cache::programSetId("other"));
        writeAllTo(mp, goodModule);
        writeAllTo(pp, goodPlan);
        auto m = c->loadModule(key);
        ok = ok && m && c->load(key, ProgramItem::Plan, m->setId);
        c->loadFailed(key, ProgramItem::Plan, "decode");
        ok = ok && !exists(pp) && exists(mp);
        result("ProgramItemCorrupt", ok, why);
    }
    {
        // Two runs that store the same program at once can leave the module of one and the plan of the other. The
        // module is then a hit, and the plan is a miss and is deleted.
        const std::string d = caseDir("ProgramSetMixed");
        auto c = openCache(d);
        const ProgramKey key = programKeyOf(processEngine(), "mixed");
        storeSet(*c, key, bytesOf(1000, 1), {{ProgramItem::Plan, bytesOf(50, 1)}});
        const std::string planX = readAll(c->programItemPath(key, ProgramItem::Plan));
        storeSet(*c, key, bytesOf(1000, 2), {{ProgramItem::Plan, bytesOf(50, 2)}});
        writeAllTo(c->programItemPath(key, ProgramItem::Plan), planX);   // the first plan beside the second module
        auto m = c->loadModule(key);
        const bool planHit = m && c->load(key, ProgramItem::Plan, m->setId);
        result("ProgramSetMixed",
               m && m->bytes->getBuffer() == bytesOf(1000, 2) && !planHit &&
                   !exists(c->programItemPath(key, ProgramItem::Plan)),
               "the plan of another set was used or kept");
    }
    {
        // A symbolic link in place of the module, and a FIFO or a file that others can write to in place of the plan,
        // are misses and are deleted. The link's target stays, and the FIFO does not block the reader.
        const std::string d = caseDir("ProgramSymlinkFifoForeign");
        auto c = openCache(d);
        const ProgramKey key = programKeyOf(processEngine(), "links");
        const Digest set = storeSet(*c, key, bytesOf(1000, 1), {{ProgramItem::Plan, bytesOf(50, 1)}});
        const std::string mp = c->programItemPath(key, ProgramItem::Module);
        const std::string pp = c->programItemPath(key, ProgramItem::Plan);
        const std::string good = readAll(mp), goodPlan = readAll(pp);
        bool ok = true;
        std::string why;
        const std::string target = d + "/target";
        writeAllTo(target, good);
        unlink(mp.c_str());
        symlink(target.c_str(), mp.c_str());
        if (c->loadModule(key) || exists(mp) || !exists(target)) {
            ok = false;
            why += "symlink; ";
        }
        unlink(pp.c_str());
        mkfifo(pp.c_str(), 0600);
        bool hit = true;
        const bool quick = finishesWithin([&] { hit = (bool)c->load(key, ProgramItem::Plan, set); }, 2000,
                                          [&] { unblockFifo(pp); });
        if (!quick || hit || exists(pp)) {
            ok = false;
            why += "fifo; ";
        }
        writeAllTo(pp, goodPlan, 0622);
        if (c->load(key, ProgramItem::Plan, set) || exists(pp)) {
            ok = false;
            why += "writable by others; ";
        }
        result("ProgramSymlinkFifoForeign", ok, why);
    }
    {
        // Of five sets, the cleaning keeps the oldest, because this run has loaded it, and deletes the next oldest.
        // An entry in the same directory stays.
        const std::string d = caseDir("ProgramEviction");
        std::vector<ProgramKey> keys;
        std::string unitPath;
        {
            auto c = openCache(d);
            for (int i = 0; i < 5; ++i) {
                keys.push_back(programKeyOf(processEngine(), "set" + std::to_string(i)));
                storeSet(*c, keys.back(), bytesOf(100, (char)i), {{ProgramItem::Plan, bytesOf(10, (char)i)}});
            }
            UnitCacheKey k = keyFor(*c, "unit");
            putEntry(*c, k, bytesOf(100, 1), "eco-unit-facts=2\n");
            unitPath = c->entryPath(k.digest);
        }
        // Makes the set `i` look as if it was last used `secondsAgo` seconds ago.
        auto age = [&](cache::Cache &c, int i, int64_t secondsAgo) {
            for (ProgramItem item : {ProgramItem::Module, ProgramItem::Plan})
                setMtime(c.programItemPath(keys[i], item), secondsAgo);
            const std::string m = c.programItemPath(keys[i], ProgramItem::Module);
            setMtime(m.substr(0, m.find_last_of('/')), secondsAgo);
        };
        // Returns the path of the directory of the set `i`.
        auto setDir = [&](cache::Cache &c, int i) {
            const std::string m = c.programItemPath(keys[i], ProgramItem::Module);
            return m.substr(0, m.find_last_of('/'));
        };
        auto c = openCache(d);
        const bool loaded = c->loadModule(keys[0]).has_value();
        for (int i = 0; i < 5; ++i)
            age(*c, i, 5000 - i * 100);
        c->evictNowForTest();
        bool ok = loaded && exists(setDir(*c, 0)) && !exists(setDir(*c, 1)) && exists(setDir(*c, 2)) &&
                  exists(setDir(*c, 3)) && exists(setDir(*c, 4)) && exists(unitPath) &&
                  c->counters().programEvicted == 1;
        // A run that stores a set keeps it together with the three newest others. The oldest set, which the first
        // cleaning kept because its run had loaded it, goes now.
        auto c2 = openCache(d);
        const ProgramKey fresh = programKeyOf(processEngine(), "fresh");
        storeSet(*c2, fresh, bytesOf(100, 9), {});
        c2->evictNowForTest();
        unsigned left = 0;
        for (int i = 0; i < 5; ++i)
            left += exists(setDir(*c2, i));
        ok = ok && exists(c2->programItemPath(fresh, ProgramItem::Module)) && left == 3 && !exists(setDir(*c2, 0)) &&
             exists(unitPath);
        result("ProgramEviction", ok, "sets left " + std::to_string(left));
    }
    {
        // Once a store has found that a keyed variable changed, no more items are stored, even after the variable has
        // its old value again.
        const std::string d = caseDir("ProgramStoreAfterEnvChange");
        unsetenv("ECO_INLINE_ALLOC");
        auto c = openCache(d);
        const ProgramKey key = programKeyOf(processEngine(), "env");
        c->store(key, ProgramItem::Module, Digest{}, bytesOf(100, 1));
        setenv("ECO_INLINE_ALLOC", "0", 1);
        c->store(key, ProgramItem::Plan, cache::programSetId(bytesOf(100, 1)), bytesOf(10, 1));
        unsetenv("ECO_INLINE_ALLOC");
        c->store(key, ProgramItem::Facts, cache::programSetId(bytesOf(100, 1)), bytesOf(10, 2));
        c->waitIdleForTest(5000);
        result("ProgramStoreAfterEnvChange",
               exists(c->programItemPath(key, ProgramItem::Module)) &&
                   !exists(c->programItemPath(key, ProgramItem::Plan)) &&
                   !exists(c->programItemPath(key, ProgramItem::Facts)) && c->counters().storeSkipped == 2,
               "an item was stored after the environment changed");
    }
    {
        // ProgramOffSwitch: with `ECO_RUN_CACHE_PROGRAM=0`, `resolveConfig` turns the program items off and leaves the
        // cache on. With `1`, or without the variable, they are on.
        unsetenv("ECO_RUN_CACHE");
        setenv("ECO_RUN_CACHE_PROGRAM", "0", 1);
        cache::Config off = cache::resolveConfig("/tmp/x", false);
        setenv("ECO_RUN_CACHE_PROGRAM", "1", 1);
        cache::Config on = cache::resolveConfig("/tmp/x", false);
        unsetenv("ECO_RUN_CACHE_PROGRAM");
        cache::Config unset = cache::resolveConfig("/tmp/x", false);
        result("ProgramOffSwitch", off.enabled && !off.programEnabled && on.programEnabled && unset.programEnabled,
               "ECO_RUN_CACHE_PROGRAM");
    }
}

/// ConfigSwitches: `resolveConfig` turns the cache off, with a reason, for each of three causes, makes a relative
/// directory absolute, and reads the size limit. A size limit that it cannot use gives the default and a warning.
void configCase() {
    bool ok = true;
    std::string why;
    unsetenv("ECO_RUN_CACHE");
    unsetenv("ECO_RUN_CACHE_MAX_SIZE");
    cache::Config c = cache::resolveConfig("/tmp/x", true);
    ok = ok && !c.enabled && c.offReason == "--no-cache";
    setenv("ECO_RUN_CACHE", "0", 1);
    c = cache::resolveConfig("/tmp/x", false);
    ok = ok && !c.enabled && c.offReason == "ECO_RUN_CACHE=0";
    unsetenv("ECO_RUN_CACHE");
    c = cache::resolveConfig("", false);
    ok = ok && !c.enabled && c.offReason == "no --cache-dir";
    c = cache::resolveConfig("rel/dir", false);
    ok = ok && c.enabled && !c.dir.empty() && c.dir[0] == '/';
    // A value of `ECO_RUN_CACHE_MAX_SIZE`, the limit in bytes that it must give, and whether there must be a warning.
    struct Row {
        const char *v;
        uint64_t bytes;
        bool warn;
    } rows[] = {{"2G", 2ull << 30, false}, {"512M", 512ull << 20, false}, {"0", 1ull << 30, true}, {"abc", 1ull << 30, true}};
    for (const Row &r : rows) {
        setenv("ECO_RUN_CACHE_MAX_SIZE", r.v, 1);
        c = cache::resolveConfig("/tmp/x", false);
        if (c.maxBytes != r.bytes || c.warning.empty() != !r.warn) {
            ok = false;
            why += std::string(r.v) + "; ";
        }
    }
    unsetenv("ECO_RUN_CACHE_MAX_SIZE");
    result("ConfigSwitches", ok, why);
}

/// Checks the storing, checking and deleting of parts, the results for single fragments of a program.
void partCases() {
    using eco::jit::CachedKind;
    const CachedKind kinds[] = {CachedKind::PartSymbols, CachedKind::PartFacts, CachedKind::PartLowered};
    {
        // Each kind gives back what was stored under it, in the same run and in the next, and nothing for another kind,
        // another content or another engine key. An empty part is declined.
        const std::string d = caseDir("PartRoundTrip");
        bool ok = true;
        {
            auto c = openCache(d);
            for (unsigned i = 0; i < 3; ++i)
                c->storePart(kinds[i], contentOf("a"), bytesOf(100 + i, (char)i));
            c->storePart(kinds[0], contentOf("empty"), "");
            c->waitIdleForTest(10000);
            ok = c->counters().partStored == 3 && c->counters().storeSkipped == 1;
        }
        auto c = openCache(d);
        for (unsigned i = 0; i < 3; ++i) {
            auto b = c->loadPart(kinds[i], contentOf("a"));
            ok = ok && b && b->getBuffer() == bytesOf(100 + i, (char)i);
        }
        ok = ok && !c->loadPart(kinds[0], contentOf("b")) && !c->loadPart(kinds[0], contentOf("empty")) &&
             c->counters().partHits == 3 && c->counters().partMisses == 2 && c->counters().hits == 0 &&
             c->counters().programHits == 0;
        cache::EngineInputs in = baseInputs();
        in.cpu = "another";
        const cache::EngineKey other = keyOf(in);
        ok = ok && !openCache(d, 1ull << 30, &other)->loadPart(kinds[0], contentOf("a"));
        result("PartRoundTrip", ok);
    }
    {
        // A part that is damaged, cut off, of another kind or of another content is a miss and is deleted.
        const std::string d = caseDir("PartCorrupt");
        auto c = openCache(d);
        c->storePart(kinds[2], contentOf("a"), bytesOf(5000, 1));
        c->storePart(kinds[2], contentOf("b"), bytesOf(5000, 1));
        c->storePart(kinds[1], contentOf("a"), bytesOf(5000, 1));
        c->waitIdleForTest(10000);
        const std::string path = c->partPath(kinds[2], contentOf("a"));
        const std::string good = readAll(path);
        bool ok = !good.empty();
        std::string why;
        auto check = [&](const std::string &name, const std::string &bytes) {
            writeAllTo(path, bytes);
            const bool hit = (bool)c->loadPart(kinds[2], contentOf("a"));
            if (hit || exists(path)) {
                ok = false;
                why += name + (hit ? " hit; " : " kept; ");
            }
        };
        for (size_t at : {size_t(3), size_t(20), size_t(200), good.size() - 1}) {
            std::string flip = good;
            flip[at] ^= 1;
            check("byte " + std::to_string(at), flip);
        }
        check("cut off", good.substr(0, good.size() - 1));
        check("another content", readAll(c->partPath(kinds[2], contentOf("b"))));
        check("another kind", readAll(c->partPath(kinds[1], contentOf("a"))));
        writeAllTo(path, good);
        ok = ok && c->loadPart(kinds[2], contentOf("a"));
        result("PartCorrupt", ok, why);
    }
    {
        // Over the limit, the oldest parts go first, those that this run has used stay, and entries are not touched.
        const std::string d = caseDir("PartEviction");
        std::string unitPath;
        {
            auto c = openCache(d);
            for (int i = 0; i < 6; ++i)
                c->storePart(kinds[2], contentOf("p" + std::to_string(i)), bytesOf(200000, (char)i));
            UnitCacheKey k = keyFor(*c, "unit");
            putEntry(*c, k, bytesOf(100, 1), "eco-unit-facts=2\n");
            unitPath = c->entryPath(k.digest);
            c->waitIdleForTest(10000);
        }
        cache::Config cfg;
        cfg.enabled = true;
        cfg.dir = d;
        cfg.partsMaxBytes = 900000;
        std::string why;
        auto c = cache::Cache::open(cfg, processEngine(), "00112233445566778899aabbccddeeff00112233", "prog", why);
        bool ok = c != nullptr;
        if (ok) {
            for (int i = 0; i < 6; ++i)
                setMtime(c->partPath(kinds[2], contentOf("p" + std::to_string(i))), 5000 - i * 100);
            ok = (bool)c->loadPart(kinds[2], contentOf("p0"));
            c->evictNowForTest();
            for (int i = 0; i < 6; ++i) {
                const bool kept = exists(c->partPath(kinds[2], contentOf("p" + std::to_string(i))));
                why += kept ? "1" : "0";
            }
            // About 0.8 of 1.2 million bytes may stay: the one in use and the newest three.
            ok = ok && why == "100111" && exists(unitPath) && c->counters().partEvicted == 2;
            // This run may hand over no more than the limit.
            const uint64_t before = c->counters().storeSkipped;
            c->storePart(kinds[2], contentOf("big"), bytesOf(900001, 1));
            ok = ok && c->counters().storeSkipped == before + 1;
        }
        result("PartEviction", ok, "kept " + why);
    }
}


} // namespace

/// Checks entries for tier-1 objects. They have a kind and a key of their own, so that a unit's tier-0 and tier-1
/// objects are never taken for each other. Their kind is called `hot` in the report and the last-run record, and the
/// reason for looking one up is called `tier`.
void hotCases() {
    const std::string facts = "eco-unit-facts=1\nbodies=0\n";
    {
        // HotKindHeader: a header with the kind `HotUnit` can be decoded, and the numbers on either side of the kinds
        // of unit objects, 0 and 4, are refused because of the kind.
        bool ok = true;
        std::string why;
        const std::string o = bytesOf(300, 1), f = bytesOf(20, 2);
        const Digest key = contentOf(o + "k");
        auto h = cache::encodeHeader(CachedKind::HotUnit, key, llvm::arrayRefFromStringRef(o),
                                     llvm::arrayRefFromStringRef(f));
        auto d = cache::decodeHeader(h, 128 + o.size() + f.size());
        if (!d) {
            ok = false;
            why += llvm::toString(d.takeError()) + "; ";
        } else if (d->kind != CachedKind::HotUnit || d->key != key) {
            ok = false;
            why += "fields differ; ";
        }
        for (uint32_t bad : {0u, 4u}) {
            auto hb = cache::encodeHeader((CachedKind)bad, key, llvm::arrayRefFromStringRef(o),
                                          llvm::arrayRefFromStringRef(f));
            auto db = cache::decodeHeader(hb, 128 + o.size() + f.size());
            if (db) {
                ok = false;
                why += "kind " + std::to_string(bad) + " accepted; ";
            } else if (llvm::toString(db.takeError()).find("kind") == std::string::npos) {
                ok = false;
                why += "kind " + std::to_string(bad) + " refused for another reason; ";
            }
        }
        result("HotKindHeader", ok, why);
    }
    {
        // HotKindKeys: the three kinds give three entry keys for the same unit.
        const cache::EngineKey e = keyOf(baseInputs());
        const Digest c = contentOf("unit module text");
        const std::string lines = "moduleName=eco-unit-f\nowned=f\n";
        const std::string code = cache::toHex(cache::entryKey(e, CachedKind::CodeUnit, c, lines));
        const std::string data = cache::toHex(cache::entryKey(e, CachedKind::DataUnit, c, lines));
        const std::string hot = cache::toHex(cache::entryKey(e, CachedKind::HotUnit, c, lines));
        // The two digests written out here are the keys for `baseInputs`. If the texts of the keys change, these change
        // too, and every tier-0 entry that users have stored is no longer found.
        const bool ok = hot != code && hot != data && code != data &&
                        code == "c86f8ac12386ea33c19185b4492adcb44ae46962fee83eed7b8633d2caf479d6" &&
                        data == "87bb5f323092f44494f1c69413da070a6d5ef702cf1a20735f1174453572360a";
        result("HotKindKeys", ok, "code " + code + " data " + data + " hot " + hot);
    }
    {
        // A tier-0 entry under the key of a tier-1 object is a miss because of its kind, is reported so, and is
        // deleted.
        const std::string d = caseDir("HotKindMismatch");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey k = keyFor(*c, "f", LowerReason::TierUp, CachedKind::HotUnit);
        const std::string p = c->entryPath(k.digest);
        mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
        writeAllTo(p, entryBytes(CachedKind::CodeUnit, k.digest, bytesOf(50, 1), facts));
        bool ok = !c->lookup(k) && !exists(p);
        c->waitIdleForTest(5000);
        const std::string r = readAll(report);
        ok = ok && r.find("miss\thot\t" + cache::toHex(k.digest) + "\tf\ttier\trejected:kind") != std::string::npos;
        result("HotKindMismatch", ok, r);
    }
    {
        // A tier-1 object is stored and found again, and the tier-0 key of the same unit still finds nothing. The hit
        // is counted as a tier hit, and the report has the lines for linking, storing and finding it.
        const std::string d = caseDir("HotStoreAndHit");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey k = keyFor(*c, "f", LowerReason::TierUp, CachedKind::HotUnit);
        UnitCacheKey code = keyFor(*c, "f", LowerReason::Demand, CachedKind::CodeUnit);
        bool ok = k.digest != code.digest && !c->lookup(k);
        const std::string object = bytesOf(4000, 7);
        c->linked(k, LowerReason::TierUp, unitOf(object, facts));
        ok = ok && waitFor([&] { return exists(c->entryPath(k.digest)); }, 5000);
        c->waitIdleForTest(5000);
        auto hit = c->lookup(k);
        ok = ok && hit && hit->object->getBuffer() == object && hit->facts == facts;
        ok = ok && !c->lookup(code);
        c->linked(k, LowerReason::TierUp, std::nullopt);
        c->waitIdleForTest(5000);
        const cache::Counters n = c->counters();
        ok = ok && n.hits == 1 && n.tierHits == 1 && n.speculativeHits == 0;
        const std::string r = readAll(report), kx = cache::toHex(k.digest);
        ok = ok && r.find("linked\thot\t" + kx + "\tf\ttier\tmiss") != std::string::npos &&
             r.find("store\thot\t" + kx + "\tf\t") != std::string::npos &&
             r.find("hit\thot\t" + kx + "\tf\ttier\t") != std::string::npos &&
             r.find("linked\thot\t" + kx + "\tf\ttier\thit") != std::string::npos;
        result("HotStoreAndHit", ok, r);
    }
    {
        // EngineKeyTierUnchanged: these tiering variables do not change the engine key. Some of them change what a
        // tier-0 object holds, such as whether it counts its calls, but that shows in the entry key, which is not
        // checked here.
        cache::EngineInputs a = baseInputs();
        cache::EngineInputs b = a;
        b.environment.push_back("ECO_RUN_TIER=on");
        cache::EngineInputs c = a;
        c.environment.push_back("ECO_RUN_TIER=off");
        c.environment.push_back("ECO_RUN_TIER_HOT_MS=0");
        c.environment.push_back("ECO_RUN_TIER_TEST_SYNC=1");
        c.environment.push_back("ECO_RUN_TIER_TEST_DETECT=sample");
        bool ok = keyOf(a).digest == keyOf(b).digest && keyOf(a).digest == keyOf(c).digest;
        // The optimisation level of tier 0 is part of it.
        cache::EngineInputs o0 = a, o2 = a;
        o0.loweringLines = "optLevel=0\nflavour=Jit\n";
        o2.loweringLines = "optLevel=2\nflavour=Jit\n";
        ok = ok && keyOf(o0).digest != keyOf(o2).digest;
        result("EngineKeyTierUnchanged", ok, "a tiering variable is keyed, or the base level is not");
    }
    {
        // EngineKeyTierSwapKeyed: `ECO_RUN_TIER_SWAP` decides whether tier-0 objects hold the places at which a running
        // loop can move to a tier-1 body, so it is keyed, although other names that start with `ECO_RUN_` are not.
        cache::EngineInputs a = baseInputs();
        cache::EngineInputs off = a, lazy = a;
        off.environment.push_back("ECO_RUN_TIER_SWAP=off");
        lazy.environment.push_back("ECO_RUN_TIER_SWAP=lazy");
        const bool ok = cache::classifyEnv("ECO_RUN_TIER_SWAP") == cache::EnvClass::Keyed &&
                        cache::classifyEnv("ECO_RUN_TIER_SWAPX") == cache::EnvClass::RunOnly &&
                        keyOf(off).digest != keyOf(lazy).digest && keyOf(off).digest != keyOf(a).digest;
        result("EngineKeyTierSwapKeyed", ok, "ECO_RUN_TIER_SWAP is not keyed");
    }
    {
        // The tier-0 and the tier-1 object of one unit both appear in the last-run record, each under its kind, and
        // the next run finds both heads.
        const std::string d = caseDir("HotRecordLines");
        bool ok = true;
        const cache::EngineKey e = processEngine();
        std::string record;
        {
            auto c = openCache(d, 1ull << 30, &e);
            c->linked(keyFor(*c, "f", LowerReason::Demand, CachedKind::CodeUnit), LowerReason::Demand,
                      unitOf(bytesOf(100, 1), facts));
            UnitCacheKey hot = keyFor(*c, "f", LowerReason::TierUp, CachedKind::HotUnit);
            c->linked(hot, LowerReason::TierUp, unitOf(bytesOf(200, 2), facts));
            c->waitIdleForTest(5000);
            ok = waitFor([&] { return recordHeads(d, CachedKind::HotUnit).size() == 1; }, 3000);
            ok = ok && recordHeads(d, CachedKind::CodeUnit) == std::vector<std::string>{"f"} &&
                 recordHeads(d, CachedKind::HotUnit) == std::vector<std::string>{"f"} &&
                 recordHeads(d, CachedKind::DataUnit).empty();
            for (const std::string &f : listDir(d + "/v1/last"))
                record = readAll(d + "/v1/last/" + f);
            ok = ok && record.find("\nhot " + cache::toHex(hot.digest) + " f\n") != std::string::npos;
        }
        // That the reader has read ahead is checked, but not which files.
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c2 = openCache(d, 1ull << 30, &e);
        unsetenv("ECO_RUN_CACHE_REPORT");
        ok = ok && waitFor([&] { return readAll(report).find("prefetch\t") != std::string::npos; }, 10000);
        ok = ok && c2->lastRunHeads(CachedKind::HotUnit) == std::vector<std::string>{"f"} &&
             c2->lastRunHeads(CachedKind::CodeUnit) == std::vector<std::string>{"f"};
        result("HotRecordLines", ok, record + " / " + readAll(report));
    }
}

/// Checks how the cache reads, writes, names and deletes run profiles, and that the reader reads the old record and
/// profile before the writer replaces them.
void runProfileCacheCases() {
    namespace rp = eco::run::cache;
    // Returns the paths of the run profiles in the cache directory `d`.
    auto profFiles = [](const std::string &d) {
        std::vector<std::string> out;
        for (const std::string &f : listDir(d + "/v1/last"))
            if (f.size() > 5 && f.substr(f.size() - 5) == ".prof")
                out.push_back(d + "/v1/last/" + f);
        return out;
    };
    {
        // While the reader is held, `runProfile` returns null, `linked` and `noteProfile` together take less than
        // 100 ms, and 1.5 s later neither the last-run record nor the run profile has been written. After the reader is
        // released, both are.
        const std::string d = caseDir("ProfileReaderAsync");
        std::atomic<bool> release{false};
        rp::Cache::setTestReaderHold([&] {
            while (!release.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });
        auto c = openProfCache(d);
        const auto t0 = std::chrono::steady_clock::now();
        c->linked(keyFor(*c, "main"), LowerReason::Demand, std::nullopt);
        c->noteProfile(profSnap({{"a", true}}));
        const long noteMs = (long)std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        bool ok = c->runProfile() == nullptr && profFiles(d).empty() &&
                  recordHeads(d, CachedKind::CodeUnit).empty() && noteMs < 100;
        std::string why = c->runProfile() ? "published while held; " : "";
        why += profFiles(d).empty() ? "" : "profile written while held; ";
        why += recordHeads(d, CachedKind::CodeUnit).empty() ? "" : "record written while held; ";
        release.store(true);
        ok = ok && waitFor([&] { return c->runProfile() != nullptr; }, 3000);
        rp::Cache::setTestReaderHold(nullptr);
        ok = ok && c->flushProfileForTest(5000) && profFiles(d).size() == 1 &&
             waitFor([&] { return !recordHeads(d, CachedKind::CodeUnit).empty(); }, 3000);
        result("ProfileReaderAsync", ok, why + "note " + std::to_string(noteMs) + " ms");
    }
    {
        // `lastRunHeads` gives the record that the run found at its start, also after the run has linked a unit of its
        // own. The case waits up to about 3 s for the new record, but does not check that it was written.
        const std::string d = caseDir("RecordReadAtOpen");
        {
            auto c = openCache(d);
            c->linked(keyFor(*c, "a"), LowerReason::Demand, std::nullopt);
            c->waitIdleForTest(5000);
            waitFor([&] { return !recordHeads(d, CachedKind::CodeUnit).empty(); }, 3000);
        }
        auto c = openCache(d);
        c->linked(keyFor(*c, "b"), LowerReason::Demand, std::nullopt);
        c->waitIdleForTest(5000);
        waitFor([&] { return recordHeads(d, CachedKind::CodeUnit).size() == 1 &&
                             recordHeads(d, CachedKind::CodeUnit)[0] == "b"; }, 3000);
        const auto h = c->lastRunHeads(CachedKind::CodeUnit);
        result("RecordReadAtOpen", h == std::vector<std::string>{"a"},
               h.empty() ? "none" : h.back());
    }
    {
        // The profile of a second run is merged with that of the first. A run between them with the mode `Off` gets no
        // profile and adds nothing to the file. `seen` and `hot` have one bit for each of the last `kProfileWindowRuns`
        // runs that wrote the section, the latest being the lowest.
        const std::string d = caseDir("ProfileTwoRuns");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        bool ok = true;
        {
            auto c = openProfCache(d);
            c->noteProfile(profSnap({{"a", true}, {"b", true}}));
            ok = ok && c->flushProfileForTest(5000);
        }
        {
            auto c = openProfCache(d, rp::RunProfileMode::Off);
            ok = ok && c->runProfile() == nullptr && c->profilePath().empty();
            c->noteProfile(profSnap({{"z", true}}));
            c->waitIdleForTest(3000);
        }
        std::shared_ptr<const rp::RunProfileRead> read;
        {
            auto c = openProfCache(d);
            ok = ok && waitFor([&] { return (read = c->runProfile()) != nullptr; }, 3000);
            c->noteProfile(profSnap({{"a", true}, {"b", false}}));
            ok = ok && c->flushProfileForTest(5000);
        }
        unsetenv("ECO_RUN_CACHE_REPORT");
        const auto files = profFiles(d);
        auto p = files.size() == 1 ? rp::decodeRunProfile(readAll(files[0]))
                                   : llvm::Expected<rp::RunProfile>(llvm::createStringError(std::errc::io_error, "files"));
        std::string why;
        if (p) {
            const rp::ProfileSection *s = p->sections.empty() ? nullptr : &p->sections[0];
            ok = ok && read && read->own() && read->own()->runs == 1 && read->own()->records.size() == 2;
            ok = ok && p->sections.size() == 1 && s->runs == 2 && s->records.size() == 2;
            for (const rp::ProfileRecord &r : s->records) {
                why += r.head + ":" + std::to_string(r.seen) + "/" + std::to_string(r.hot) + " ";
                if (r.head == "a")
                    ok = ok && r.seen == 3 && r.hot == 3;
                else if (r.head == "b")   // hot only in the first run
                    ok = ok && r.seen == 3 && r.hot == 2;
                else
                    ok = false;   // "z" is from the run with the mode `Off`
            }
        } else {
            ok = false;
            why = llvm::toString(p.takeError());
        }
        const std::string r = readAll(report);
        ok = ok && r.find("runprof-write\t") != std::string::npos && r.find("runprof-read\t") != std::string::npos;
        result("ProfileTwoRuns", ok, why);
    }
    {
        // A run profile that is corrupt, that others can write to, or that is a FIFO is not used, and `ignored` holds a
        // reason. The report must have a `runprof-ignored` line for at least one of them. Whether a later write
        // replaces a refused file is not tested.
        const std::string d = caseDir("ProfileRefusedFile");
        std::string path;
        {
            auto c = openProfCache(d);
            path = c->profilePath();
            c->noteProfile(profSnap({{"a", true}}));
            c->flushProfileForTest(5000);
        }
        const std::string good = readAll(path);
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        bool ok = !good.empty();
        std::string why;
        // Opens a cache and returns whether its reader finished within about 3 s with no profile and a reason. `name`
        // is for the message.
        auto readsNothing = [&](const char *name) {
            auto c = openProfCache(d);
            std::shared_ptr<const rp::RunProfileRead> r;
            const bool joined = waitFor([&] { return (r = c->runProfile()) != nullptr; }, 3000);
            const bool none = joined && !r->profile && !r->ignored.empty();
            if (!none)
                why += std::string(name) + " used; ";
            return none;
        };
        std::string bad = good;
        bad[bad.size() / 2] ^= 1;
        writeAllTo(path, bad);
        ok = readsNothing("corrupt") && ok;
        writeAllTo(path, good);
        chmod(path.c_str(), 0622);
        ok = readsNothing("group-writable") && ok;
        unlink(path.c_str());
        mkfifo(path.c_str(), 0600);
        bool fifoOk = false;
        const bool quick = finishesWithin([&] { fifoOk = readsNothing("fifo"); }, 4000, [&] { unblockFifo(path); });
        ok = ok && quick && fifoOk;
        unlink(path.c_str());
        unsetenv("ECO_RUN_CACHE_REPORT");
        ok = ok && readAll(report).find("runprof-ignored\t") != std::string::npos;
        result("ProfileRefusedFile", ok, why + readAll(report).substr(0, 300));
    }
    {
        // A process that exits with a snapshot still to be written ends in less than 5 s, although its reader is held
        // for 10 s, counts the snapshot as dropped and leaves no profile.
        const std::string d = caseDir("ProfileExitDrops");
        long ms = 0;
        auto ex = runChild("runprof-exit", d, {}, ms);
        result("ProfileExitDrops", ex.exited && ex.code == 0 && ms < 5000 && profFiles(d).empty(),
               "code " + std::to_string(ex.code) + ", " + std::to_string(ms) + " ms");
    }
    {
        // Two input files have different profiles, and two spellings of one path have the same. Without an input file
        // the name is a digest of the current directory and the program's name, as for the last-run record.
        const std::string d = caseDir("ProfileIdInput");
        mkdir((d + "/a").c_str(), 0700);
        mkdir((d + "/b").c_str(), 0700);
        writeAllTo(d + "/a/main.mlir", "x");
        writeAllTo(d + "/b/main.mlir", "y");
        std::string pa, pb, pn, pa2;
        {
            auto c = openProfCache(d, rp::RunProfileMode::Record, d + "/a/main.mlir");
            pa = c->profilePath();
        }
        {
            auto c = openProfCache(d, rp::RunProfileMode::Record, d + "/a/../a/main.mlir");
            pa2 = c->profilePath();
        }
        {
            auto c = openProfCache(d, rp::RunProfileMode::Record, d + "/b/main.mlir");
            pb = c->profilePath();
        }
        {
            auto c = openProfCache(d, rp::RunProfileMode::Record, "");
            pn = c->profilePath();
        }
        const std::string recId = cache::toHex(llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(
            std::string(std::filesystem::current_path().string()) + "\nprog")));
        result("ProfileIdInput", pa == pa2 && pa != pb && pn.find(recId + ".prof") != std::string::npos,
               pa + " " + pa2 + " " + pb + " " + pn);
    }
    {
        // Of 40 run profiles, the one that is 31 days old is deleted, and then all but `kProfileFilesMax` of the rest.
        // The newest is among those kept.
        const std::string d = caseDir("ProfileCleanup");
        auto c = openProfCache(d);
        const std::string last = d + "/v1/last/";
        for (int i = 0; i < 40; ++i) {
            const std::string p = last + cache::toHex(contentOf("p" + std::to_string(i))) + ".prof";
            writeAllTo(p, "x");
            setMtime(p, i == 0 ? 31 * 86400 : 100 + i);
        }
        c->evictNowForTest();
        size_t n = 0;
        bool oldGone = !exists(last + cache::toHex(contentOf("p0")) + ".prof");
        bool newestKept = exists(last + cache::toHex(contentOf("p1")) + ".prof");
        for (const std::string &f : listDir(d + "/v1/last"))
            n += f.size() > 5 && f.substr(f.size() - 5) == ".prof";
        result("ProfileCleanup", n == rp::kProfileFilesMax && oldGone && newestKept,
               std::to_string(n) + " files");
    }
}

/// Runs all the cases, or in a child process the part of a case that the arguments name. The report is turned off at
/// first, so that only the cases that ask for one write to it.
int main(int argc, char **argv) {
    if (argc == 4 && std::strcmp(argv[1], "--child") == 0)
        return childMain(argv[2], argv[3]);
    if (argc != 2) {
        std::fprintf(stderr, "usage: eco-run-cache-test <scratch dir>\n");
        return 2;
    }
    root = argv[1];
    unsetenv("ECO_RUN_CACHE_REPORT");
    keyCases();
    headerCases();
    entryCases();
    storeCases();
    evictCases();
    recordCases();
    raceCase();
    reviewCases();
    configCase();
    hotCases();
    programCases();
    partCases();
    runProfileCacheCases();
    runProfileLibraryCases(result);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
