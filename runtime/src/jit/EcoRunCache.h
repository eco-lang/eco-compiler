//===- EcoRunCache.h - What eco-run keeps on disk between runs -------------===//
//
// eco-run compiles a program to machine code while it runs, and without help it would repeat that work in every run.
// This component keeps the results in a directory that the user names, so that a later run can read them instead.
//
// Five things are kept:
//
// - An entry is one compiled object of a unit, together with its facts. `EcoUnitCache.h` says what units, facts and
//   tiers are.
// - A program item is one part of a whole program in prepared form. `EcoProgramCache.h` describes the items and the
//   program sets they form.
// - A part is a result of lowering one fragment of a program. `EcoPartCache.h` describes them.
// - A last-run record lists objects that a program's latest recorded run linked. The next run uses it to read their
//   entries ahead of need, and to choose what to compile early.
// - A run profile says which units were busy in recent runs. `EcoRunProfile.h` describes it and its file.
//
// They are laid out like this, where a build ID identifies one build of eco-run:
//
//   <directory>/v1/<build ID>/stamp                         touched by runs of that build, at most once in each
//   <directory>/v1/<build ID>/<2 hex digits>/<entry key>.o  entries, in directories named by the key's first two digits
//   <directory>/v1/<build ID>/prog/<program key>/<item>.p   program items, one directory for each program set
//   <directory>/v1/<build ID>/parts/<2 hex digits>/<part key>.l   parts, laid out as the entries are
//   <directory>/v1/tmp/<process ID>-<16 hex digits>.tmp     files being written
//   <directory>/v1/last/<64 hex digits>.run                 last-run records
//   <directory>/v1/last/<64 hex digits>.prof                run profiles
//
// An object may be used again only where compiling anew would give the same one, which is what the keys are for. The
// engine key is a digest of what the objects of a run have in common: the build of eco-run and its shared libraries,
// the LLVM version, the target, the lowering and code generation options, the linker, how thread-local variables are
// reached, and environment variables. An entry key is a digest of the engine key, the kind of the object, the digest
// of the unit's code before lowering, and the settings of that one lowering. When any of these changes the key is
// another one, and the old entry is simply not found.
//
// Which environment variables count is decided by the table in `EcoRunCacheEnv.def`, for names that start with
// `ECO_`. A variable that the table does not list counts, because a needless miss does no harm and a wrong hit does.
// Lowering reads variables while the program runs, so before anything compiled is stored the variables are compared
// with those in the engine key. Once a difference has been found, no more entries, program items or run profiles are
// accepted for storing in that run.
//
// A part key is made as an entry key is, without the settings of a lowering. The parts have a size limit of their own,
// `kPartsMaxBytes`, and are deleted to keep to it in the way that entries are.
//
// Entries, program items and parts have the same file format: a header of `kHeaderBytes` bytes, the object or the item's
// bytes, and then a text, which for an entry is its facts, for an item a trailer that names the item, and for a part a
// fixed text. Numbers
// in the header are little-endian:
//
//   offset  size  content
//        0     8  a fixed mark
//        8     4  the format's version, `kLayoutVersion`
//       12     4  the `CachedKind`
//       16    32  the entry key or item key
//       48     8  the size of the object
//       56     8  the size of the text
//       64    32  the BLAKE3 digest of the object and the text
//       96    32  the BLAKE3 digest of the 96 bytes before it
//
// All of this is checked when a file is read, and also that it is a regular file, belongs to the user and cannot be
// written by others. A file that fails is deleted, unless its name is found to stand for another file by then. A new
// file is written under a temporary name and then renamed, so it appears under its own name only when it is complete.
// Processes that use the same directory share no lock.
//
// The directory itself must belong to the user, must not be writable by others, and must not be on a file system
// known to be a network one. It is opened and checked once, and its files are then reached through that open
// directory, so exchanging a directory on the path to it afterwards has no effect.
//
// Two threads work in the background. The reader starts when the cache is opened. It reads the last-run record and,
// unless it is turned off, the run profile. Then, if the record has the same engine key, it spends at most about two
// seconds asking the operating system to read ahead the entries that the record names and most items of its program.
// The writer does most of the writing, for which other threads queue work, and does the cleaning when its queue is
// empty. But a thread that finds a file to be bad deletes it itself, `loadModule` itself marks a program set as
// recently used, and a module item written through `streamModule` is written by the calling thread, which leaves the
// rename to the writer. The exit of the process waits for neither thread, so what has been handed over may never be
// stored.
//
// The writer cleans at most once in a run, when it first has nothing else to do. It deletes temporary files, last-run
// records and run profiles that are old, and run profiles beyond the newest `kProfileFilesMax`, but never this run's
// own profile. It also deletes files of other builds of eco-run whose stamp is old, but only a limited number in one
// run. Such a build may still be running, because a run does not touch the stamp again. Also at most once, when it is
// idle after the run has stored an entry, it deletes the least recently used entries if those of all builds together
// are over the size limit. The limit can still be passed, because this is done no more than once and spares the
// entries that the run itself has used. Program items do not count towards it; `kProgramSetsMax` limits the number of
// their sets.
//
// A problem with the cache must not end the run or change what the program does. An entry or program item that cannot
// be read is a miss, what cannot be written is missing from the cache, and a directory that cannot be used turns the
// cache off for the run. For tests and diagnosis, the cache appends lines about what it does, such as hits, misses,
// stores and deletions, to the file named by the environment variable `ECO_RUN_CACHE_REPORT`, if it is set. Below,
// this file is called the report.
//
// There is no cache on Windows. `resolveConfig` then gives a configuration that is off, and `Cache::open` returns
// null.
//
// The library uses LLVM's Support library and neither MLIR nor the Elm runtime. `Cache::recordInto` needs the
// lowering statistics, so it is not in the library but defined with eco-run's driver, in EcoRunDriver.cpp.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUN_CACHE_H
#define ECO_RUN_CACHE_H

#include "EcoPartCache.h"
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

/// The version of the file format of entries and program items. A file with another version is rejected.
inline constexpr uint32_t kLayoutVersion = 1;
/// The size in bytes of the header of an entry or program item.
inline constexpr size_t kHeaderBytes = 128;
/// The size limit, in bytes, when `ECO_RUN_CACHE_MAX_SIZE` does not give one.
inline constexpr uint64_t kDefaultMaxBytes = 1ull << 30;
/// The size limit in bytes on the parts of all builds in the directory together. No setting changes it.
inline constexpr uint64_t kPartsMaxBytes = 512ull << 20;

/// What an environment variable whose name starts with `ECO_` means for the engine key.
///
/// `Keyed` variables may change compiled objects, so their names and values are part of the key. `RunOnly` variables
/// cannot, or show in the entry key in another way, and are ignored. While a `Bypass` variable is set, even to
/// nothing, the cache must be off. These are mostly diagnostics of lowering, which would print nothing for a unit
/// that came from the cache.
enum class EnvClass { Keyed, RunOnly, Bypass };
/// Returns the class of the variable `name`, which should start with `ECO_`. The first row of `EcoRunCacheEnv.def`
/// that matches decides, and a name that no row matches is `Keyed`.
EnvClass classifyEnv(llvm::StringRef name);

/// Returns `value` on one line and in printable ASCII. A backslash becomes `\\`, a newline `\n`, and any other byte
/// below 0x20 or from 0x7f up `\xHH`, with two lowercase hex digits. Different values give different results.
///
/// `unescapeProfileHead` is used to undo it, so the two must agree.
std::string escapeKeyValue(llvm::StringRef value);

/// The part of the engine key that comes from environment variables, or the reason why there can be no key.
struct KeyedEnvironment {
    /// One line `env:<name>=<value>` for each keyed variable, sorted by name, with name and value escaped by
    /// `escapeKeyValue`. Empty if `bypass` is not.
    std::string lines;
    std::string bypass;   ///< "<name> is set" if a variable of class `Bypass` is present, else empty.
};
/// Returns the keyed part of `environment`, whose elements have the form `<name>=<value>`. Elements without `=`, and
/// names that do not start with `ECO_`, are ignored. If a name occurs more than once, the first occurrence counts.
KeyedEnvironment keyedEnvironment(const std::vector<std::string> &environment);

/// Returns the environment of the process as it is now, one `<name>=<value>` string for each variable. Nothing here
/// guards against another thread changing the environment during the call.
std::vector<std::string> processEnvironment();

/// Returns whether a file or directory with the owner `owner` and the mode bits `mode` belongs to the user `euid` and
/// is not writable by its group or by others. Others may still be able to read it.
bool privateOk(unsigned owner, unsigned mode, unsigned euid);

/// Returns whether `fType`, the type that Linux's `statfs` reports, is one that the cache treats as a network file
/// system. FUSE is among them, although a FUSE file system can be local.
bool isNetworkFileSystem(long fType);

/// What the engine key is computed from.
struct EngineInputs {
    std::string buildId;
    /// As `eco::run::sharedLibraryIds` returns them.
    std::vector<std::string> sharedLibraryIds;
    std::string llvmVersion, triple, cpu, features;
    std::string loweringLines;   ///< Whole lines, as `appendObjectLoweringKey` appends them.
    std::string codegenLines;   ///< Whole lines, as `appendCodegenKey` appends them.
    std::string jitLinker;   ///< "rtdyld" or "jitlink".
    /// Whether compiled code reaches the runtime's thread-local variables directly, by their offsets from the thread
    /// pointer.
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;   ///< Offsets of thread-local words. Used only if `inlineTls`.
    std::vector<std::string> environment;   ///< In the form that `processEnvironment` returns.
};

/// The engine key: a digest, and the text it was computed from. Nothing checks that the members agree.
struct EngineKey {
    eco::jit::Digest digest{};
    /// Lines of the form `<name>=<value>`, each ending with a newline.
    std::string text;
    std::string envLines;   ///< The `env:` lines of `text`, as in `KeyedEnvironment::lines`.
    /// Returns `digest` as 64 lowercase hex digits.
    std::string hex() const;
};

/// Returns the engine key for `in`, or, if the environment holds a variable of class `Bypass`, the reason why the
/// cache must be off, as `KeyedEnvironment::bypass` gives it.
std::variant<EngineKey, std::string> computeEngineKey(const EngineInputs &in);

/// Returns the entry key of an object of kind `kind` made under `engine`. `content` is the digest of the unit's code
/// before lowering, and `requestLines` the settings of this one lowering. Of `engine` only the digest is used.
eco::jit::Digest entryKey(const EngineKey &engine, eco::jit::CachedKind kind,
                          const eco::jit::Digest &content, llvm::StringRef requestLines);

/// Returns `d` as 64 lowercase hex digits.
std::string toHex(const eco::jit::Digest &d);

/// Returns the program key of an input file under `engine`. `input` is the BLAKE3 digest of the file's bytes,
/// `inputBytes` their number, and `versions` the versions of the item formats.
///
/// The key must depend on these arguments alone, never on the input's path or its modification time, and on the
/// environment only through `engine`. `test/scripts/check-run-cache-env.py` checks this in the source text.
eco::jit::ProgramKey computeProgramKey(const EngineKey &engine, const eco::jit::Digest &input,
                                       uint64_t inputBytes,
                                       const eco::jit::ProgramItemVersions &versions =
                                           eco::jit::kProgramItemVersions);

/// Returns the key that is stored in the header of `item` of `program`. For every item but `Module`, the key also
/// covers `setId`. For `Module` it is ignored, because the set id is known only once the module item has been read.
eco::jit::Digest programItemKey(const eco::jit::ProgramKey &program, eco::jit::ProgramItem item,
                                const eco::jit::Digest &setId,
                                const eco::jit::ProgramItemVersions &versions =
                                    eco::jit::kProgramItemVersions);

/// Returns the set id for a module item that consists of `moduleBytes`.
eco::jit::Digest programSetId(llvm::StringRef moduleBytes);

/// Returns the trailer of `item`, the text that is stored after its bytes. It names the program key, the item, the
/// version of its format in this build and, unless the item is `Module`, the set.
std::string programItemTrailer(const eco::jit::ProgramKey &program, eco::jit::ProgramItem item,
                               const eco::jit::Digest &setId);

/// Returns the header of a file that holds `object` followed by `facts`. For a program item, `object` is the item's
/// bytes and `facts` its trailer.
std::array<uint8_t, kHeaderBytes> encodeHeader(eco::jit::CachedKind kind,
                                               const eco::jit::Digest &key,
                                               llvm::ArrayRef<uint8_t> object,
                                               llvm::ArrayRef<uint8_t> facts);

/// What the header of an entry or program item says about the rest of the file.
struct HeaderFields {
    eco::jit::CachedKind kind = eco::jit::CachedKind::CodeUnit;
    eco::jit::Digest key{};
    /// In bytes. For a program item, `objectSize` is that of the item's bytes and `factsSize` that of its trailer.
    uint64_t objectSize = 0, factsSize = 0;
    eco::jit::Digest payloadDigest{};   ///< The BLAKE3 digest of the object and the facts, in that order.
};

/// Returns the fields of `header`, which holds the first bytes of a file of `fileSize` bytes. Bytes of `header` after
/// the first `kHeaderBytes` are ignored.
///
/// Returns an error whose message is the reason if `header` is too short, if its mark, version, kind or digest is
/// wrong, if the object or the facts are empty, or if the sizes do not add up to `fileSize`. The digest of the object
/// and the facts is not checked, since they are not given.
llvm::Expected<HeaderFields> decodeHeader(llvm::ArrayRef<uint8_t> header, uint64_t fileSize);

/// The settings of the cache for one run. `resolveConfig` fills in most of them.
struct Config {
    bool enabled = false;
    std::string dir;   ///< Absolute. Empty if `resolveConfig` turned the cache off.
    /// The size limit in bytes. It covers the entries of every build in the directory, but no program items.
    uint64_t maxBytes = kDefaultMaxBytes;
    uint64_t partsMaxBytes = kPartsMaxBytes;   ///< The limit on the parts. Set to anything else only by tests.
    /// `offReason` says why the cache is off, if `enabled` is false. `warning` is a message for the user about a
    /// setting that was ignored, or empty.
    std::string offReason, warning;
    /// Whether the program items are used. The environment variable `ECO_RUN_CACHE_PROGRAM=0` turns them off and
    /// leaves the entries in use.
    bool programEnabled = true;
    /// Whether to report an entry that failed to load on standard error. Not set by `resolveConfig`.
    bool verbose = false;
    /// With `Off`, the run profile is neither read nor written. Not set by `resolveConfig`.
    RunProfileMode profileMode = RunProfileMode::Off;
    /// The path of the program's input file, which helps to name its run profile. If it is empty, only the current
    /// directory and the program's name do. Not set by `resolveConfig`.
    std::string inputPath;
};

/// Returns the settings that follow from the command line and the environment. `cliCacheDir` is the directory given
/// there, or empty, and `cliNoCache` says whether the cache was turned off there.
///
/// The cache is off if `cliNoCache` is set, if the environment variable `ECO_RUN_CACHE` is `0`, if there is no
/// directory or its path cannot be made absolute, or on Windows. `ECO_RUN_CACHE_MAX_SIZE` sets the size limit: a
/// whole number of at most 19 digits, with an optional `K`, `M` or `G`, in either case, for a power of 1024, that
/// comes to at least 1 MiB and fits in 64 bits. If its value is not of this form, the default is used and `warning`
/// says so. The directory is not examined.
Config resolveConfig(llvm::StringRef cliCacheDir, bool cliNoCache);

/// Appends a line to the report saying that the cache is off for the reason `reason`. Does nothing if there is no
/// report or it cannot be written.
void reportOff(llvm::StringRef reason);

/// The content of a last-run record.
///
/// Its file is text, one item per line:
///
///   eco-run-cache-last=1
///   engine=<engine key, in hex>
///   key-text-lines=<n>
///   <the n lines of `EngineKey::text`>
///   program <program key, in hex>
///   <code|data|hot> <entry key, in hex> <head, escaped>
///   ...
///
/// The `program` line is there only if the run asked the cache for a program. The lines for objects follow, one for
/// each link that the writer had recorded when it last wrote the file, in the order in which it recorded them. Any
/// other links of the run are missing.
struct LastRunRecord {
    /// The engine key of the run that wrote the record, as hex digits. The format of this text is not checked.
    std::string engineHex;
    /// The lines of `EngineKey::text`, without newlines.
    std::vector<std::string> keyText;
    /// One linked object: its kind, its entry key and its unit's first function or, for a data object, its name.
    struct Line {
        eco::jit::CachedKind kind;
        eco::jit::Digest key;
        std::string head;   ///< As `escapeKeyValue` gives it.
    };
    std::vector<Line> entries;
    std::string program;   ///< The program key as 64 lowercase hex digits, or empty.
};

/// Returns the last-run record whose file holds `text`, or `std::nullopt` if a line is malformed or of an unknown
/// kind. Blank lines are ignored. The format has no checksum, so a file that was cut off may be accepted.
std::optional<LastRunRecord> decodeLastRunRecord(llvm::StringRef text);

/// Returns the name, without its extension, of the file that holds a program's run profile: a digest of the three
/// arguments, as 64 lowercase hex digits. `cwd` is the current directory, and `canonicalInput` the absolute path of
/// the input file with symbolic links resolved.
std::string profileIdFor(llvm::StringRef cwd, llvm::StringRef programName, llvm::StringRef canonicalInput);

/// What the cache did in one run, up to some moment. Unless a member says otherwise, it counts entries.
struct Counters {
    /// `misses` includes entries that were rejected or could not be read. `speculativeHits` and `tierHits` are the
    /// parts of `hits` that were looked up for a speculative and for a tier-1 compilation.
    ///
    /// `storeFailed`, `storeSkipped`, `dropped` and `loadFailed` count program items too. A store is skipped when the
    /// cache declines it, and fails when the file cannot be written. `dropped` counts stores that the writer had taken
    /// from the queue but gave up because the run was ending. `pending` is the number of jobs in the queue, which are
    /// not only stores.
    uint64_t hits = 0, speculativeHits = 0, tierHits = 0, misses = 0, stored = 0, storeFailed = 0,
             storeSkipped = 0, dropped = 0, loadFailed = 0, evicted = 0, pending = 0;
    /// Time that the writer spent on storing and on cleaning, in microseconds. `storeMicros` includes program items,
    /// but not those that were streamed, and leaves out stores that failed.
    uint64_t storeMicros = 0, evictMicros = 0;
    /// Program items that were read, that were absent or could not be used, and that were stored, and program sets
    /// deleted to keep to `kProgramSetsMax`.
    uint64_t programHits = 0, programMisses = 0, programStored = 0, programEvicted = 0;
    /// Parts that were read, that were absent or could not be used, that were stored, and that were deleted to keep to
    /// `kPartsMaxBytes`.
    uint64_t partHits = 0, partMisses = 0, partStored = 0, partEvicted = 0;
    /// Run profiles written, writes that failed, and snapshots given up at exit.
    uint64_t profileWrites = 0, profileWriteFailed = 0, profileDropped = 0;
};

/// The state that a `Cache` shares with its threads. It is defined in EcoRunCache.cpp.
struct WriterState;

/// The cache on disk, as one run uses it.
///
/// `open` makes one. A cache must not be copied, although the compiler allows it: the copies would share their
/// threads, and destroying one would stop them. Its functions may be called from several threads at once, apart from
/// those meant for tests, where their comments say so. None of them waits for the writer to do its work, except those
/// for tests, and only `lastRunHeads` waits for the reader.
///
/// Destroying a cache tells its threads to stop as soon as they notice and does not wait for them. What was still
/// waiting to be written is dropped. The memory and the open directory that the threads use are never released, so
/// that a thread that is still running stays safe.
class Cache final : public eco::jit::UnitObjectCache,
                    public eco::jit::ProgramCache,
                    public eco::jit::PartCache {
public:
    /// Opens the cache in the directory `cfg.dir`, or returns null and sets `whyNot` to the reason if the cache must
    /// be off.
    ///
    /// The directory is created if it is missing. The cache is off if `cfg.enabled` is false, if `buildId` is empty,
    /// or if the directory cannot be created or opened, does not satisfy `privateOk`, is on a network file system, or
    /// cannot take the directories the cache needs. A null result can leave directories behind that were created.
    ///
    /// `buildId` should be the build ID that `engine` was computed with. `programName` and the current directory
    /// together identify the program whose last-run record is used.
    ///
    /// The reader is started before this returns. If the thread cannot be created, the run goes on without the
    /// last-run record and without the old run profile.
    static std::unique_ptr<Cache> open(const Config &cfg, const EngineKey &engine,
                                       llvm::StringRef buildId, llvm::StringRef programName,
                                       std::string &whyNot);
    ~Cache() override;

    /// Returns a key whose digest is that of `entryKey` under the engine key the cache was opened with. `objectName`
    /// is left empty.
    eco::jit::UnitCacheKey key(eco::jit::CachedKind kind, llvm::StringRef head,
                               eco::jit::LowerReason why, const eco::jit::Digest &content,
                               llvm::StringRef requestLines) override;
    /// Checks the file as the file comment describes. An entry larger than the size limit is a miss too, but is not
    /// deleted, because it may be of use to a run with a larger limit. A hit counts as a use of the entry: this run
    /// will not delete it to keep to the limit, and its modification time is brought up to date if that is more than
    /// a day old.
    std::optional<eco::jit::CachedUnit> lookup(const eco::jit::UnitCacheKey &key) override;
    /// The object is also added to this run's last-run record. `toStore` is not stored if the keyed environment
    /// variables have changed, if it is larger than a quarter of the size limit, or if too much is waiting to be
    /// written.
    void linked(const eco::jit::UnitCacheKey &key, eco::jit::LowerReason linkedBy,
                std::optional<eco::jit::CachedUnit> toStore) override;
    /// Deletes the entry only if its file is still the one that `lookup` read, and not once `linked` has been called
    /// for that hit.
    void loadFailed(const eco::jit::UnitCacheKey &key, llvm::StringRef reason) override;
    /// The list comes from the record as the reader found it at the start of the run. The call waits at most 2 seconds
    /// for the reader, and returns an empty list if that is not enough.
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind kind) override;
    /// Returns null if the run profile is turned off, if the reader has not finished with it, or if the reader could
    /// not be started.
    std::shared_ptr<const RunProfileRead> runProfile() override;
    /// Ignores the snapshot if the run profile is turned off, if the run is ending, if a store has found that the
    /// keyed environment variables changed, or if the writer cannot be started.
    void noteProfile(ProfileSnapshot snapshot) override;
    /// Returns the path of the program's run profile, or an empty string if the run profile is turned off. The file
    /// need not exist.
    std::string profilePath() const;

    // Program items
    /// Also notes the program key for this run's last-run record, whether or not the item is found. On a hit the
    /// directory of the set gets a new modification time, which is what makes the set recently used.
    std::optional<eco::jit::LoadedProgramModule> loadModule(const eco::jit::ProgramKey &key) override;
    /// Returns null if `item` is `Module`.
    std::unique_ptr<llvm::MemoryBuffer> load(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
                                             const eco::jit::Digest &setId) override;
    /// Declines the item if it is empty, if the keyed environment variables have changed, or if too much is waiting
    /// to be written.
    void store(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
               const eco::jit::Digest &setId, std::string bytes) override;
    /// The sink writes to a temporary file, on the thread that calls it. After `commit` the rename is left to the
    /// writer, and may never happen.
    std::unique_ptr<eco::jit::ProgramItemSink> streamModule(const eco::jit::ProgramKey &key) override;
    /// Deletes the item only if its file is still the one that this run last read for it.
    void loadFailed(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item,
                    llvm::StringRef reason) override;
    /// Returns the path at which `item` of `key` is or would be stored.
    std::string programItemPath(const eco::jit::ProgramKey &key, eco::jit::ProgramItem item) const;

    // Parts
    /// Makes the checks of `lookup`, apart from the size limit. A hit counts as a use, as it does there.
    std::unique_ptr<llvm::MemoryBuffer> loadPart(eco::jit::CachedKind kind, const eco::jit::Digest &content) override;
    /// Declines the part if it is empty, if the keyed environment variables have changed, or if this run has already
    /// handed over `kPartsMaxBytes`.
    void storePart(eco::jit::CachedKind kind, const eco::jit::Digest &content, std::string bytes) override;
    /// Returns the path at which the part `kind` of `content` is or would be stored.
    std::string partPath(eco::jit::CachedKind kind, const eco::jit::Digest &content) const;

    /// Returns the engine key that the cache was opened with. The reference is valid while the cache exists.
    const EngineKey &engineKey() const { return engine_; }
    /// Returns `Config::programEnabled` as it was when the cache was opened. The cache's functions do not test it, so
    /// a caller that respects the setting must do so.
    bool programEnabled() const { return programEnabled_; }

    /// Returns the counts so far. They are read one after another, so counts that are changing may not fit together
    /// exactly.
    Counters counters() const;
    /// Returns the names of the lines of the engine key's text that differ from those in the last-run record,
    /// separated by commas, such as "optLevel, env:ECO_X". Returns an empty string if the engine key is the same, if
    /// there is no record, or if the reader has not compared them yet.
    std::string changedSettings() const;
    /// Adds two rows to `stats`, one with `storeMicros` and `stored` and one with `evictMicros` and `evicted`, as
    /// `counters` gives them. Both numbers count entries only, while the times also cover other files, such as program
    /// items. The writer does not record them itself, so this is to be called at the end of the run.
    void recordInto(LoweringStats &stats) const;
    /// Returns the path at which the entry with the key `key` is or would be stored.
    std::string entryPath(const eco::jit::Digest &key) const;
    /// Returns `Config::dir` as it was when the cache was opened. The reference stays valid even after the cache is
    /// destroyed.
    const std::string &dir() const;

    /// Tells the threads of every cache in the process to stop as soon as they notice, and gives up run-profile
    /// snapshots that have not been written. Returns the number of jobs that were still in the queues, which are
    /// dropped.
    ///
    /// This is for the moment when the process exits. It waits for no thread and for no lock, and adds a line with
    /// the number of jobs to each cache's report. A snapshot is left uncounted if the writer or another thread holds
    /// the lock at that moment.
    static uint64_t processExiting();

#ifdef ECO_RUN_CACHE_TESTING
    // For EcoRunCacheTest.cpp, which compiles the cache for itself
    /// Sets a function that is called before a file that failed a check is deleted, on the thread that checked it. It
    /// is not called for a symbolic link, nor by `loadFailed`. No other thread may be using the cache during this call.
    void setTestHookBeforeUnlink(std::function<void()> hook);
    /// Sets a function that the writer calls before it creates the temporary file for an entry or a program item. The
    /// writer must not be storing anything during this call.
    void setTestHookBeforeWrite(std::function<void()> hook);
    /// Does all the cleaning at once, on the calling thread, whether or not the run has stored anything. The writer
    /// should be idle.
    void evictNowForTest();
    /// Sets a function that the reader of each cache opened later calls before it reads anything, so that a test can
    /// hold it back. An empty function removes it.
    static void setTestReaderHold(std::function<void()> hold);
#endif
#if defined(ECO_RUN_CACHE_TESTING) || defined(ECO_RUN_CACHE_SETTLE)
    /// Waits until the queue is empty, the writer is not working and no snapshot is waiting, for at most `ms`
    /// milliseconds, and returns whether that was reached. A last-run record that the writer has put off may still be
    /// unwritten then. It is reached at once if the writer was never started. Also compiled for a test host, which
    /// defines `ECO_RUN_CACHE_SETTLE`, but not for eco-run.
    bool waitIdleForTest(unsigned ms);
    /// Asks the writer to write a waiting run-profile snapshot without the usual delay, and waits for at most `ms`
    /// milliseconds. Returns whether the writer is then not working and no snapshot is waiting, which does not say
    /// that the write succeeded. Returns true at once if the run profile is turned off.
    bool flushProfileForTest(unsigned ms);
#endif

private:
    /// Creates an object that is not yet usable. `open` fills it in.
    Cache() = default;
    /// Shared with the threads, which may outlive this object, and therefore never freed. Set by `open`, and not null
    /// afterwards.
    WriterState *state_ = nullptr;
    EngineKey engine_;
    bool programEnabled_ = false;
};

} // namespace eco::run::cache

#endif // ECO_RUN_CACHE_H
