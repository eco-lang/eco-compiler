//===- EcoRunProfile.h - Run profiles kept between runs (JitRunProfile) ---===//
//
// The run profile of plans/jit-runtime-opt-02-cached-profiles.md (JITC_007): one file per
// program in the cache directory, `<D>/v1/last/<profile id>.prof`, holding per engine key (a
// section) one record per unit that was hot in one of the section's last kProfileWindowRuns
// runs, keyed by the unit's tier-0 entry key (JITC_001), so an edited unit has no record.
//
// The format (text, version 1, every line ends with '\n'):
//
//   eco-run-profile=1
//   section engine=<engine key hex> runs=<n> run_ms=<n> written=<unix s>
//   u <unit key hex> seen=<2 hex> hot=<2 hex> ord=<n> first_ms=<n> hot_ms=<n|-> head=<escaped>
//   ...
//   end <BLAKE3 hex of every byte before this line>
//
// Unknown line kinds and unknown `key=value` fields of a `u` line are ignored; `head=` is the
// rest of its line. Any file breaking a bound, without its `end` line or failing its digest is
// absent as a whole (never partly used).
//
// This header and EcoRunProfile.cpp use LLVM Support only (the cache library's rule): the engine
// includes it through EcoUnitCache.h and uses only its types and inline functions (ecoc links the
// engine without the cache library).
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

// Design 3-6 of the plan. The low-bar divisor is kProfileLowBarDivisor in EcoTiering.h.
inline constexpr unsigned kProfileWindowRuns = 8;
inline constexpr unsigned kProfileSectionsMax = 4;
inline constexpr unsigned kProfileRecordsMax = 16384;
inline constexpr size_t kProfileHeadMax = 1024;            // bytes of a head, unescaped
inline constexpr uint64_t kProfileMaxBytes = 4ull << 20;   // the whole file
inline constexpr unsigned kProfileFilesMax = 32;           // .prof files per cache directory
inline constexpr unsigned kProfilePredictMax = 4096;       // predicted units per run
inline constexpr unsigned kProfilePrepareMax = 1024;       // PT candidates per run (PT not built)
inline constexpr int64_t kProfileMaxAgeSeconds = 30 * 24 * 3600;
inline constexpr std::chrono::milliseconds kProfileFirstSnapshot{1000};
inline constexpr std::chrono::milliseconds kProfileSnapshotPeriod{2000};
inline constexpr std::chrono::milliseconds kProfileSettle{4000};
inline constexpr uint64_t kProfileOrdLimit = 1ull << 32;   // `ord` < 2^32
inline constexpr uint64_t kProfileMsLimit = 1ull << 40;    // every ms field < 2^40

// A unit key: the unit's tier-0 entry key (BLAKE3-256; eco::jit::Digest).
using ProfileKey = std::array<uint8_t, 32>;

/**
 * ECO_RUN_KEEP_PROFILE (Design 11): `Off` neither reads nor writes; `Record` reads the old
 * profile (the base of its merge) and writes, using nothing; `On` reads, uses the techniques the
 * run allows and writes.
 */
enum class RunProfileMode : uint8_t { Off, Record, On };
inline const char *runProfileModeName(RunProfileMode m) {
    return m == RunProfileMode::On ? "on" : m == RunProfileMode::Record ? "record" : "off";
}
// "off", "record" or "on"; false for anything else.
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

// The techniques (Design 7-9) as bits of `RunProfileUse`.
inline constexpr uint8_t kRunProfileLB = 1;   // the low bar and early tier facts
inline constexpr uint8_t kRunProfileSD = 2;   // seeding speculation in last run's order
inline constexpr uint8_t kRunProfilePT = 4;   // prepared tier-1 (not built: OD4)
// The techniques `on` uses in the product (Design 11): LB and SD, by the user's rulings of
// 2026-12-21 (after quiet runs: LB + SD -4.5 % on the warm self-compile against no run
// profile; "Yes ship SD as well as LB"). Test hosts choose with ECO_RUN_TIER_TEST_RUNPROF.
inline constexpr uint8_t kRunProfileKeptUse = kRunProfileLB | kRunProfileSD;
// The mode when ECO_RUN_KEEP_PROFILE is not set: `on`, by the user's OD2 ruling of 2026-12-21
// ("Turn the run profile on by default").
inline constexpr const char *kRunProfileDefaultMode = "on";
// "lb,sd,pt" (any order, any subset, "none" for none); false on anything else.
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

/**
 * One record: a unit of the section, with its 8-run masks (bit 0 = the latest run that wrote
 * the section; `hot` implies `seen`) and the decayed means of its first-call ordinal and times.
 */
struct ProfileRecord {
    ProfileKey key{};
    uint8_t seen = 0, hot = 0;
    uint64_t ord = 0, firstMs = 0;
    std::optional<uint64_t> hotMs;
    std::string head;   // unescaped; a hint only (empty when too long)
};

struct ProfileSection {
    std::string engine;   // the engine key's hex
    uint32_t runs = 0;
    uint64_t runMs = 0;
    int64_t written = 0;  // unix seconds
    std::vector<ProfileRecord> records;
};

struct RunProfile {
    std::vector<ProfileSection> sections;
    // The section of `engine`, or null. (Inline: the engine, which links no cache library,
    // calls it through RunProfileRead::own.)
    const ProfileSection *section(llvm::StringRef engine) const {
        for (const ProfileSection &s : sections)
            if (s.engine == engine)
                return &s;
        return nullptr;
    }
    size_t records() const {
        size_t n = 0;
        for (const ProfileSection &s : sections)
            n += s.records.size();
        return n;
    }
};

/**
 * What a run observed of one unit (Design 2): `Hot` (a detector verdict at the unit's bar, or
 * forced), `Seen` (no verdict, first called at least the settle time before the snapshot).
 * Units observed `None` are not listed.
 */
enum class ProfileVerdict : uint8_t { Seen, Hot };

struct ProfileObservation {
    ProfileKey key{};
    ProfileVerdict verdict = ProfileVerdict::Seen;
    uint64_t ord = 0, firstMs = 0, hotMs = 0;   // hotMs only when Hot
    std::string head;                           // only when Hot (it may create a record)
};

/**
 * One snapshot of the run (built on the monitor thread, Design 5).
 */
struct ProfileSnapshot {
    uint64_t runMs = 0;   // ms from main to the snapshot
    std::vector<ProfileObservation> observations;
};

/**
 * The profile as the cache's reader read it at the cache's opening (Design 6): `profile` is
 * null when there was none or it was refused (`ignored` then says why, empty for "absent");
 * `engine` is this run's engine key hex, whose section the engine joins.
 */
struct RunProfileRead {
    std::shared_ptr<const RunProfile> profile;
    std::string engine;
    std::string ignored;
    const ProfileSection *own() const { return profile ? profile->section(engine) : nullptr; }
};

/**
 * The votes of one record (Design 4): predicted (LB) when hot in at least one run of the window
 * and in at least half of the runs that saw it; confident (PT) when also hot in two runs of the
 * window, one of them among its last two.
 */
struct ProfileVote {
    bool predicted = false, confident = false;
};
inline ProfileVote profileVote(uint8_t seen, uint8_t hot) {
    ProfileVote v;
    const int h = std::popcount((unsigned)hot), s = std::popcount((unsigned)seen);
    v.predicted = hot != 0 && 2 * h >= s;
    v.confident = v.predicted && h >= 2 && (hot & 0b11) != 0;
    return v;
}

// The merge of Design 4: `old` with the run's snapshot `s` folded into the section of `engine`
// (created if missing; the other sections are copied unchanged), `written` set to `now`. Pure:
// every write of one run merges the same `old` with its latest snapshot, so no run counts twice.
RunProfile mergeRunProfile(const RunProfile &old, llvm::StringRef engine, const ProfileSnapshot &s,
                           int64_t now);

// The bytes of `p` within every bound (Design 3): at most kProfileRecordsMax records per section
// (in eviction order), at most kProfileSectionsMax sections (the least recently written other
// than `own` dropped first), heads over kProfileHeadMax written empty, then while the file
// exceeds kProfileMaxBytes the least recently written section other than `own`, then `own`'s
// records in eviction order. A file it writes is one `decodeRunProfile` accepts.
std::string encodeRunProfile(const RunProfile &p, llvm::StringRef own);

// Parses and checks a profile file (Design 3, "Security and robustness"); an error, with the
// reason, for anything that is not a complete, well-formed file within the bounds.
llvm::Expected<RunProfile> decodeRunProfile(llvm::StringRef bytes);

// The eviction rank of a record (Design 4 step 5): records are kept in this order and dropped
// from its end: newest hot bit first, then most hot bits, then by key.
bool profileKeepsBefore(const ProfileRecord &a, const ProfileRecord &b);

// The head escape of the file (escapeKeyValue's rules: `\` as `\\`, newline as `\n`, other bytes
// below 0x20 or from 0x7f as `\xHH`) and its inverse.
std::string escapeProfileHead(llvm::StringRef s);
std::string unescapeProfileHead(llvm::StringRef s);

} // namespace eco::run::cache

#endif // ECO_RUN_PROFILE_H
