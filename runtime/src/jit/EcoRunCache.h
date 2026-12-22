//===- EcoRunCache.h - eco-run's per-unit object cache --------------------===//
//
// The object cache of eco-run (plans/eco-run-jit-13-warm-start-cache.md;
// invariants JITC_001 key and hit, JITC_002 environment classes, JITC_003
// store). One verified file per linked unit, under a directory the user
// passes with --cache-dir:
//
//   <D>/                                0700, owned by the user
//     v1/<build-id hex>/stamp           mtime: the last run of that eco-run binary
//     v1/<build-id hex>/<k0k1>/<key>.o  entries
//     v1/tmp/<pid>-<16 hex>.tmp         entries and records being written
//     v1/last/<program id>.run          the last-run record of one program
//     v1/last/<profile id>.prof         the run profile of one program (JitRunProfile, JITC_007;
//                                       plans/jit-runtime-opt-02-cached-profiles.md)
//
// - The key (Design 4). The *engine key* is BLAKE3 of a text computed once
//   per run: the build IDs of eco-run and its shared libraries, the LLVM
//   version, the target triple, CPU and features, the lowering and codegen
//   options (field by field), the linker and inline-TLS flavour with the TLS
//   offsets, and every ECO_* variable not classified run-only
//   (EcoRunCacheEnv.def). A present diagnostic variable turns the cache off.
//   An *entry key* is BLAKE3 of the engine key, the kind (a code unit, the
//   data unit, or a code unit's tier-1 re-lowering, `hot`), the unit's content
//   digest and its lowering request. An entry is stored only while the keyed
//   environment is still the one the engine key was computed from.
// - The entry (Design 5): a 128-byte header (magic, layout version, kind, the
//   entry key, the sizes, BLAKE3 of the payload, BLAKE3 of the header), the
//   object, the facts. A lookup opens without following symlinks and without
//   blocking, checks the file is a regular file of the user not writable by
//   others, reads it into owned heap buffers and verifies every digest;
//   anything else is a miss, and a rejected entry is unlinked only while its
//   name still refers to the inode that was checked. An entry larger than this
//   run's cap is a miss that leaves the file alone.
// - Every file operation is relative to one descriptor of <D>, opened and
//   checked once, so a path swapped above <D> afterwards changes nothing.
// - The writer (Design 7): one detached thread, every signal blocked, writes
//   entries (temporary file, then rename), refreshes mtimes, writes the
//   last-run record and evicts. Compile threads only enqueue. At exit pending
//   writes are dropped, never awaited.
// - Eviction (Design 9): once per run when the writer is first idle, stale
//   temporary files and records and the trees of other eco-run binaries; after
//   a run that stored, the least recently used entries of every tree above the
//   cap. Only names of the store's own patterns are removed.
// - The reader (Design 10; jit-runtime-opt 02 Design 6): a thread parses the
//   last-run record and (with the run profile on) the profile once, at the
//   cache's opening, publishes both, then reads the entries the program's last
//   run linked ahead (posix_fadvise), so a cold page cache costs little. The
//   writer writes neither file until the reader parsed them, and never waits
//   for it.
//
// No cache problem changes what the program does or its exit status: each is
// a miss, or turns the cache off. No lock is shared between processes.
//
// The library uses LLVM Support only (no MLIR, no runtime). `recordInto` is
// defined by eco-run's driver, which links the lowering statistics.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUN_CACHE_H
#define ECO_RUN_CACHE_H

#include "EcoProgramCache.h"
#include "EcoRunProfile.h"
#include "EcoUnitCache.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace eco {
class LoweringStats;
}

namespace eco::run::cache {

inline constexpr uint32_t kLayoutVersion = 1;
inline constexpr size_t kHeaderBytes = 128;
inline constexpr uint64_t kDefaultMaxBytes = 1ull << 30;   // ECO_RUN_CACHE_MAX_SIZE default

/**
 * The class of an ECO_* variable for the engine key (EcoRunCacheEnv.def).
 */
enum class EnvClass { Keyed, RunOnly, Bypass };
EnvClass classifyEnv(llvm::StringRef name);

// Escapes a key name or value: `\` as `\\`, a newline as `\n`, every other
// byte below 0x20 or from 0x7f as `\xHH`. Both the name and the value of an
// `env:` line are escaped, and a name contains no `=`, so key texts are
// injective.
std::string escapeKeyValue(llvm::StringRef value);

/**
 * The keyed part of an environment (Design 4.5): the `env:` lines of its
 * keyed ECO_* variables, sorted by name (the first occurrence of a name wins,
 * as getenv), or the reason the cache must be off ("<NAME> is set").
 */
struct KeyedEnvironment {
    std::string lines;
    std::string bypass;   // empty unless a bypass variable is present
};
KeyedEnvironment keyedEnvironment(const std::vector<std::string> &environment);

// The process's environment now, "NAME=value" each.
std::vector<std::string> processEnvironment();

// Whether a directory or entry with this owner and mode is private to `euid`:
// owned by it and not writable by group or others (Design 6).
bool privateOk(unsigned owner, unsigned mode, unsigned euid);

// Whether a Linux statfs f_type is a network file system (Design 6).
bool isNetworkFileSystem(long fType);

/**
 * What the engine key is computed from (Design 4.1), filled by the driver.
 */
struct EngineInputs {
    std::string buildId;
    std::vector<std::string> sharedLibraryIds;
    std::string llvmVersion, triple, cpu, features;
    std::string loweringLines;                 // appendObjectLoweringKey
    std::string codegenLines;                  // appendCodegenKey
    std::string jitLinker;                     // "rtdyld" or "jitlink"
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;   // only when inlineTls
    std::vector<std::string> environment;      // "NAME=value", as in environ
};

/**
 * The engine key: its text and its BLAKE3 digest.
 */
struct EngineKey {
    eco::jit::Digest digest{};
    std::string text;
    std::string envLines;   // the `env:` lines of `text` (keyedEnvironment)
    std::string hex() const;
};

// The engine key, or the bypass reason ("<NAME> is set").
std::variant<EngineKey, std::string> computeEngineKey(const EngineInputs &in);

// The entry key of an object of `kind` with content digest `content` and
// request lines `requestLines` under `engine`.
eco::jit::Digest entryKey(const EngineKey &engine, eco::jit::CachedKind kind,
                          const eco::jit::Digest &content, llvm::StringRef requestLines);

// Lowercase hex of a digest.
std::string toHex(const eco::jit::Digest &d);

// The program key (plans/eco-run-tiering-12-lazy-cached-startup.md A1) of an input whose bytes
// have the BLAKE3 digest `input` and number `inputBytes`, under `engine`, with the item format
// versions `versions`. Built from these only (check-run-cache-env.py, rule 6).
eco::jit::ProgramKey computeProgramKey(const EngineKey &engine, const eco::jit::Digest &input,
                                       uint64_t inputBytes,
                                       const eco::jit::ProgramItemVersions &versions =
                                           eco::jit::kProgramItemVersions);

// The key of item `item` of `program` (A3): for `Module` it ignores `setId`; for every other item
// it names the set.
eco::jit::Digest programItemKey(const eco::jit::ProgramKey &program, eco::jit::ProgramItem item,
                                const eco::jit::Digest &setId,
                                const eco::jit::ProgramItemVersions &versions =
                                    eco::jit::kProgramItemVersions);

// The set id of a module item's bytes.
eco::jit::Digest programSetId(llvm::StringRef moduleBytes);

// The trailer stored after an item's bytes (the entry's facts field): names the item, its
// version and its set.
std::string programItemTrailer(const eco::jit::ProgramKey &program, eco::jit::ProgramItem item,
                               const eco::jit::Digest &setId);

// The 128-byte header of an entry (Design 5.1).
std::array<uint8_t, kHeaderBytes> encodeHeader(eco::jit::CachedKind kind,
                                               const eco::jit::Digest &key,
                                               llvm::ArrayRef<uint8_t> object,
                                               llvm::ArrayRef<uint8_t> facts);

/**
 * The fields of a decoded header.
 */
struct HeaderFields {
    eco::jit::CachedKind kind = eco::jit::CachedKind::CodeUnit;
    eco::jit::Digest key{};
    uint64_t objectSize = 0, factsSize = 0;
    eco::jit::Digest payloadDigest{};
};

// Decodes and checks the header of a file of `fileSize` bytes: magic,
// version, kind, sizes (summed without overflow, equal to the file's) and the
// header digest. Reads only the 128 bytes of `header`, which must hold at
// least that many.
llvm::Expected<HeaderFields> decodeHeader(llvm::ArrayRef<uint8_t> header, uint64_t fileSize);

/**
 * The cache settings of one run (Design 6).
 */
struct Config {
    bool enabled = false;
    std::string dir;                  // absolute
    uint64_t maxBytes = kDefaultMaxBytes;
    std::string offReason, warning;
    // The program level (plans/eco-run-tiering-12-lazy-cached-startup.md): off with
    // ECO_RUN_CACHE_PROGRAM=0, the unit level staying on.
    bool programEnabled = true;
    bool verbose = false;             // "eco-run: cache: " lines on stderr (the driver sets it)
    // The run profile (ECO_RUN_KEEP_PROFILE; plans/jit-runtime-opt-02-cached-profiles.md): with
    // `Off` its file is neither read nor written. `inputPath` names the program for the
    // profile id (Design 3).
    RunProfileMode profileMode = RunProfileMode::Off;
    std::string inputPath;
};

// The settings from the command line and ECO_RUN_CACHE, ECO_RUN_CACHE_MAX_SIZE.
Config resolveConfig(llvm::StringRef cliCacheDir, bool cliNoCache);

// Appends the `off` line to the ECO_RUN_CACHE_REPORT file, if one is named.
void reportOff(llvm::StringRef reason);

/**
 * A parsed last-run record (Design 10.1): its engine key, the engine key's text line by line,
 * its entries in first-link order (heads escaped) and tiering 12's `program` line.
 */
struct LastRunRecord {
    std::string engineHex;
    std::vector<std::string> keyText;
    struct Line {
        eco::jit::CachedKind kind;
        eco::jit::Digest key;
        std::string head;   // escaped
    };
    std::vector<Line> entries;
    std::string program;
};

// Parses the bytes of a last-run record; std::nullopt when malformed (a reader refuses a record
// with an unknown line kind whole). Pure: tests decode the file a cache wrote with it.
std::optional<LastRunRecord> decodeLastRunRecord(llvm::StringRef text);

// The id of a program's run profile (Design 3): BLAKE3 of the current directory, the program
// name and the input's canonical absolute path, newline-separated, as lowercase hex.
std::string profileIdFor(llvm::StringRef cwd, llvm::StringRef programName, llvm::StringRef canonicalInput);

/**
 * The counts of one run; read from atomics, safe at exit.
 */
struct Counters {
    // `speculativeHits` and `tierHits` (hits looked up by a tier job, kind hot) are parts of `hits`.
    uint64_t hits = 0, speculativeHits = 0, tierHits = 0, misses = 0, stored = 0, storeFailed = 0,
             storeSkipped = 0, dropped = 0, loadFailed = 0, evicted = 0, pending = 0;
    uint64_t storeMicros = 0, evictMicros = 0;
    // The program level: items loaded, missed (absent or rejected), stored; sets evicted.
    uint64_t programHits = 0, programMisses = 0, programStored = 0, programEvicted = 0;
    // The run profile: files written, writes that failed, snapshots dropped at exit.
    uint64_t profileWrites = 0, profileWriteFailed = 0, profileDropped = 0;
};

struct WriterState;

/**
 * The cache of one run. Created by `open`; the engine holds it as a
 * `UnitObjectCache` until the process ends.
 */
class Cache final : public eco::jit::UnitObjectCache, public eco::jit::ProgramCache {
public:
    // Checks the directory (it is created if missing; it must be owned by the
    // user, not writable by others, and not on a network file system),
    // creates v1/{<buildId>,tmp,last} and starts the prefetch thread when a
    // last-run record of `programName` in the current directory exists. Null
    // with `whyNot` set when the cache must be off.
    static std::unique_ptr<Cache> open(const Config &cfg, const EngineKey &engine,
                                       llvm::StringRef buildId, llvm::StringRef programName,
                                       std::string &whyNot);
    ~Cache() override;

    eco::jit::UnitCacheKey key(eco::jit::CachedKind kind, llvm::StringRef head,
                               eco::jit::LowerReason why, const eco::jit::Digest &content,
                               llvm::StringRef requestLines) override;
    std::optional<eco::jit::CachedUnit> lookup(const eco::jit::UnitCacheKey &key) override;
    void linked(const eco::jit::UnitCacheKey &key, eco::jit::LowerReason linkedBy,
                std::optional<eco::jit::CachedUnit> toStore) override;
    void loadFailed(const eco::jit::UnitCacheKey &key, llvm::StringRef reason) override;
    // The record as the reader parsed it at the cache's opening (waits for the reader at most
    // 2 s; the writer's own lines of this run are never returned).
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind kind) override;
    // The run profile (JitRunProfile): null until the reader is done (and always with the mode
    // `Off`); `noteProfile` replaces a snapshot not yet written and returns at once.
    std::shared_ptr<const RunProfileRead> runProfile() override;
    void noteProfile(ProfileSnapshot snapshot) override;
    // The profile file's path ("" with the mode `Off`).
    std::string profilePath() const;

    // The program level (EcoProgramCache.h).
    std::optional<eco::jit::LoadedProgramModule> loadModule(const eco::jit::ProgramKey &key) override;
    std::unique_ptr<llvm::MemoryBuffer> load(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
                                             const eco::jit::Digest &setId) override;
    void store(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
               const eco::jit::Digest &setId, std::string bytes) override;
    std::unique_ptr<eco::jit::ProgramItemSink> streamModule(const eco::jit::ProgramKey &key) override;
    void loadFailed(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
                    llvm::StringRef reason) override;
    // The path of item `item` of `key`.
    std::string programItemPath(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item) const;

    // The engine key the cache was opened with, and whether its program level is on
    // (`Config::programEnabled`; plans/eco-run-tiering-12-lazy-cached-startup.md A1).
    const EngineKey &engineKey() const { return engine_; }
    bool programEnabled() const { return programEnabled_; }

    // The counts so far.
    Counters counters() const;
    // The names of the engine key's lines that changed since the program's
    // last run ("optLevel, env:ECO_X"), once the prefetch thread compared
    // them; "" if nothing changed or it is not known.
    std::string changedSettings() const;
    // Adds the writer's totals to `stats` ("  cache store (background)",
    // "  cache evict (background)"). Defined by eco-run's driver. On the
    // mutator, at exit, after `processExiting`.
    void recordInto(LoweringStats &stats) const;
    // The path of the entry with key `key`.
    std::string entryPath(const eco::jit::Digest &key) const;
    // The directory.
    const std::string &dir() const;

    // The process is exiting: every cache's writer and prefetch thread stop at
    // their next check and pending writes are dropped. Takes no lock and waits
    // for nothing; returns the number of jobs still queued (a hint) and writes
    // the report's `exit` line. Called by eco-run on every exit path.
    static uint64_t processExiting();

#ifdef ECO_RUN_CACHE_TESTING
    // Test seams (EcoRunCacheTest.cpp only; the shipped library has none).
    void setTestHookBeforeUnlink(std::function<void()> hook);
    void setTestHookBeforeWrite(std::function<void()> hook);
    // Runs Design 9's eviction now, on the calling thread, then the program sets' (A3).
    void evictNowForTest();
    // Every reader a later `open` starts runs `hold` first (null: none): the profile tests'
    // blocked reader.
    static void setTestReaderHold(std::function<void()> hold);
#endif
#if defined(ECO_RUN_CACHE_TESTING) || defined(ECO_RUN_CACHE_SETTLE)
    // Waits until the writer's queue is empty and it is idle, at most `ms`. Also in the test
    // host's copy of the library (ECO_RUN_CACHE_SETTLE: ECO_RUN_TIER_TEST_CACHE_SETTLE, tiering
    // 12); never in the library eco-run links.
    bool waitIdleForTest(unsigned ms);
    // Writes a noted run-profile snapshot now (no rate limit) and waits at most `ms` for it
    // (ECO_RUN_TIER_TEST_RUNPROF_FLUSH); false when it was not written in time.
    bool flushProfileForTest(unsigned ms);
#endif

private:
    Cache() = default;
    WriterState *state_ = nullptr;   // leaked: the writer thread may outlive this object
    EngineKey engine_;
    bool programEnabled_ = false;
};

} // namespace eco::run::cache

#endif // ECO_RUN_CACHE_H
