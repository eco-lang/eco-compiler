//===- EcoRunCacheTest.cpp - The eco-run object cache's store -------------===//
//
// Unit tests of eco::run::cache (plans/eco-run-jit-13-warm-start-cache.md, "Tests", JITC_001
// and JITC_003): the key, the entry format and its verification, permissions, the writer
// thread and its exit rule, eviction, the last-run record and prefetch, races between caches.
// Objects and facts are synthetic bytes.
//
//   usage: eco-run-cache-test <scratch dir>
//          eco-run-cache-test --child <case> <dir>   (started by the test itself)
//
// Prints PASS <case> or FAIL <case>: <why>, then "<n> passed, <m> failed"; exits 1 if m > 0.
// Children are started with Elm::platform::spawnChild on /proc/self/exe (SYS_007, SYS_008).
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

// EcoRunProfileTest.cpp: the file library's cases.
void runProfileLibraryCases(const std::function<void(const std::string &, bool, const std::string &)> &result);
using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::Digest;
using eco::jit::LowerReason;
using eco::jit::ProgramItem;
using eco::jit::ProgramKey;
using eco::jit::UnitCacheKey;

namespace {

int passed = 0, failed = 0;
std::string root;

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

// A fresh directory for one case, mode 0700.
std::string caseDir(const std::string &name) {
    const std::string d = root + "/" + name;
    std::string cmd = "rm -rf '" + d + "'";
    if (std::system(cmd.c_str()) != 0)
        std::fprintf(stderr, "cannot remove %s\n", d.c_str());
    mkdir(d.c_str(), 0700);
    chmod(d.c_str(), 0700);
    return d;
}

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

cache::EngineKey keyOf(const cache::EngineInputs &in) {
    auto k = cache::computeEngineKey(in);
    if (auto *e = std::get_if<cache::EngineKey>(&k))
        return *e;
    std::fprintf(stderr, "unexpected bypass: %s\n", std::get<std::string>(k).c_str());
    std::abort();
}

// The engine key of a cache this process opens to store in: its environment is the process's,
// as eco-run's is, because the cache stores only while the keyed environment is unchanged (13
// review K2).
cache::EngineKey processEngine() {
    cache::EngineInputs in = baseInputs();
    in.environment = cache::processEnvironment();
    return keyOf(in);
}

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

// The heads of `kind` in the last-run record file under <d>/v1/last (decoded from the file, as a
// later run reads it): the writer's lines of this run, which `lastRunHeads` never returns (it
// serves the record read at the cache's opening, jit-runtime-opt 02 Design 6).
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

Digest contentOf(const std::string &s) { return llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(s)); }

UnitCacheKey keyFor(cache::Cache &c, const std::string &unit, LowerReason why = LowerReason::Demand,
                    CachedKind kind = CachedKind::CodeUnit) {
    UnitCacheKey k = c.key(kind, unit, why, contentOf(unit), "moduleName=eco-unit-" + unit + "\n");
    k.objectName = "eco-unit-" + unit;
    return k;
}

std::string bytesOf(size_t n, char seed) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i)
        s[i] = (char)(seed + i * 7);
    return s;
}

CachedUnit unitOf(const std::string &object, const std::string &facts) {
    CachedUnit u;
    u.object = llvm::MemoryBuffer::getMemBufferCopy(object, "x");
    u.facts = facts;
    return u;
}

bool exists(const std::string &p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

bool waitFor(const std::function<bool()> &cond, int ms) {
    for (int i = 0; i < ms / 10; ++i) {
        if (cond())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return cond();
}

std::string readAll(const std::string &p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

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

// The bytes of an entry file for `key`.
std::string entryBytes(CachedKind kind, const Digest &key, const std::string &object,
                       const std::string &facts) {
    auto h = cache::encodeHeader(kind, key, llvm::arrayRefFromStringRef(object),
                                 llvm::arrayRefFromStringRef(facts));
    return std::string(h.begin(), h.end()) + object + facts;
}

// Writes a valid entry for `key` directly at `c`'s path.
void putEntry(cache::Cache &c, const UnitCacheKey &key, const std::string &object,
              const std::string &facts, mode_t mode = 0600) {
    const std::string p = c.entryPath(key.digest);
    mkdir(p.substr(0, p.find_last_of('/')).c_str(), 0700);
    writeAllTo(p, entryBytes(key.kind, key.digest, object, facts), mode);
}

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

// Every entry file under <dir>/v1/*/??/ ; with `bad` the ones that do not verify.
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

void setMtime(const std::string &p, int64_t secondsAgo) {
    timespec ts[2];
    clock_gettime(CLOCK_REALTIME, &ts[0]);
    ts[0].tv_sec -= secondsAgo;
    ts[1] = ts[0];
    utimensat(AT_FDCWD, p.c_str(), ts, AT_SYMLINK_NOFOLLOW);
}

int64_t mtimeOf(const std::string &p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0 ? (int64_t)st.st_mtim.tv_sec : -1;
}

// Starts this binary as `--child <name> <dir>` with `env` added; returns how it ended and the
// wall time in ms.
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

int childMain(const std::string &name, const std::string &dir) {
    if (name == "drops") {
        auto c = openCache(dir);
        c->setTestHookBeforeWrite([] { std::this_thread::sleep_for(std::chrono::seconds(10)); });
        for (int i = 0; i < 100; ++i)
            c->linked(keyFor(*c, "u" + std::to_string(i)), LowerReason::Demand,
                      unitOf(bytesOf(4096, (char)i), "facts"));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));   // the writer is in a write
        cache::Cache::processExiting();
        std::exit(0);
    }
    if (name == "fsize") {
        rlimit rl{4096, 4096};
        setrlimit(RLIMIT_FSIZE, &rl);
        auto c = openCache(dir);
        c->linked(keyFor(*c, "big"), LowerReason::Demand, unitOf(bytesOf(65536, 3), "facts"));
        c->waitIdleForTest(5000);
        // The guest's own write past the limit: SIGXFSZ's default action ends the process.
        const std::string p = dir + "/guest-write";
        int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        std::string big(16384, 'x');
        ssize_t w = write(fd, big.data(), big.size());
        w = write(fd, big.data(), big.size());
        (void)w;
        return 3;   // not reached when SIGXFSZ ends the process
    }
    if (name == "runprof-exit") {
        // A snapshot noted while the reader is held (so the writer cannot write it), then the
        // exit: nothing waits, the snapshot is dropped, no profile file appears.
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

void keyCases() {
    {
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
        // A name holding a newline is escaped like a value (13 review K9): the text has one line
        // per variable, and the env lines are the key's envLines.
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
        // Entry keys: kind, content and request lines.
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

void headerCases() {
    {
        bool ok = true;
        std::string why;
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
        // The header copied to the end of a page followed by a PROT_NONE page.
        const long page = sysconf(_SC_PAGESIZE);
        auto *mem = (uint8_t *)mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        mprotect(mem + page, page, PROT_NONE);
        uint8_t *h = mem + page - 128;
        const std::string o = bytesOf(100, 1), f = bytesOf(10, 2);
        using namespace llvm::support::endian;
        auto reseal = [&] {
            Digest d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(h, 96));
            std::memcpy(h + 96, d.data(), 32);
        };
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
            {"kind 4", [&] { write32le(h + 12, 4); }},   // 3 is the hot kind (HotKindHeader)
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

void entryCases() {
    const std::string object = bytesOf(64, 5), facts = "eco-unit-facts=1\n";
    {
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

void storeCases() {
    const std::string facts = "eco-unit-facts=1\nbodies=0\n";
    {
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
        const std::string d = caseDir("NoStoreWithoutLinked");
        const std::string report = d + "/report.tsv";
        setenv("ECO_RUN_CACHE_REPORT", report.c_str(), 1);
        auto c = openCache(d);
        unsetenv("ECO_RUN_CACHE_REPORT");
        UnitCacheKey k = keyFor(*c, "spec", LowerReason::Speculative);
        bool ok = !c->lookup(k);
        c->linked(keyFor(*c, "other"), LowerReason::Demand, std::nullopt);   // wakes the writer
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
    result("OwnerPredicate", !cache::privateOk(1234, 040700, 1000) && cache::privateOk(1000, 040700, 1000) &&
                                 !cache::privateOk(1000, 040770, 1000) && cache::privateOk(1000, 0100644, 1000));
    {
        bool ok = true;
        for (unsigned long t : {0x6969UL, 0x517bUL, 0xff534d42UL, 0xfe534d42UL, 0x5346414fUL, 0x73757245UL,
                                0x01021997UL, 0x65735546UL, 0x00c36400UL, 0x0bd00bd0UL, 0x47504653UL})
            ok = ok && cache::isNetworkFileSystem((long)(int32_t)(uint32_t)t) && cache::isNetworkFileSystem((long)t);
        for (unsigned long t : {0xef53UL, 0x58465342UL, 0x9123683eUL, 0x01021994UL, 0x794c7630UL})
            ok = ok && !cache::isNetworkFileSystem((long)t);
        result("NetworkFsPredicate", ok);
    }
    {
        const std::string d = caseDir("WriterDropsAtExit");
        long ms = 0;
        auto ex = runChild("drops", d, {}, ms);
        std::vector<std::string> bad;
        entryFiles(d, &bad);
        // 5 s, not tight: the writer's hook stalls for 10 s, so a waited-for write shows as >= 10 s
        // while a loaded host can still take a second or more to spawn and reap the child.
        bool ok = ex.exited && ex.code == 0 && ms < 5000 && bad.empty();
        result("WriterDropsAtExit", ok, "exited " + std::to_string(ex.exited) + " code " + std::to_string(ex.code) +
                                            " after " + std::to_string(ms) + " ms, bad entries " + std::to_string(bad.size()));
    }
    {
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
        const std::string d = caseDir("EntryLargerThanQuarterCap");
        auto c = openCache(d, 1u << 20);
        UnitCacheKey k = keyFor(*c, "large");
        c->linked(k, LowerReason::Demand, unitOf(bytesOf(300 << 10, 1), facts));
        c->waitIdleForTest(5000);
        result("EntryLargerThanQuarterCap", c->counters().storeSkipped == 1 && !exists(c->entryPath(k.digest)));
    }
}

void evictCases() {
    const std::string facts = "eco-unit-facts=1\n";
    {
        const std::string d = caseDir("EvictLru");
        auto c = openCache(d, 1u << 20);
        std::vector<UnitCacheKey> keys;
        for (int i = 0; i < 4; ++i) {
            keys.push_back(keyFor(*c, "lru" + std::to_string(i)));
            putEntry(*c, keys.back(), bytesOf(300 << 10, (char)i), facts);
            setMtime(c->entryPath(keys.back().digest), 1000 - i * 100);   // 0 oldest
        }
        bool ok = c->lookup(keys[0]).has_value();   // used in this run: never evicted
        setMtime(c->entryPath(keys[0].digest), 1000);
        c->evictNowForTest();
        ok = ok && exists(c->entryPath(keys[0].digest)) && !exists(c->entryPath(keys[1].digest)) &&
             exists(c->entryPath(keys[2].digest)) && exists(c->entryPath(keys[3].digest));
        result("EvictLru", ok, "expected exactly the oldest unused entry removed");
    }
    {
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

void recordCases() {
    {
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
                 c->lastRunHeads(CachedKind::CodeUnit).empty();   // the record read at open: none
        }
        {
            // A second run with the same engine key reads the first run's record at open.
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
        const std::string d = caseDir("PrefetchStops");
        const cache::EngineKey k = processEngine();
        // A record of 100,000 entries with no files.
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
        ok = ok && ex.exited && ex.code == 0 && childMs < 5000;   // generous: a bound, not a timing
        result("PrefetchStops", ok, "prefetch line after " + std::to_string(ms) + " ms; child " + std::to_string(childMs) + " ms");
    }
}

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

// Runs `fn` on a thread and waits at most `ms` for it; false if it is still running then. The
// thread is detached when it times out (`unblock` is then called to let it end).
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

// Opens the FIFO `p` for writing without blocking (a reader blocked in open(2) then returns).
void unblockFifo(const std::string &p) {
    int fd = open(p.c_str(), O_WRONLY | O_NONBLOCK);
    if (fd >= 0)
        close(fd);
}

// The 13 review's findings K1, K2, K4, K7 and K11 (plans/eco-run-jit-13-warm-start-cache.md,
// "13 review fixes").
void reviewCases() {
    const std::string facts = "eco-unit-facts=2\n";
    {
        // K1: a FIFO at an entry's path is a rejected miss at once, and is removed.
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
        // K1: a FIFO at the last-run record's path: opening the cache (prefetch) and reading the
        // record never block.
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
        // K4: an entry larger than this run's cap is a miss that leaves the file alone.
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
        // K2: once the keyed environment differs from the engine key's, nothing more is stored
        // in the run (the object may have been lowered under the new values).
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
        // K7: a run with only hits still removes stale temporary files and the trees of other
        // eco-run binaries.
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
        // K7: the cap bounds the whole directory: the entries of another binary's tree (in use,
        // so not removed as old) count and go first when they are older.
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
        // K11: a path swapped above <D> after the cache opened changes nothing: the store lands
        // in the directory that was checked.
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


// ========== The program level (plans/eco-run-tiering-12-lazy-cached-startup.md, A1/A3) ==========

ProgramKey programKeyOf(const cache::EngineKey &e, const std::string &input) {
    return cache::computeProgramKey(e, contentOf(input), input.size());
}

// Stores `items` (module first) of `key` in `c` and waits until the writer is idle; returns the
// set id.
Digest storeSet(cache::Cache &c, const ProgramKey &key, const std::string &module,
                const std::vector<std::pair<ProgramItem, std::string>> &items) {
    c.store(key, ProgramItem::Module, Digest{}, module);
    const Digest set = cache::programSetId(module);
    for (const auto &[item, bytes] : items)
        c.store(key, item, set, bytes);
    c.waitIdleForTest(10000);
    return set;
}

void programCases() {
    {
        // The program key changes with every engine key input, the input's digest and length and
        // every item version, and not with a run-only variable (A1).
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
        // Every item round-trips: the module gives the set id, the others are found under it.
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
        // A flipped payload or header byte, a truncated file, another kind and another set id:
        // each a miss that removes the file.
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
        // The plan's file under the module's name: another kind.
        check("module of another kind", mp, goodPlan, true, set);
        check("plan of another set", pp, goodPlan, false, cache::programSetId("other"));
        // Rewritten good files hit again.
        writeAllTo(mp, goodModule);
        writeAllTo(pp, goodPlan);
        auto m = c->loadModule(key);
        ok = ok && m && c->load(key, ProgramItem::Plan, m->setId);
        // loadFailed removes the file the load checked.
        c->loadFailed(key, ProgramItem::Plan, "decode");
        ok = ok && !exists(pp) && exists(mp);
        result("ProgramItemCorrupt", ok, why);
    }
    {
        // A module of set X and a plan of set Y (two writers of one key): the plan is missed.
        const std::string d = caseDir("ProgramSetMixed");
        auto c = openCache(d);
        const ProgramKey key = programKeyOf(processEngine(), "mixed");
        storeSet(*c, key, bytesOf(1000, 1), {{ProgramItem::Plan, bytesOf(50, 1)}});
        const std::string planX = readAll(c->programItemPath(key, ProgramItem::Plan));
        storeSet(*c, key, bytesOf(1000, 2), {{ProgramItem::Plan, bytesOf(50, 2)}});
        writeAllTo(c->programItemPath(key, ProgramItem::Plan), planX);   // plan of set X, module of Y
        auto m = c->loadModule(key);
        const bool planHit = m && c->load(key, ProgramItem::Plan, m->setId);
        result("ProgramSetMixed",
               m && m->bytes->getBuffer() == bytesOf(1000, 2) && !planHit &&
                   !exists(c->programItemPath(key, ProgramItem::Plan)),
               "the plan of another set was used or kept");
    }
    {
        // As K1 and K11: a symlink, a FIFO and a file writable by others at an item's path are
        // rejected misses at once (never followed, never blocking) and removed; the link's
        // target stays.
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
        // Five sets: the least recently used directory goes, a set this run used never does, and
        // unit entries are untouched.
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
        auto age = [&](cache::Cache &c, int i, int64_t secondsAgo) {
            for (ProgramItem item : {ProgramItem::Module, ProgramItem::Plan})
                setMtime(c.programItemPath(keys[i], item), secondsAgo);
            const std::string m = c.programItemPath(keys[i], ProgramItem::Module);
            setMtime(m.substr(0, m.find_last_of('/')), secondsAgo);
        };
        auto setDir = [&](cache::Cache &c, int i) {
            const std::string m = c.programItemPath(keys[i], ProgramItem::Module);
            return m.substr(0, m.find_last_of('/'));
        };
        auto c = openCache(d);
        // set0 is the oldest but used in this run; set1 the next oldest.
        const bool loaded = c->loadModule(keys[0]).has_value();
        for (int i = 0; i < 5; ++i)
            age(*c, i, 5000 - i * 100);
        c->evictNowForTest();
        bool ok = loaded && exists(setDir(*c, 0)) && !exists(setDir(*c, 1)) && exists(setDir(*c, 2)) &&
                  exists(setDir(*c, 3)) && exists(setDir(*c, 4)) && exists(unitPath) &&
                  c->counters().programEvicted == 1;
        // A stored set counts as used too, and a further run keeps four.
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
        // K2: once the keyed environment differs from the engine key's, no item is stored.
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
        // ECO_RUN_CACHE_PROGRAM=0 turns the program level off, the unit level staying on.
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

} // namespace

// The hot kind (plans/eco-run-tiering-07-cache.md): tier-1 objects are entries of their own kind,
// with a key of their own, stored and found like any other, and named `hot` and `tier` in the
// report and the last-run record. Code and data keys are the ones written before the kind existed.
void hotCases() {
    const std::string facts = "eco-unit-facts=1\nbodies=0\n";
    {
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
        const cache::EngineKey e = keyOf(baseInputs());
        const Digest c = contentOf("unit module text");
        const std::string lines = "moduleName=eco-unit-f\nowned=f\n";
        const std::string code = cache::toHex(cache::entryKey(e, CachedKind::CodeUnit, c, lines));
        const std::string data = cache::toHex(cache::entryKey(e, CachedKind::DataUnit, c, lines));
        const std::string hot = cache::toHex(cache::entryKey(e, CachedKind::HotUnit, c, lines));
        // Golden: the tier-0 keys of this engine, content and request, as computed before the
        // hot kind existed. A change here invalidates every stored tier-0 entry.
        const bool ok = hot != code && hot != data && code != data &&
                        code == "c86f8ac12386ea33c19185b4492adcb44ae46962fee83eed7b8633d2caf479d6" &&
                        data == "87bb5f323092f44494f1c69413da070a6d5ef702cf1a20735f1174453572360a";
        result("HotKindKeys", ok, "code " + code + " data " + data + " hot " + hot);
    }
    {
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
        ok = ok && !c->lookup(code);   // the tier-0 key of the same unit finds nothing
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
        // The tiering variables are run-only: they change which units tier, never an object.
        cache::EngineInputs a = baseInputs();
        cache::EngineInputs b = a;
        b.environment.push_back("ECO_RUN_TIER=on");
        cache::EngineInputs c = a;
        c.environment.push_back("ECO_RUN_TIER=off");
        c.environment.push_back("ECO_RUN_TIER_HOT_MS=0");
        c.environment.push_back("ECO_RUN_TIER_TEST_SYNC=1");
        c.environment.push_back("ECO_RUN_TIER_TEST_DETECT=sample");
        bool ok = keyOf(a).digest == keyOf(b).digest && keyOf(a).digest == keyOf(c).digest;
        // The base level is keyed: a run that tiers from -O0 and one at -O2 share no entry.
        cache::EngineInputs o0 = a, o2 = a;
        o0.loweringLines = "optLevel=0\nflavour=Jit\n";
        o2.loweringLines = "optLevel=2\nflavour=Jit\n";
        ok = ok && keyOf(o0).digest != keyOf(o2).digest;
        result("EngineKeyTierUnchanged", ok, "a tiering variable is keyed, or the base level is not");
    }
    {
        // The product loop-swap switch is keyed (user ruling U13, CGEN_110): it decides whether
        // tier-0 objects carry lazy swap sites, so its values never share an entry, although its
        // name starts with the run-only prefix ECO_RUN_.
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
        // A second open reads the record with its hot line, and prefetches both entries.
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

// The run profile in the cache (jit-runtime-opt 02, Design 3-6; JITC_007).
void runProfileCacheCases() {
    namespace rp = eco::run::cache;
    auto profFiles = [](const std::string &d) {
        std::vector<std::string> out;
        for (const std::string &f : listDir(d + "/v1/last"))
            if (f.size() > 5 && f.substr(f.size() - 5) == ".prof")
                out.push_back(d + "/v1/last/" + f);
        return out;
    };
    {
        // The reader is asynchronous: while it is held, runProfile() is null, noteProfile and
        // lastRunHeads (bounded) do not block for long, and neither file is written; once it is
        // released everything proceeds.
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
        // Record read at open: the second run's own links never show in its lastRunHeads.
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
        // Two runs merge: the second read the first's file, wrote runs=2; `off` neither reads nor
        // writes; `record` reads (the base of the merge).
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
                else if (r.head == "b")   // seen this run, hot in the first
                    ok = ok && r.seen == 3 && r.hot == 2;
                else
                    ok = false;   // "z" came from the `off` run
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
        // Refused files: corrupt, not private, a FIFO; each is "no profile" (a reason in the
        // report), the run goes on and the next write replaces it.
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
        // At exit a snapshot not yet written is dropped; nothing waits.
        const std::string d = caseDir("ProfileExitDrops");
        long ms = 0;
        auto ex = runChild("runprof-exit", d, {}, ms);
        result("ProfileExitDrops", ex.exited && ex.code == 0 && ms < 5000 && profFiles(d).empty(),
               "code " + std::to_string(ex.code) + ", " + std::to_string(ms) + " ms");
    }
    {
        // The profile id includes the input's canonical path: two inputs, two files; no input:
        // the record's id.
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
        // Clean-up: .prof files older than 30 days go, then all but the 32 newest.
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
    runProfileCacheCases();
    runProfileLibraryCases(result);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
