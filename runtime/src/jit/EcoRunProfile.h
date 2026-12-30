//===- EcoRunProfile.h - Which units were hot in earlier runs -------------===//
//
// eco-run compiles a program while it runs, so each run would otherwise have to find out again which parts of the
// program are worth optimising. A run profile carries that knowledge from one run to the next. This component defines
// what a run profile holds, how a run's observations are merged into it, and the format of the file it is kept in.
//
// The JIT compiles a program in units; a unit is one function or several that are compiled together. A unit is first
// compiled quickly, at tier 0. One that the engine finds to be busy is called hot, and is normally compiled again
// with optimisation, at tier 1. The profile records which units were hot in recent runs, so that a later run can move
// them to tier 1 sooner.
//
// Two keys decide what a later run can use. Both are hashes, so a change to what they cover gives another key:
//
// - A record describes one unit, and is filed under the key that the unit's tier-0 object has in the object cache. A
//   unit whose content was edited has a new key, and so no record.
// - A section holds the records made under one engine key, which stands for the build of eco-run, the processor and the
//   other settings that affect compiled code. A run uses only the section of its own engine key.
//
// Programs do not behave the same in every run, so a record does not hold a single verdict. It remembers a window, the
// last `kProfileWindowRuns` runs that wrote its section, as two bit masks: the runs that saw the unit and the runs in
// which it was hot. `profileVote` turns the masks into a prediction.
//
// During a run the engine builds snapshots, each listing units the run has observed so far. Each snapshot replaces the
// one before, and is to be merged with the profile as it was when the run began, never with the result of an earlier
// merge of the same run. That is what makes a run count once in the window however often it writes.
//
// The file is text, one item per line, and every line ends with a newline:
//
//   eco-run-profile=1
//   section engine=<engine key hex> runs=<n> run_ms=<n> written=<unix s>
//   u <unit key hex> seen=<2 hex> hot=<2 hex> ord=<n> first_ms=<n> hot_ms=<n|-> head=<escaped>
//   ...
//   end <BLAKE3 hex of every byte before this line>
//
// A `u` line is a record of the section above it. Lines of an unknown kind and unknown `key=value` fields are
// ignored, except that `head=` takes the rest of its line. The fields of a `u` line are those of `ProfileRecord`, and
// `hot_ms=-` means that no time is known. A `section` line must have `engine`, and a `u` line its key, `seen` and
// `hot`. Any other field may be missing, and then has the default value of its member. A file that is damaged,
// incomplete or over one of the limits on its size and contents is refused as a whole, so a reader never works with a
// part of it.
//
// The functions here work on values and bytes only. Finding, reading and writing the file is the object cache's work.
// They keep no state between calls, so several threads can call them at once, provided that no thread changes a value
// that another is using.
//
// The functions defined in EcoRunProfile.cpp are in the cache library, which uses LLVM's Support library and no other
// part of LLVM. The JIT engine can be linked without the cache library, so whatever the engine calls must be inline
// here.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUN_PROFILE_H
#define ECO_RUN_PROFILE_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <vector>

namespace eco::run::cache {

/// The number of runs a record remembers, which is the number of bits in each of its masks.
inline constexpr unsigned kProfileWindowRuns = 8;
/// The largest number of sections in a file.
inline constexpr unsigned kProfileSectionsMax = 4;
/// The largest number of records in one section.
inline constexpr unsigned kProfileRecordsMax = 16384;
/// The largest length of a record's head in a file, in bytes before escaping.
inline constexpr size_t kProfileHeadMax = 1024;
/// The largest size of a file, in bytes.
inline constexpr uint64_t kProfileMaxBytes = 4ull << 20;
/// How many profile files the cache's clean-up leaves in a cache directory, the newest ones. The running program's own
/// file is kept even if it is not among them.
inline constexpr unsigned kProfileFilesMax = 32;
/// The largest number of records whose prediction one run uses. Those hot in the most runs are preferred.
inline constexpr unsigned kProfilePredictMax = 4096;
/// The largest number of units one run would prepare under `kRunProfilePT`. That technique is not built, and nothing
/// reads this value.
inline constexpr unsigned kProfilePrepareMax = 1024;
/// The age in seconds, since it was last written, beyond which the cache's clean-up deletes a profile file. The running
/// program's own file is exempt.
inline constexpr int64_t kProfileMaxAgeSeconds = 30 * 24 * 3600;
/// How long after `main` starts the engine's periodic snapshots begin.
inline constexpr std::chrono::milliseconds kProfileFirstSnapshot{1000};
/// The shortest time between two periodic snapshots, and normally between two writes of the file by one run.
inline constexpr std::chrono::milliseconds kProfileSnapshotPeriod{2000};
/// The settle time: how long before a periodic snapshot a unit must have been linked for the snapshot to list it as
/// seen but not hot. This gives the unit some time to become hot.
inline constexpr std::chrono::milliseconds kProfileSettle{4000};
/// The bound that `ord` must be below in a file.
inline constexpr uint64_t kProfileOrdLimit = 1ull << 32;
/// The bound that each field in milliseconds must be below in a file.
inline constexpr uint64_t kProfileMsLimit = 1ull << 40;

/// The key a unit is recorded under: the 256-bit hash that names its tier-0 object in the object cache.
///
/// This is another name for an array of 32 bytes, so the compiler accepts any such array.
using ProfileKey = std::array<uint8_t, 32>;

/// What a run does with the run profile, as chosen by the environment variable `ECO_RUN_KEEP_PROFILE`.
///
/// `Off` neither reads nor writes one. `Record` lets the run read the old profile and write the merged one, but not be
/// influenced by it. `On` lets it also use the techniques selected by the `kRunProfile...` bits. Whatever the mode, a
/// run without the object cache or without tiering uses no profile and writes none, and a run may end before it has
/// written one.
enum class RunProfileMode : uint8_t { Off, Record, On };
/// Returns the name `parseRunProfileMode` accepts for `m`. The text is a string literal, valid for the whole program.
inline const char *runProfileModeName(RunProfileMode m) {
    return m == RunProfileMode::On ? "on" : m == RunProfileMode::Record ? "record" : "off";
}
/// Sets `out` to the mode named by `text`, which must be exactly `off`, `record` or `on`. For any other text, returns
/// false and leaves `out` unchanged.
inline bool parseRunProfileMode(llvm::StringRef text, RunProfileMode &out) {
    if (text == "off")
        out = RunProfileMode::Off;
    else if (text == "record")
        out = RunProfileMode::Record;
    else if (text == "on")
        out = RunProfileMode::On;
    else
        return false;
    return true;
}

// The techniques a run may use in mode `On`. They are bits, combined with `|` into a set.

/// The low bar: a unit predicted hot counts as hot at a fraction of the usual count of calls and loop iterations. If
/// any record of the run's section predicts its unit hot, even a unit the program no longer has, the whole-program
/// facts that tier 1 needs are also prepared early.
inline constexpr uint8_t kRunProfileLB = 1;
/// Seeding: some of the units that the last run linked are compiled ahead of their first call, in the order in which
/// that run linked them. The order comes from the cache's record of the last run, not from the run profile.
inline constexpr uint8_t kRunProfileSD = 2;
/// Prepared tier 1. This technique is not built, and selecting it has no effect on how the program is compiled.
inline constexpr uint8_t kRunProfilePT = 4;
/// The set of techniques that eco-run uses in mode `On`. A test host can choose another set.
inline constexpr uint8_t kRunProfileKeptUse = kRunProfileLB | kRunProfileSD;
/// The name of the mode eco-run uses when `ECO_RUN_KEEP_PROFILE` is not set.
inline constexpr const char *kRunProfileDefaultMode = "on";
/// Sets `out` to the set of techniques named by `text`: `none`, or one or more of `lb`, `sd` and `pt`, separated by
/// single commas, in any order and with repeats allowed. For any other text, returns false, and `out` may then hold
/// some of the techniques.
inline bool parseRunProfileUse(llvm::StringRef text, uint8_t &out) {
    out = 0;
    if (text == "none")
        return true;
    while (true) {
        auto [part, rest] = text.split(',');
        if (part == "lb")
            out |= kRunProfileLB;
        else if (part == "sd")
            out |= kRunProfileSD;
        else if (part == "pt")
            out |= kRunProfilePT;
        else
            return false;
        if (rest.empty())
            return text.back() != ',';
        text = rest;
    }
}
/// Returns a text `parseRunProfileUse` accepts for the set `use`. Bits that stand for no technique are ignored.
inline std::string runProfileUseName(uint8_t use) {
    std::string s;
    const std::pair<uint8_t, const char *> names[] = {{kRunProfileLB, "lb"}, {kRunProfileSD, "sd"}, {kRunProfilePT, "pt"}};
    for (const auto &[bit, name] : names)
        if (use & bit) {
            if (!s.empty())
                s += ",";
            s += name;
        }
    return s.empty() ? "none" : s;
}

/// What recent runs observed of one unit.
///
/// `seen` and `hot` are masks over the window: bit 0 stands for the latest run that wrote the section, bit 1 for the
/// one before it, and so on. By convention a bit set in `hot` is also set in `seen`; a file that breaks this is
/// refused.
///
/// `ord`, `firstMs` and `hotMs` are running averages in which each new observation has half the weight. What the single
/// values mean is said at `ProfileObservation`.
struct ProfileRecord {
    ProfileKey key{};
    uint8_t seen = 0, hot = 0;
    uint64_t ord = 0, firstMs = 0;
    std::optional<uint64_t> hotMs;   ///< Averaged over the runs in which the unit was hot. Empty if no time is known.
    /// The name of the unit's first function, not escaped. It may be empty. Units are matched by `key`, not by this.
    std::string head;
};

/// The records that runs with one engine key have made of a program.
struct ProfileSection {
    std::string engine;   ///< The engine key as 64 lower-case hex digits.
    uint32_t runs = 0;    ///< How many runs have been merged into the section, including those outside the window.
    uint64_t runMs = 0;   ///< `ProfileSnapshot::runMs` of the snapshot merged last.
    int64_t written = 0;  ///< When the last merge was made, in seconds since the Unix epoch.
    std::vector<ProfileRecord> records;
};

/// The run profile of one program, as a value: what a profile file holds.
///
/// By convention no two sections have the same engine key and no two records of a section the same unit key. The struct
/// does not enforce it, but a file that breaks it is refused.
struct RunProfile {
    std::vector<ProfileSection> sections;
    /// Returns the section of the engine key `engine`, or null if there is none. The pointer is valid until `sections`
    /// is changed or this object is destroyed.
    const ProfileSection *section(llvm::StringRef engine) const {
        for (const ProfileSection &s : sections)
            if (s.engine == engine)
                return &s;
        return nullptr;
    }
    /// Returns the number of records in all sections together.
    size_t records() const {
        size_t n = 0;
        for (const ProfileSection &s : sections)
            n += s.records.size();
        return n;
    }
};

/// Whether a run found a unit to be hot.
///
/// `Seen` means that the unit was linked early enough to be judged (see `kProfileSettle`) and was not found hot. `Hot`
/// means that it was found hot, or that the run treats every unit it may optimise as hot. A unit that is neither is
/// left out of a snapshot.
enum class ProfileVerdict : uint8_t { Seen, Hot };

/// What one run has observed of one unit. The times are in milliseconds since `main` started.
struct ProfileObservation {
    ProfileKey key{};
    ProfileVerdict verdict = ProfileVerdict::Seen;
    /// `ord` is the unit's place, from 1, in the order in which the run linked the units it may optimise after `main`
    /// started. `firstMs` is when the unit was linked. Both are 0 if it was linked before `main` started. `hotMs` is
    /// meaningful only if `verdict` is `Hot`. It is when the unit was found hot, or the same as `firstMs` if the unit
    /// counts as hot without having been found so.
    uint64_t ord = 0, firstMs = 0, hotMs = 0;
    std::string head;     ///< As in `ProfileRecord`. Used only if `verdict` is `Hot`.
};

/// Observations that one run has made of its units up to some moment. Not every linked unit need be listed.
struct ProfileSnapshot {
    uint64_t runMs = 0;   ///< The moment, in milliseconds since `main` started.
    std::vector<ProfileObservation> observations;
};

/// The outcome of reading a program's profile file at the start of a run.
struct RunProfileRead {
    std::shared_ptr<const RunProfile> profile;   ///< Null if there was no file or it was not usable.
    std::string engine;    ///< This run's engine key, in the form of `ProfileSection::engine`.
    std::string ignored;   ///< Why a file that exists was not used. Empty if it was used or there was none.
    /// Returns the section of this run's engine key, or null if there is no profile or no such section. The pointer is
    /// valid while the profile that `profile` refers to exists.
    const ProfileSection *own() const { return profile ? profile->section(engine) : nullptr; }
};

/// What a record's window says about the next run.
///
/// `predicted` means that the unit is expected to be hot again, and `kRunProfileLB` acts on it. `confident` is a
/// stricter form of it, meant for `kRunProfilePT`, which is not built.
struct ProfileVote {
    bool predicted = false, confident = false;
};
/// Returns the vote for a record with the masks `seen` and `hot`.
///
/// The unit is predicted hot if it was hot in at least one run of the window and in at least half of the runs that saw
/// it. The vote is confident if, besides that, it was hot in at least two runs, one of them among the latest two.
inline ProfileVote profileVote(uint8_t seen, uint8_t hot) {
    ProfileVote v;
    const int h = std::popcount((unsigned)hot), s = std::popcount((unsigned)seen);
    v.predicted = hot != 0 && 2 * h >= s;
    v.confident = v.predicted && h >= 2 && (hot & 0b11) != 0;
    return v;
}

/// Returns `old` with one more run added to the section of the engine key `engine`: the run that `s` describes. `now`
/// is the time of the merge, in seconds since the Unix epoch. The section is created if it is missing, and the other
/// sections are copied unchanged.
///
/// Each call counts as a run, so `old` must not already include this run. A run that writes several times passes the
/// profile it began with each time, together with its latest snapshot.
///
/// In the section, every record's window moves on by one run. A unit found hot gets a record if it has none; one that
/// was only seen does not. A unit listed twice in `s` counts once. Records that no run of the window saw are dropped,
/// and so are those beyond `kProfileRecordsMax`, in the order that `profileKeepsBefore` gives.
RunProfile mergeRunProfile(const RunProfile &old, llvm::StringRef engine, const ProfileSnapshot &s,
                           int64_t now);

/// Returns the bytes of a profile file for `p`, leaving out what does not fit the limits. `own` is the engine key of
/// the section to keep longest.
///
/// The records of a section are written in the order of `profileKeepsBefore`, and those beyond `kProfileRecordsMax` are
/// left out. A head longer than `kProfileHeadMax` is written as empty. While there are more than `kProfileSectionsMax`
/// sections, or the file would be larger than `kProfileMaxBytes`, the least recently written section other than `own`
/// is left out. If `own` alone is still too large, its last records are left out too.
///
/// Only counts and sizes are limited here. The other rules of the format, such as the bounds on numbers and `hot` being
/// within `seen`, are not checked. If what is written breaks one of them, `decodeRunProfile` refuses the file.
std::string encodeRunProfile(const RunProfile &p, llvm::StringRef own);

/// Returns the profile held in `bytes`, the whole content of a profile file. If they are not a complete and well-formed
/// file within the limits on size and contents, returns an error whose message is the reason.
llvm::Expected<RunProfile> decodeRunProfile(llvm::StringRef bytes);

/// Returns whether `a` is to be kept in preference to `b` when a section has too many records.
///
/// The record that was hot more recently comes first, then the one hot in more runs of the window, then the one with
/// the smaller key. A record that was not hot in the window comes after all that were.
bool profileKeepsBefore(const ProfileRecord &a, const ProfileRecord &b);

/// Returns `s` as it is written in a file, on one line and in printable ASCII. A backslash becomes `\\`, a newline
/// `\n`, and any other byte below 0x20 or from 0x7f up `\xHH`, with two lower-case hex digits.
///
/// The cache's `escapeKeyValue` follows the same rules, and the cache uses `unescapeProfileHead` to undo it, so the two
/// must stay the same.
std::string escapeProfileHead(llvm::StringRef s);
/// Returns the text that `escapeProfileHead` turned into `s`.
///
/// Text that is not a valid escape is not reported. A backslash that begins no known escape is kept as it is, and `\x`
/// followed by two characters that are not both hex digits gives a zero byte.
std::string unescapeProfileHead(llvm::StringRef s);

} // namespace eco::run::cache

#endif // ECO_RUN_PROFILE_H
