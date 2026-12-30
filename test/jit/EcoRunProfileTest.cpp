//===- EcoRunProfileTest.cpp - The run profile's file library -------------===//
//
// A run profile records which units of a program (a unit is one or more functions compiled together) were hot in its
// recent runs, so that a later run can optimise those units sooner. A file misread or used in part, or a run merged
// wrongly, would steer that later run by wrong facts. The program could still give the right results, so its output
// need not show the mistake.
// These tests check the functions of EcoRunProfile.h that encode, decode and merge run profiles, and those that predict
// from them and read their settings.
//
// A unit is hot in a run that found it busy enough to be worth optimising, or that counts every unit it may optimise as
// hot. A profile is divided into sections, each for one engine key, which stands for the build of eco-run, the
// processor and the settings that affect compiled code. A section holds records, each for one unit. A record has a
// head, which is the name of the unit's first function, and two masks, which say in which of the last eight runs merged
// into the section the unit was seen and in which it was hot.
//
// The tests work on values and strings in memory, and use no file and no thread. `engineN` makes the engine keys from
// numbers, and `rec` and `snap` make records and snapshots from numbers. The files written by hand give any records as
// text. A file ends with a digest of all that is before it, and the decoder checks it before it looks at any other
// line. A test that alters a file or writes one by hand therefore calls `reseal` to give it the right digest when the
// decoder is to look at the lines themselves.
//
// This file has no `main`. It is linked into the program eco-run-cache-test (run by the target run-eco-run-cache-test),
// which is not built on Windows and which calls `runProfileLibraryCases`. That reports five cases:
//
// - ProfileRoundTrip: two sections come back from encoding and decoding with equal fields, a head with escaped
//   characters among them. An added line of an unknown kind and an added unknown field change nothing. A file written
//   by hand with its fields in another order is accepted, and four of its values are checked.
// - ProfileRefused: 17 malformed files are refused, and so are 1,000 copies of a good file with one byte changed. The
//   good file, a file without sections and a head of exactly `kProfileHeadMax` bytes are accepted.
// - ProfileEncoderFits: four sections, each too large for a file by itself, are cut down to a file within
//   `kProfileMaxBytes` that holds only the run's own section, and in it only units hot in the latest run. A section of
//   `kProfileRecordsMax` records with short heads keeps all of them.
// - ProfileMergeVotes: the masks after one and three merged runs, the prediction for chosen masks, records dropped
//   after eight runs without their units, a run with another engine key that neither counts in the first section nor
//   adds its unit there, and the least recently written of five sections left out of the file.
// - ProfileSwitches: some texts that the parsers of the mode and of the techniques accept or refuse, and one name.
//
// Among what is not tested: which reason a refusal gives; a duplicate section, a section without an engine key, a
// record seen in no run, and bad values of `runs`, `run_ms`, `written` and `hot_ms`; the average of unequal values, and
// `hotMs` after a merge; a merge into a section that is already full; the modes `off` and `on` and the technique `pt`.
//
//===----------------------------------------------------------------------===//

#include "EcoRunProfile.h"

#include "llvm/Support/BLAKE3.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace rp = eco::run::cache;

namespace {

/// Receives the outcome of one case: its name, whether it passed, and a text to show if it failed. The cases call it on
/// the thread that runs them.
using Result = std::function<void(const std::string &, bool, const std::string &)>;

/// Returns the key of the made-up unit `n`: the BLAKE3 hash of `unit-<n>`.
rp::ProfileKey keyN(unsigned n) {
    rp::ProfileKey k{};
    const std::string s = "unit-" + std::to_string(n);
    const auto d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(s.data()), s.size()));
    std::copy(d.begin(), d.end(), k.begin());
    return k;
}

/// Returns a well-formed engine key for the number `n`: its decimal digits, padded with zeros to 64.
std::string engineN(unsigned n) {
    std::string e(64, '0');
    const std::string t = std::to_string(n);
    e.replace(64 - t.size(), t.size(), t);
    return e;
}

/// Returns a record of unit `n` with the masks `seen` and `hot`. The other numbers are multiples of `n`, except that
/// `hotMs` is empty if `hot` is 0. An empty `head` stands for the head `f<n>`.
rp::ProfileRecord rec(unsigned n, uint8_t seen, uint8_t hot, const std::string &head = "") {
    rp::ProfileRecord r;
    r.key = keyN(n);
    r.seen = seen;
    r.hot = hot;
    r.ord = n;
    r.firstMs = 10 * n;
    if (hot)
        r.hotMs = 20 * n;
    r.head = head.empty() ? "f" + std::to_string(n) : head;
    return r;
}

/// Returns whether `a` and `b` have the same sections with the same records, comparing every field. The order of the
/// sections and of the records does not matter. No engine key may occur twice in a profile, and no unit key twice in a
/// section.
bool sameRecords(const rp::RunProfile &a, const rp::RunProfile &b) {
    if (a.sections.size() != b.sections.size())
        return false;
    for (const rp::ProfileSection &sa : a.sections) {
        const rp::ProfileSection *sb = b.section(sa.engine);
        if (!sb || sb->runs != sa.runs || sb->runMs != sa.runMs || sb->written != sa.written ||
            sb->records.size() != sa.records.size())
            return false;
        for (const rp::ProfileRecord &ra : sa.records) {
            bool found = false;
            for (const rp::ProfileRecord &rb : sb->records)
                if (rb.key == ra.key) {
                    found = rb.seen == ra.seen && rb.hot == ra.hot && rb.ord == ra.ord &&
                            rb.firstMs == ra.firstMs && rb.hotMs == ra.hotMs && rb.head == ra.head;
                    break;
                }
            if (!found)
                return false;
        }
    }
    return true;
}

/// Returns `text` with an end line that holds the right digest of what is before it. The new line replaces everything
/// from the last `end ` in `text`, or is added if there is none.
std::string reseal(const std::string &text) {
    const size_t at = text.rfind("end ");
    std::string body = at == std::string::npos ? text : text.substr(0, at);
    const auto d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(body.data()), body.size()));
    static const char hx[] = "0123456789abcdef";
    std::string h;
    for (uint8_t c : d) {
        h += hx[c >> 4];
        h += hx[c & 15];
    }
    return body + "end " + h + "\n";
}

/// Returns the decoder's reason for refusing `bytes`, or an empty string if it accepts them.
std::string refusal(const std::string &bytes) {
    auto p = rp::decodeRunProfile(bytes);
    if (p)
        return "";
    return llvm::toString(p.takeError());
}

/// Returns a snapshot taken at `runMs` that lists the units numbered in `obs` with their verdicts. As in `rec`, the
/// other numbers are multiples of the unit's number. A unit that is only seen has no head, and 0 as its `hotMs`.
rp::ProfileSnapshot snap(std::vector<std::pair<unsigned, rp::ProfileVerdict>> obs, uint64_t runMs = 5000) {
    rp::ProfileSnapshot s;
    s.runMs = runMs;
    for (auto [n, v] : obs) {
        rp::ProfileObservation o;
        o.key = keyN(n);
        o.verdict = v;
        o.ord = n;
        o.firstMs = 10 * n;
        o.hotMs = v == rp::ProfileVerdict::Hot ? 20 * n : 0;
        if (v == rp::ProfileVerdict::Hot)
            o.head = "f" + std::to_string(n);
        s.observations.push_back(o);
    }
    return s;
}

/// Returns the record of unit `n` in the section `engine` of `p`, or null if there is no such section or record. The
/// pointer is valid until the sections or records of `p` are changed or `p` is destroyed.
const rp::ProfileRecord *find(const rp::RunProfile &p, const std::string &engine, unsigned n) {
    const rp::ProfileSection *s = p.section(engine);
    if (!s)
        return nullptr;
    for (const rp::ProfileRecord &r : s->records)
        if (r.key == keyN(n))
            return &r;
    return nullptr;
}

} // namespace

// Besides calling `result`, this prints to stdout how long some of the encoding and decoding in ProfileEncoderFits
// took, which no case checks.
void runProfileLibraryCases(const Result &result) {
    const std::string E1 = engineN(1), E2 = engineN(2);
    {
        rp::RunProfile p;
        rp::ProfileSection s;
        s.engine = E1;
        s.runs = 3;
        s.runMs = 12345;
        s.written = 1700000000;
        s.records = {rec(1, 0x07, 0x05), rec(2, 0x01, 0x00), rec(3, 0x03, 0x01, "a b\\c\nd\x01")};
        p.sections.push_back(s);
        rp::ProfileSection s2 = s;
        s2.engine = E2;
        s2.records = {rec(4, 0xff, 0x80)};
        p.sections.push_back(s2);
        const std::string text = rp::encodeRunProfile(p, E1);
        auto back = rp::decodeRunProfile(text);
        bool ok = back && sameRecords(p, *back);
        if (!back)
            llvm::consumeError(back.takeError());
        // A line of an unknown kind before the first record, and an unknown field in that record.
        std::string t2 = text;
        const std::string u2 = "u " + std::string(64, 'a') + " zz=1 hot=00 head=x\n";
        t2.insert(t2.find("\nu ") + 1, "x-future some thing\n");
        size_t at = t2.find(" seen=");
        t2.insert(at, " future=7");
        auto back2 = rp::decodeRunProfile(reseal(t2));
        ok = ok && back2 && sameRecords(p, *back2);
        if (!back2)
            llvm::consumeError(back2.takeError());
        // Fields in another order than the encoder's, and a head that contains a space.
        std::string t3 = "eco-run-profile=1\nsection written=5 engine=" + E1 + " runs=1 run_ms=9\nu " +
                         std::string(64, 'b') + " hot=01 first_ms=3 seen=01 ord=2 hot_ms=4 head=h h\n";
        auto back3 = rp::decodeRunProfile(reseal(t3));
        ok = ok && back3 && back3->sections.size() == 1 && back3->sections[0].records.size() == 1 &&
             back3->sections[0].records[0].head == "h h" && back3->sections[0].records[0].ord == 2 &&
             back3->sections[0].runs == 1 && back3->sections[0].written == 5;
        if (!back3)
            llvm::consumeError(back3.takeError());
        result("ProfileRoundTrip", ok, text.substr(0, 400));
    }
    {
        rp::RunProfile p;
        rp::ProfileSection s;
        s.engine = E1;
        s.runs = 1;
        s.records = {rec(1, 1, 1), rec(2, 1, 0)};
        p.sections.push_back(s);
        const std::string good = rp::encodeRunProfile(p, E1);
        const std::string k = std::string(64, 'c');
        // Returns a file whose digest is right, with one section that holds the lines `line`.
        auto withRecord = [&](const std::string &line) {
            return reseal("eco-run-profile=1\nsection engine=" + E1 + " runs=1\n" + line);
        };
        std::vector<std::pair<std::string, std::string>> cases = {
            {"wrong version", reseal("eco-run-profile=2\nsection engine=" + E1 + "\n")},
            {"no end", good.substr(0, good.rfind("end "))},
            {"wrong end", good.substr(0, good.size() - 3) + "00\n"},
            {"truncated", good.substr(0, good.size() - 1)},
            {"too large", reseal("eco-run-profile=1\n" + std::string(rp::kProfileMaxBytes, 'x') + "\n")},
            {"bad hex", withRecord("u " + std::string(64, 'g') + " seen=01 hot=01 head=x\n")},
            {"short key", withRecord("u abc seen=01 hot=01 head=x\n")},
            {"ord out of range", withRecord("u " + k + " seen=01 hot=01 ord=4294967296 head=x\n")},
            {"ms out of range", withRecord("u " + k + " seen=01 hot=01 first_ms=1099511627776 head=x\n")},
            {"hot without seen", withRecord("u " + k + " seen=01 hot=02 head=x\n")},
            {"no seen", withRecord("u " + k + " hot=01 head=x\n")},
            {"mask width", withRecord("u " + k + " seen=1 hot=01 head=x\n")},
            {"head 1025", withRecord("u " + k + " seen=01 hot=01 head=" + std::string(1025, 'h') + "\n")},
            {"record first", reseal("eco-run-profile=1\nu " + k + " seen=01 hot=01 head=x\n")},
            {"duplicate key", withRecord("u " + k + " seen=01 hot=01 head=x\nu " + k + " seen=01 hot=01 head=y\n")},
        };
        {
            std::string many = "eco-run-profile=1\nsection engine=" + E1 + "\n";
            for (unsigned i = 0; i <= rp::kProfileRecordsMax; ++i) {
                const rp::ProfileKey key = keyN(i);
                static const char hx[] = "0123456789abcdef";
                std::string h;
                for (uint8_t c : key) {
                    h += hx[c >> 4];
                    h += hx[c & 15];
                }
                many += "u " + h + " seen=01 hot=01 head=\n";
            }
            cases.push_back({"16385 records", reseal(many)});
            std::string five = "eco-run-profile=1\n";
            for (unsigned i = 0; i < 5; ++i)
                five += "section engine=" + engineN(10 + i) + "\n";
            cases.push_back({"5 sections", reseal(five)});
        }
        bool ok = refusal(good).empty() && refusal(rp::encodeRunProfile(rp::RunProfile{}, E1)).empty();
        std::string why;
        for (auto &[name, bytes] : cases) {
            const std::string r = refusal(bytes);
            if (r.empty()) {
                ok = false;
                why += name + " accepted; ";
            }
        }
        // Exactly at the limit. ProfileEncoderFits decodes a section with the largest number of records.
        if (!refusal(withRecord("u " + k + " seen=01 hot=01 head=" + std::string(1024, 'h') + "\n")).empty()) {
            ok = false;
            why += "head 1024 refused; ";
        }
        // The digest is not made right again, so these files are refused before their records are parsed.
        std::mt19937 rng(7);
        unsigned mutated = 0;
        for (int i = 0; i < 1000; ++i) {
            std::string m = good;
            const size_t at = rng() % m.size();
            m[at] = (char)(m[at] ^ (1 + rng() % 255));
            auto d = rp::decodeRunProfile(m);
            if (d) {
                ok = false;
                why += "mutation at " + std::to_string(at) + " accepted; ";
                break;
            }
            llvm::consumeError(d.takeError());
            ++mutated;
        }
        result("ProfileRefused", ok && mutated == 1000, why);
    }
    {
        rp::RunProfile p;
        for (unsigned s = 0; s < 4; ++s) {
            rp::ProfileSection sec;
            sec.engine = engineN(100 + s);
            sec.written = 1000 + s;
            for (unsigned i = 0; i < rp::kProfileRecordsMax; ++i)
                sec.records.push_back(rec(s * 100000 + i, 0x0f, (uint8_t)(i % 3 == 0 ? 0x01 : 0x02),
                                          std::string(1024, (char)('a' + i % 26))));
            p.sections.push_back(std::move(sec));
        }
        const std::string own = engineN(101);
        const auto t0 = std::chrono::steady_clock::now();
        const std::string text = rp::encodeRunProfile(p, own);
        const auto t1 = std::chrono::steady_clock::now();
        auto back = rp::decodeRunProfile(text);
        const auto t2 = std::chrono::steady_clock::now();
        bool ok = text.size() <= rp::kProfileMaxBytes && back;
        std::string why = std::to_string(text.size()) + " bytes";
        if (back) {
            ok = ok && back->sections.size() == 1 && back->sections[0].engine == own &&
                 !back->sections[0].records.empty();
            // A third of the records are hot in the latest run, and the rest in the run before it. That third alone
            // is too large for the file, so none of the rest may be kept.
            size_t newest = 0;
            for (const rp::ProfileRecord &r : back->sections[0].records)
                newest += (r.hot & 1) != 0;
            ok = ok && newest == back->sections[0].records.size();
            why += ", " + std::to_string(back->sections[0].records.size()) + " records kept";
        } else {
            why += ": " + llvm::toString(back.takeError());
        }
        // With short heads, the largest number of records fits.
        rp::RunProfile q;
        rp::ProfileSection sec;
        sec.engine = own;
        for (unsigned i = 0; i < rp::kProfileRecordsMax; ++i)
            sec.records.push_back(rec(i, 0xff, 0xff, "Some.Module.function" + std::to_string(i)));
        q.sections.push_back(sec);
        const std::string qt = rp::encodeRunProfile(q, own);
        const auto t3 = std::chrono::steady_clock::now();
        auto qb = rp::decodeRunProfile(qt);
        const auto t4 = std::chrono::steady_clock::now();
        ok = ok && qb && qb->sections[0].records.size() == rp::kProfileRecordsMax;
        if (!qb)
            llvm::consumeError(qb.takeError());
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::printf("  ProfileEncoderFits: maximal encode %.1f ms, decode %.1f ms (%zu bytes); "
                    "16,384-record file %zu bytes, decode %.1f ms\n",
                    ms(t0, t1), ms(t1, t2), text.size(), qt.size(), ms(t3, t4));
        result("ProfileEncoderFits", ok, why);
    }
    {
        bool ok = true;
        std::string why;
        auto check = [&](bool c, const std::string &w) {
            if (!c) {
                ok = false;
                why += w + "; ";
            }
        };
        using V = rp::ProfileVerdict;
        // Run 1: units 1 and 3 hot, unit 2 only seen, which must not create a record.
        rp::RunProfile p0;
        rp::RunProfile p1 = rp::mergeRunProfile(p0, E1, snap({{1, V::Hot}, {2, V::Seen}, {3, V::Hot}}), 100);
        check(p1.section(E1) && p1.section(E1)->runs == 1 && p1.section(E1)->records.size() == 2, "run 1 records");
        check(find(p1, E1, 1) && find(p1, E1, 1)->seen == 1 && find(p1, E1, 1)->hot == 1, "run 1 masks");
        // A later snapshot of the same run is merged with the profile the run began with, so the run counts once.
        rp::RunProfile p1b = rp::mergeRunProfile(p0, E1, snap({{1, V::Hot}, {3, V::Hot}}, 7000), 101);
        check(p1b.section(E1)->runs == 1 && find(p1b, E1, 1)->hot == 1, "no double count");
        // Run 2: unit 1 seen, unit 3 hot. Run 3: unit 1 seen, unit 3 not listed.
        rp::RunProfile p2 = rp::mergeRunProfile(p1, E1, snap({{1, V::Seen}, {3, V::Hot}}), 200);
        rp::RunProfile p3 = rp::mergeRunProfile(p2, E1, snap({{1, V::Seen}}), 300);
        const rp::ProfileRecord *r1 = find(p3, E1, 1), *r3 = find(p3, E1, 3);
        check(r1 && r1->seen == 0b111 && r1->hot == 0b100, "unit 1 masks after 3 runs");
        check(r3 && r3->seen == 0b110 && r3->hot == 0b110, "unit 3 masks after 3 runs");
        // Unit 1 was hot in one of the three runs that saw it, which is less than half. Unit 3 was hot in both runs
        // that saw it, one of them among the latest two.
        check(!rp::profileVote(r1->seen, r1->hot).predicted, "unit 1 predicted");
        check(rp::profileVote(r3->seen, r3->hot).predicted && rp::profileVote(r3->seen, r3->hot).confident,
              "unit 3 votes");
        // One hot run can be enough to predict. To be confident takes two, one of them among the latest two.
        check(rp::profileVote(0x01, 0x01).predicted && !rp::profileVote(0x01, 0x01).confident, "one hot run");
        check(rp::profileVote(0x03, 0x02).predicted && !rp::profileVote(0x03, 0x02).confident, "1 of 2");
        check(!rp::profileVote(0x07, 0x04).predicted, "1 of 3");
        check(rp::profileVote(0x0c, 0x0c).predicted && !rp::profileVote(0x0c, 0x0c).confident,
              "two hot runs, neither in the last two");
        check(!rp::profileVote(0x00, 0x00).predicted, "nothing");
        // A unit hot in two runs, and in no snapshot after them. The vote must be confident after the second hot run
        // and after one more run, and then lapse, so that nothing can rest on it for long without a new observation.
        // The masks are shifted here by hand, not by a merge. The PT in the message is `kRunProfilePT`, the technique
        // the confident vote is meant for, which is not built.
        {
            uint8_t seen = 0b11, hot = 0b11;
            int confidentRuns = 0;
            for (int run = 0; run < 4; ++run) {
                if (rp::profileVote(seen, hot).confident)
                    ++confidentRuns;
                else
                    break;
                seen = (uint8_t)(seen << 1);
                hot = (uint8_t)(hot << 1);
            }
            check(confidentRuns == 2, "PT runs before the re-check: " + std::to_string(confidentRuns));
        }
        // Both runs that listed unit 3 gave the same numbers, so this shows only that averaging equal values keeps
        // them.
        check(r3->ord == 3 && r3->firstMs == 30, "means of equal values");
        // A run with another engine key does not count in E1's section or add its unit there.
        rp::RunProfile p4 = rp::mergeRunProfile(p3, E2, snap({{9, V::Hot}}), 400);
        check(p4.section(E1) && p4.section(E2) && p4.section(E1)->runs == 3 && !find(p4, E1, 9) &&
                  find(p4, E2, 9),
              "sections apart");
        // After eight runs that do not list the units, no run of the window has seen them.
        rp::RunProfile p5 = p3;
        for (int i = 0; i < 8; ++i)
            p5 = rp::mergeRunProfile(p5, E1, snap({}), 500 + i);
        check(p5.section(E1)->records.empty(), "aged out");
        // The merge keeps a fifth section. The encoder leaves out the one written least recently.
        rp::RunProfile p6;
        for (unsigned s = 0; s < 5; ++s)
            p6 = rp::mergeRunProfile(p6, engineN(200 + s), snap({{s, V::Hot}}), 1000 + s);
        auto d6 = rp::decodeRunProfile(rp::encodeRunProfile(p6, engineN(204)));
        check(d6 && d6->sections.size() == 4 && !d6->section(engineN(200)) && d6->section(engineN(204)),
              "fifth section");
        if (!d6)
            llvm::consumeError(d6.takeError());
        result("ProfileMergeVotes", ok, why);
    }
    {
        bool ok = true;
        uint8_t u = 0;
        rp::RunProfileMode m;
        ok = ok && rp::parseRunProfileUse("lb,sd", u) && u == (rp::kRunProfileLB | rp::kRunProfileSD);
        ok = ok && rp::parseRunProfileUse("none", u) && u == 0 && !rp::parseRunProfileUse("lb,", u) &&
             !rp::parseRunProfileUse("xx", u);
        ok = ok && rp::parseRunProfileMode("record", m) && m == rp::RunProfileMode::Record &&
             !rp::parseRunProfileMode("yes", m) && !rp::parseRunProfileMode("", m);
        ok = ok && rp::runProfileUseName(rp::kRunProfileSD | rp::kRunProfileLB) == "lb,sd";
        result("ProfileSwitches", ok, "the switch parsers");
    }
}
