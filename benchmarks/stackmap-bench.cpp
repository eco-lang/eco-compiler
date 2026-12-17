// Measures and checks the runtime's stack map table (runtime/src/allocator/StackMap.cpp) against the
// stack map section of a real ELF binary, as plans/lazy-stackmap-index.md describes (measurement M2),
// and, from arm 5 on, against many sections added one by one
// (plans/eco-run-jit-04-multi-section-stackmap.md).
//
// It reads `.llvm_stackmaps` from the file (not from a running image), decodes it with its own
// reference decoder, independent of `StackMap`, and then, through the `StackMap` API selected by
// `BENCH_API`, times the parse, the first query and the lookups a stack walk makes. With `--verify` it
// compares every record with the reference; with `--threads N` it runs the first query and the lookups
// from N threads at once (for ThreadSanitizer builds). If every function address in the section is 0
// (a PIE, whose stack map is relocated at load), it first gives the functions distinct synthetic
// addresses and prints `synthetic addresses: yes`.
//
// BENCH_API selects the API generation the source tree has:
//   0  the eager parser:        parse, hasRecords, findRecord -> const StackMapRecord*
//   1  PR #41 as submitted:     parseInPlace, hasRecords, findRecord -> const StackMapRecord*
//   2  plan steps 2 and 3:      parseInPlace, lookup(), StackMapLookup::find -> const StackMapRecord*
//   4  plan step 4 (final):     parseInPlace, lookup(), StackMapLookup::find -> StackMapRecordRef
//   5  several sections:        arm 4, plus addSection, removeSection(s), verifySections, and:
//        --sections N       re-serialize the records into N sections of contiguous functions (N = 0:
//                           one section per blob of the file) and add them (Ownership::Borrow)
//        --synthetic N,R    instead of an ELF: N sections of R records, dense function addresses
//        --add-threads T    spread the adds over T threads; --shuffle: add in a fixed random order
//        --interleave       with --sections N: deal the functions round-robin (every span overlaps)
//        --churn            with --threads N (N >= 2): thread 0 removes and re-adds the last section
//                           (the last 300 when there are more than 400, so each round crosses a merge)
//                           1,000 times while the others look every section up; prints `churn OK`
//      It prints add_us, add_mean_us, add_max_us, first_query_us, hit_ns, miss_ns, outside_ns,
//      lookup_ns and heap_per_section (glibc).
//
// Build against the tree to measure (the eager arm against a copy of the old StackMap.hpp/.cpp):
//   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=5 -Iruntime/src/allocator \
//       benchmarks/stackmap-bench.cpp runtime/src/allocator/StackMap.cpp -pthread -o stackmap-bench
// Run:
//   stackmap-bench <elf> [--verify] [--threads N] [--passes K]
//   stackmap-bench (<elf> | --synthetic N,R) [--sections N] [--interleave] [--add-threads T] [--shuffle]
//       [--verify] [--threads N --churn]                                                   (arm 5)
// ThreadSanitizer (g++; the clang here has no TSan runtime):
//   g++ -std=c++20 -O1 -g -fsanitize=thread -DBENCH_API=5 ... -o stackmap-bench-tsan
//
// Linux only (reads ELF64 with <elf.h>).

#include "StackMap.hpp"

#include <elf.h>
#include <malloc.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <latch>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifndef BENCH_API
#error "define BENCH_API (0, 1, 2, 4 or 5)"
#endif

using Elm::StackMap;
using Elm::StackMapLocation;

namespace {

// ---------------------------------------------------------------------------------------------
// The API adapters: parse, the first query, and visiting one record's locations.
// ---------------------------------------------------------------------------------------------

bool doParse(StackMap& m, const uint8_t* data, size_t size) {
#if BENCH_API == 0
    return m.parse(data, size, 0);
#else
    return m.parseInPlace(data, size, 0);
#endif
}

bool firstQuery(const StackMap& m) {
#if BENCH_API <= 1
    return m.hasRecords();
#else
    return !m.lookup().empty();
#endif
}

// What one walk holds while it looks frames up.
struct Query {
#if BENCH_API <= 1
    const StackMap* map;
    explicit Query(const StackMap& m) : map(&m) {}
#else
    Elm::StackMapLookup lookup;
    explicit Query(const StackMap& m) : lookup(m.lookup()) {}
#endif
};

// Calls `f(loc)` for each location of the record at `ra`; returns whether there is one.
template <class F>
inline bool visit(const Query& q, uint64_t ra, F&& f) {
#if BENCH_API <= 1
    const Elm::StackMapRecord* rec = q.map->findRecord(ra);
    if (!rec)
        return false;
    for (const StackMapLocation& loc : rec->locations)
        f(loc);
    return true;
#elif BENCH_API == 2
    const Elm::StackMapRecord* rec = q.lookup.find(ra);
    if (!rec)
        return false;
    for (const StackMapLocation& loc : rec->locations)
        f(loc);
    return true;
#else
    const Elm::StackMapRecordRef rec = q.lookup.find(ra);
    if (!rec)
        return false;
    for (const StackMapLocation loc : rec.locations())
        f(loc);
    return true;
#endif
}

// ---------------------------------------------------------------------------------------------
// Reading the section, and the reference decoder.
// ---------------------------------------------------------------------------------------------

[[noreturn]] void die(const std::string& msg) {
    std::fprintf(stderr, "stackmap-bench: %s\n", msg.c_str());
    std::exit(2);
}

// Reads the bytes of `.llvm_stackmaps` from the ELF64 file at `path` into 8-byte-aligned storage.
std::vector<uint64_t> readStackMapSection(const std::string& path, size_t& size) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        die("cannot open " + path);
    Elf64_Ehdr eh;
    in.read(reinterpret_cast<char*>(&eh), sizeof eh);
    if (!in || std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64)
        die(path + " is not an ELF64 file");
    std::vector<Elf64_Shdr> sh(eh.e_shnum);
    in.seekg(static_cast<std::streamoff>(eh.e_shoff));
    in.read(reinterpret_cast<char*>(sh.data()), static_cast<std::streamsize>(sh.size() * sizeof(Elf64_Shdr)));
    if (!in || eh.e_shstrndx >= sh.size())
        die("cannot read the section headers of " + path);
    std::string names(sh[eh.e_shstrndx].sh_size, '\0');
    in.seekg(static_cast<std::streamoff>(sh[eh.e_shstrndx].sh_offset));
    in.read(names.data(), static_cast<std::streamsize>(names.size()));
    for (const Elf64_Shdr& s : sh) {
        if (s.sh_name < names.size() && std::strcmp(names.c_str() + s.sh_name, ".llvm_stackmaps") == 0) {
            size = s.sh_size;
            std::vector<uint64_t> buf((size + 7) / 8);
            in.seekg(static_cast<std::streamoff>(s.sh_offset));
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(size));
            if (!in)
                die("cannot read .llvm_stackmaps of " + path);
            return buf;
        }
    }
    die(path + " has no .llvm_stackmaps section");
}

template <class T>
T rd(const uint8_t* p, size_t& pos) {
    T v;
    std::memcpy(&v, p + pos, sizeof v);
    pos += sizeof v;
    return v;
}

struct Reference {
    std::map<uint64_t, std::vector<StackMapLocation>> records;  // later duplicate wins
    size_t functions = 0;
};

// Decodes every blob with the eager parser's rules: blobs at 8-byte boundaries until fewer than 16
// bytes remain or a version byte is not 3; records beyond the function entries' counts dropped.
Reference referenceDecode(const uint8_t* d, size_t size) {
    Reference ref;
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        pos += 4;
        const uint32_t nf = rd<uint32_t>(d, pos), nc = rd<uint32_t>(d, pos), nr = rd<uint32_t>(d, pos);
        std::vector<std::pair<uint64_t, uint64_t>> fns(nf);  // (address, recordCount)
        for (auto& f : fns) {
            f.first = rd<uint64_t>(d, pos);
            pos += 8;  // stackSize
            f.second = rd<uint64_t>(d, pos);
        }
        ref.functions += nf;
        pos += static_cast<size_t>(nc) * 8;
        uint32_t fi = 0;
        uint64_t inFn = 0;
        for (uint32_t r = 0; r < nr; ++r) {
            while (fi < nf && inFn >= fns[fi].second) {
                inFn = 0;
                ++fi;
            }
            pos += 8;  // patchPointID
            const uint32_t instOff = rd<uint32_t>(d, pos);
            pos += 2;
            const uint16_t nl = rd<uint16_t>(d, pos);
            std::vector<StackMapLocation> locs(nl);
            for (auto& l : locs) {
                l.kind = static_cast<StackMapLocation::Kind>(rd<uint16_t>(d, pos) & 0xFF);
                l.sizeInBytes = rd<uint16_t>(d, pos);
                l.dwarfRegNum = static_cast<uint16_t>(rd<uint32_t>(d, pos));
                l.offset = rd<int32_t>(d, pos);
            }
            pos = (pos + 7) & ~static_cast<size_t>(7);
            pos += 2;
            const uint16_t nlo = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nlo) * 4;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            if (fi < nf)
                ref.records[fns[fi].first + instOff] = std::move(locs);
            ++inFn;
        }
    }
    return ref;
}

// Returns whether every function address in the section is 0, as in a PIE (eco executables are),
// whose stack map is relocated at load: read from the file, every return address would then be its
// instruction offset and most records would collide.
bool allFunctionAddressesZero(const uint8_t* d, size_t size) {
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        pos += 4;
        const uint32_t nf = rd<uint32_t>(d, pos), nc = rd<uint32_t>(d, pos), nr = rd<uint32_t>(d, pos);
        for (uint32_t f = 0; f < nf; ++f) {
            if (rd<uint64_t>(d, pos) != 0)
                return false;
            pos += 16;  // stackSize, recordCount
        }
        pos += static_cast<size_t>(nc) * 8;
        for (uint32_t r = 0; r < nr; ++r) {
            pos += 14;
            const uint16_t nl = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nl) * 12;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            pos += 2;
            const uint16_t nlo = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nlo) * 4;
            pos = (pos + 7) & ~static_cast<size_t>(7);
        }
    }
    return true;
}

// Gives every function of the section a distinct synthetic address, in place: a running address
// from 0x7f0000000000, advanced past each function's largest record instruction offset plus 16,
// rounded up to 16. Blobs are walked as `referenceDecode` walks them.
void synthesizeAddresses(uint8_t* d, size_t size) {
    uint64_t next = 0x7f0000000000ull;
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        pos += 4;
        const uint32_t nf = rd<uint32_t>(d, pos), nc = rd<uint32_t>(d, pos), nr = rd<uint32_t>(d, pos);
        std::vector<size_t> addrAt(nf);
        std::vector<uint64_t> counts(nf), maxOff(nf, 0);
        for (uint32_t f = 0; f < nf; ++f) {
            addrAt[f] = pos;
            pos += 16;  // address, stackSize
            counts[f] = rd<uint64_t>(d, pos);
        }
        pos += static_cast<size_t>(nc) * 8;
        uint32_t fi = 0;
        uint64_t inFn = 0;
        for (uint32_t r = 0; r < nr; ++r) {
            while (fi < nf && inFn >= counts[fi]) {
                inFn = 0;
                ++fi;
            }
            pos += 8;  // patchPointID
            const uint32_t instOff = rd<uint32_t>(d, pos);
            pos += 2;
            const uint16_t nl = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nl) * 12;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            pos += 2;
            const uint16_t nlo = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nlo) * 4;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            if (fi < nf)
                maxOff[fi] = std::max<uint64_t>(maxOff[fi], instOff);
            ++inFn;
        }
        for (uint32_t f = 0; f < nf; ++f) {
            std::memcpy(d + addrAt[f], &next, 8);
            next += (maxOff[f] + 16 + 15) & ~static_cast<uint64_t>(15);
        }
    }
}

inline uint64_t mix(const StackMapLocation& loc) {
    return loc.kind == StackMapLocation::Indirect
               ? static_cast<uint64_t>(loc.dwarfRegNum) + static_cast<uint64_t>(static_cast<int64_t>(loc.offset))
               : 0;
}

uint64_t walkAll(const StackMap& m, const std::vector<uint64_t>& addrs, size_t& found) {
    Query q(m);
    uint64_t sum = 0;
    found = 0;
    for (uint64_t ra : addrs)
        found += visit(q, ra, [&](const StackMapLocation& loc) { sum += mix(loc); });
    return sum;
}

double nowUs() {
    using namespace std::chrono;
    return duration<double, std::micro>(steady_clock::now().time_since_epoch()).count();
}

long maxRssKb() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_maxrss;
}


// ---------------------------------------------------------------------------------------------
// Options and the parse path (every arm).
// ---------------------------------------------------------------------------------------------

struct Options {
    std::string path;          // the ELF, or empty with --synthetic
    bool verify = false;
    int threads = 0;
    int passes = 20;
    long sections = -1;        // --sections N (-1: parseInPlace)
    long synthN = 0;           // --synthetic N,R
    long synthR = 0;
    int addThreads = 1;
    bool shuffle = false;
    bool interleave = false;
    bool churn = false;
};

// The addresses the timing loops query: every record (shuffled) and each record's address + 1 that is not a
// record itself.
struct Probes {
    std::vector<uint64_t> hits;
    std::vector<uint64_t> misses;
    uint64_t refSum = 0;
};

Probes probesOf(const Reference& ref) {
    Probes p;
    p.hits.reserve(ref.records.size());
    for (const auto& [ra, locs] : ref.records) {
        p.hits.push_back(ra);
        for (const auto& l : locs)
            p.refSum += mix(l);
    }
    for (uint64_t ra : p.hits)
        if (!ref.records.count(ra + 1))
            p.misses.push_back(ra + 1);
    std::mt19937_64 rng(0x5EED);
    std::shuffle(p.hits.begin(), p.hits.end(), rng);
    std::shuffle(p.misses.begin(), p.misses.end(), rng);
    return p;
}

// Checks every record of `ref` and every absent address through `m`; prints the result.
bool verifyAll(const StackMap& m, const Reference& ref, const Probes& pr, bool checkFunctions) {
    int errors = 0;
    if (m.numRecords() != ref.records.size()) {
        std::printf("numRecords %zu, reference %zu\n", m.numRecords(), ref.records.size());
        ++errors;
    }
    if (checkFunctions && m.numFunctions() != ref.functions) {
        std::printf("numFunctions %zu, reference %zu\n", m.numFunctions(), ref.functions);
        ++errors;
    }
    Query q(m);
    for (const auto& [ra, locs] : ref.records) {
        std::vector<StackMapLocation> got;
        const bool ok = visit(q, ra, [&](const StackMapLocation& loc) { got.push_back(loc); });
        bool same = ok && got.size() == locs.size();
        for (size_t i = 0; same && i < got.size(); ++i)
            same = got[i].kind == locs[i].kind && got[i].sizeInBytes == locs[i].sizeInBytes &&
                   got[i].dwarfRegNum == locs[i].dwarfRegNum && got[i].offset == locs[i].offset;
        if (!same && errors++ < 5)
            std::printf("record 0x%llx: %s\n", static_cast<unsigned long long>(ra),
                        ok ? "locations differ" : "not found");
    }
    for (uint64_t ra : pr.misses)
        if (visit(q, ra, [](const StackMapLocation&) {}) && errors++ < 10)
            std::printf("absent address 0x%llx found\n", static_cast<unsigned long long>(ra));
#if BENCH_API >= 5
    std::string why;
    if (!m.verifySections(&why)) {
        std::printf("verifySections: %s\n", why.c_str());
        ++errors;
    }
#endif
    if (errors) {
        std::printf("verify FAILED (%d errors)\n", errors);
        return false;
    }
    std::printf("verify OK %zu records, %zu absent addresses\n", ref.records.size(), pr.misses.size());
    return true;
}

// Times `passes` walks over the hits and over the misses; prints hit_ns and miss_ns. Returns whether the
// checksum matched.
bool timeHitsAndMisses(const StackMap& m, const Probes& pr, int passes) {
    size_t found = 0;
    uint64_t sum = 0;
    double t3 = nowUs();
    for (int p = 0; p < passes; ++p)
        sum += walkAll(m, pr.hits, found);
    double t4 = nowUs();
    size_t missFound = 0;
    for (int p = 0; p < passes; ++p)
        walkAll(m, pr.misses, missFound);
    double t5 = nowUs();
    const double hitNs = 1000.0 * (t4 - t3) / (static_cast<double>(passes) * pr.hits.size());
    const double missNs =
        1000.0 * (t5 - t4) / (static_cast<double>(passes) * std::max<size_t>(pr.misses.size(), 1));
    const bool sumOk = sum == pr.refSum * static_cast<uint64_t>(passes);
    std::printf("hit_ns=%.2f miss_ns=%.2f checksum=%016llx %s\n", hitNs, missNs,
                static_cast<unsigned long long>(pr.refSum), sumOk ? "OK" : "MISMATCH");
    return sumOk;
}

#if BENCH_API >= 5
// Prints outside_ns (an address below every span) and lookup_ns (one lookup() and its destruction).
void timeOutsideAndLookup(const StackMap& m, const Probes& pr, int passes, uint64_t outside) {
    std::vector<uint64_t> out(pr.hits.size(), outside);
    size_t found = 0;
    const double t0 = nowUs();
    for (int p = 0; p < passes; ++p)
        walkAll(m, out, found);
    const double t1 = nowUs();
    constexpr int kLookups = 1000000;
    size_t nonEmpty = 0;
    for (int i = 0; i < kLookups; ++i)
        nonEmpty += !m.lookup().empty();
    const double t2 = nowUs();
    std::printf("outside_ns=%.2f lookup_ns=%.2f%s\n",
                1000.0 * (t1 - t0) / (static_cast<double>(passes) * std::max<size_t>(out.size(), 1)),
                1000.0 * (t2 - t1) / kLookups, nonEmpty == kLookups ? "" : " (empty lookups)");
}
#endif

int runParse(const Options& o, const uint8_t* data, size_t size, const Reference& ref) {
    const Probes pr = probesOf(ref);
    const long rssBefore = maxRssKb();

    StackMap m;
    double t0 = nowUs();
    const bool parsed = doParse(m, data, size);
    double t1 = nowUs();

    if (o.threads > 0) {
        // The first query races from every thread: the lazy arms build the index here.
        std::latch start(o.threads);
        std::atomic<int> bad{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < o.threads; ++t) {
            ts.emplace_back([&] {
                start.arrive_and_wait();
                if (!firstQuery(m))
                    ++bad;
                size_t found = 0;
                if (walkAll(m, pr.hits, found) != pr.refSum || found != pr.hits.size())
                    ++bad;
            });
        }
        for (auto& t : ts)
            t.join();
        std::printf("threads=%d %s\n", o.threads, bad.load() == 0 ? "OK" : "MISMATCH");
        return bad.load() == 0 ? 0 : 1;
    }

    const bool any = firstQuery(m);
    double t2 = nowUs();
    const long rssAfter = maxRssKb();
    std::printf("parse_us=%.1f first_query_us=%.1f parsed=%d hasRecords=%d maxrss_kb before=%ld after=%ld (+%ld)\n",
                t1 - t0, t2 - t1, parsed, any, rssBefore, rssAfter, rssAfter - rssBefore);

    if (o.verify && !verifyAll(m, ref, pr, true))
        return 1;
    const bool ok = timeHitsAndMisses(m, pr, o.passes);
#if BENCH_API >= 5
    timeOutsideAndLookup(m, pr, o.passes, 0x1000);
#endif
    return ok ? 0 : 1;
}

#if BENCH_API >= 5
// ---------------------------------------------------------------------------------------------
// Arm 5: several sections.
// ---------------------------------------------------------------------------------------------

// One function and its records, re-serialized into a section of its own choosing.
struct FnRecs {
    uint64_t address;
    std::vector<std::pair<uint32_t, std::vector<StackMapLocation>>> recs;  // (instruction offset, locations)
};

// The functions with records of a section, each record once (the later of two at one return address, as
// the reference keeps), sorted by address.
std::vector<FnRecs> functionsOf(const uint8_t* d, size_t size) {
    std::map<uint64_t, std::pair<uint64_t, uint32_t>> owner;  // ra -> (function address, offset)
    std::map<uint64_t, std::vector<StackMapLocation>> locsAt;
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        pos += 4;
        const uint32_t nf = rd<uint32_t>(d, pos), nc = rd<uint32_t>(d, pos), nr = rd<uint32_t>(d, pos);
        std::vector<std::pair<uint64_t, uint64_t>> fns(nf);
        for (auto& f : fns) {
            f.first = rd<uint64_t>(d, pos);
            pos += 8;
            f.second = rd<uint64_t>(d, pos);
        }
        pos += static_cast<size_t>(nc) * 8;
        uint32_t fi = 0;
        uint64_t inFn = 0;
        for (uint32_t r = 0; r < nr; ++r) {
            while (fi < nf && inFn >= fns[fi].second) {
                inFn = 0;
                ++fi;
            }
            pos += 8;
            const uint32_t instOff = rd<uint32_t>(d, pos);
            pos += 2;
            const uint16_t nl = rd<uint16_t>(d, pos);
            std::vector<StackMapLocation> locs(nl);
            for (auto& l : locs) {
                l.kind = static_cast<StackMapLocation::Kind>(rd<uint16_t>(d, pos) & 0xFF);
                l.sizeInBytes = rd<uint16_t>(d, pos);
                l.dwarfRegNum = static_cast<uint16_t>(rd<uint32_t>(d, pos));
                l.offset = rd<int32_t>(d, pos);
            }
            pos = (pos + 7) & ~static_cast<size_t>(7);
            pos += 2;
            const uint16_t nlo = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nlo) * 4;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            if (fi < nf) {
                const uint64_t ra = fns[fi].first + instOff;
                owner[ra] = {fns[fi].first, instOff};
                locsAt[ra] = std::move(locs);
            }
            ++inFn;
        }
    }
    std::map<uint64_t, FnRecs> byAddr;
    for (auto& [ra, o] : owner) {
        FnRecs& f = byAddr[o.first];
        f.address = o.first;
        f.recs.emplace_back(o.second, std::move(locsAt[ra]));
    }
    std::vector<FnRecs> out;
    for (auto& [a, f] : byAddr)
        out.push_back(std::move(f));
    return out;
}

// Writes v3 blobs byte by byte (a copy of the test's SectionBuilder): functions, no constants, records with
// their locations and no live-outs.
class SectionWriter {
public:
    void blob(const std::vector<const FnRecs*>& fns) {
        size_t nr = 0;
        for (const FnRecs* f : fns)
            nr += f->recs.size();
        put<uint8_t>(3);
        put<uint8_t>(0);
        put<uint16_t>(0);
        put<uint32_t>(static_cast<uint32_t>(fns.size()));
        put<uint32_t>(0);
        put<uint32_t>(static_cast<uint32_t>(nr));
        for (const FnRecs* f : fns) {
            put<uint64_t>(f->address);
            put<uint64_t>(0);
            put<uint64_t>(f->recs.size());
        }
        uint64_t id = 0;
        for (const FnRecs* f : fns) {
            for (const auto& [off, locs] : f->recs) {
                put<uint64_t>(id++);
                put<uint32_t>(off);
                put<uint16_t>(0);
                put<uint16_t>(static_cast<uint16_t>(locs.size()));
                for (const StackMapLocation& l : locs) {
                    put<uint8_t>(static_cast<uint8_t>(l.kind));
                    put<uint8_t>(0);
                    put<uint16_t>(static_cast<uint16_t>(l.sizeInBytes));
                    put<uint16_t>(l.dwarfRegNum);
                    put<uint16_t>(0);
                    put<int32_t>(l.offset);
                }
                pad8();
                put<uint16_t>(0);
                put<uint16_t>(0);
                pad8();
            }
        }
    }
    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    template <class T>
    void put(T v) {
        const size_t at = bytes_.size();
        bytes_.resize(at + sizeof v);
        std::memcpy(bytes_.data() + at, &v, sizeof v);
    }
    void pad8() {
        while (bytes_.size() % 8)
            bytes_.push_back(0);
    }
    std::vector<uint8_t> bytes_;
};

// One section to add, in 8-byte-aligned storage, and the return addresses of its records.
struct Sec {
    std::vector<uint64_t> words;
    size_t size = 0;
    std::vector<uint64_t> ras;
    const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(words.data()); }
};

Sec secOf(const std::vector<uint8_t>& bytes, std::vector<uint64_t> ras) {
    Sec s;
    s.size = bytes.size();
    s.words.assign((bytes.size() + 7) / 8, 0);
    std::memcpy(s.words.data(), bytes.data(), bytes.size());
    s.ras = std::move(ras);
    return s;
}

std::vector<uint64_t> rasOf(const std::vector<const FnRecs*>& fns) {
    std::vector<uint64_t> out;
    for (const FnRecs* f : fns)
        for (const auto& r : f->recs)
            out.push_back(f->address + r.first);
    return out;
}

// --sections N over the functions: contiguous runs, or dealt round-robin with --interleave.
std::vector<Sec> cutSections(const std::vector<FnRecs>& fns, size_t n, bool interleave) {
    n = std::min(n, fns.size());
    std::vector<std::vector<const FnRecs*>> groups(n);
    for (size_t i = 0; i < fns.size(); ++i)
        groups[interleave ? i % n : i * n / fns.size()].push_back(&fns[i]);
    std::vector<Sec> out;
    for (const auto& g : groups) {
        SectionWriter w;
        w.blob(g);
        out.push_back(secOf(w.bytes(), rasOf(g)));
    }
    return out;
}

// --sections 0: one section per blob of the read section, as byte slices.
std::vector<Sec> blobSections(const uint8_t* d, size_t size) {
    std::vector<Sec> out;
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        const size_t start = pos;
        // The blob's end: walk it as the reference decoder does.
        pos += 4;
        const uint32_t nf = rd<uint32_t>(d, pos), nc = rd<uint32_t>(d, pos), nr = rd<uint32_t>(d, pos);
        std::vector<std::pair<uint64_t, uint64_t>> fns(nf);
        for (auto& f : fns) {
            f.first = rd<uint64_t>(d, pos);
            pos += 8;
            f.second = rd<uint64_t>(d, pos);
        }
        pos += static_cast<size_t>(nc) * 8;
        std::vector<uint64_t> ras;
        uint32_t fi = 0;
        uint64_t inFn = 0;
        for (uint32_t r = 0; r < nr; ++r) {
            while (fi < nf && inFn >= fns[fi].second) {
                inFn = 0;
                ++fi;
            }
            pos += 8;
            const uint32_t instOff = rd<uint32_t>(d, pos);
            pos += 2;
            const uint16_t nl = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nl) * 12;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            pos += 2;
            const uint16_t nlo = rd<uint16_t>(d, pos);
            pos += static_cast<size_t>(nlo) * 4;
            pos = (pos + 7) & ~static_cast<size_t>(7);
            if (fi < nf)
                ras.push_back(fns[fi].first + instOff);
            ++inFn;
        }
        out.push_back(secOf(std::vector<uint8_t>(d + start, d + pos), std::move(ras)));
    }
    return out;
}

// --synthetic N,R: N sections of one function with R records of 4 Indirect locations each, function
// addresses dense from 0x7f0000000000. Fills `ref` with their records.
std::vector<Sec> syntheticSections(long n, long r, Reference& ref) {
    std::vector<FnRecs> fns(static_cast<size_t>(n));
    uint64_t next = 0x7f0000000000ull;
    for (long k = 0; k < n; ++k) {
        FnRecs& f = fns[static_cast<size_t>(k)];
        f.address = next;
        for (long i = 0; i < r; ++i) {
            std::vector<StackMapLocation> locs(4);
            for (int j = 0; j < 4; ++j) {
                locs[j].kind = StackMapLocation::Indirect;
                locs[j].sizeInBytes = 8;
                locs[j].dwarfRegNum = 7;
                locs[j].offset = static_cast<int32_t>(8 * (j + 1) + 64 * (i % 7) + (k % 5));
            }
            const uint32_t off = static_cast<uint32_t>(16 * (i + 1));
            ref.records[f.address + off] = locs;
            f.recs.emplace_back(off, std::move(locs));
        }
        next += static_cast<uint64_t>(16 * (r + 1) + 16);
        ++ref.functions;
    }
    std::vector<Sec> out;
    for (const FnRecs& f : fns) {
        SectionWriter w;
        w.blob({&f});
        out.push_back(secOf(w.bytes(), rasOf({&f})));
    }
    return out;
}

size_t heapInUse() {
#if defined(__GLIBC__)
    const struct mallinfo2 mi = mallinfo2();
    return mi.uordblks + mi.hblkhd;
#else
    return 0;
#endif
}

// Thread 0 removes the last sections in one call and re-adds them one by one, 1,000 times, while the other
// threads look every section up. One section is churned, or, with more than 400 sections, the last 300,
// so that every round's re-adds cross a merge of the recent level into the base while readers walk. A
// round ends once a reader has found every churned record in one lookup taken after the round's adds.
bool runChurn(StackMap& m, const std::vector<Sec>& secs, std::vector<StackMap::SectionId>& ids, const Reference& ref,
              int threads) {
    constexpr int kRounds = 1000;
    const size_t nChurn = secs.size() > 400 ? 300 : 1;
    const size_t firstChurn = secs.size() - nChurn;
    std::vector<uint64_t> others;
    for (size_t k = 0; k < firstChurn; ++k)
        others.insert(others.end(), secs[k].ras.begin(), secs[k].ras.end());
    auto sameAsRef = [&ref](const Elm::StackMapRecordRef& rec, uint64_t ra) {
        auto it = ref.records.find(ra);
        if (it == ref.records.end() || it->second.size() != rec.numLocations())
            return false;
        uint16_t i = 0;
        for (const StackMapLocation loc : rec.locations()) {
            const StackMapLocation& w = it->second[i++];
            if (loc.kind != w.kind || loc.offset != w.offset || loc.dwarfRegNum != w.dwarfRegNum ||
                loc.sizeInBytes != w.sizeInBytes)
                return false;
        }
        return true;
    };
    std::atomic<bool> done{false};
    std::atomic<uint64_t> gen{0}, seen{0};
    std::atomic<int> mismatches{0}, timeouts{0}, overlapped{0};
    std::vector<std::thread> readers;
    for (int t = 1; t < threads; ++t) {
        readers.emplace_back([&] {
            while (!done.load(std::memory_order_acquire)) {
                const uint64_t g = gen.load(std::memory_order_acquire);
                const Elm::StackMapLookup l = m.lookup();
                for (uint64_t ra : others) {
                    const Elm::StackMapRecordRef rec = l.find(ra);
                    if (!rec || !sameAsRef(rec, ra))
                        ++mismatches;
                }
                // A churned section is wholly in a lookup or wholly absent.
                bool all = true;
                for (size_t k = firstChurn; k < secs.size(); ++k) {
                    size_t hits = 0;
                    for (uint64_t ra : secs[k].ras) {
                        const Elm::StackMapRecordRef rec = l.find(ra);
                        if (rec) {
                            ++hits;
                            if (!sameAsRef(rec, ra))
                                ++mismatches;
                        }
                    }
                    if (hits != 0 && hits != secs[k].ras.size())
                        ++mismatches;
                    if (hits == 0 && !secs[k].ras.empty())
                        all = false;
                }
                if (all) {
                    uint64_t prev = seen.load();
                    while (prev < g && !seen.compare_exchange_weak(prev, g)) {
                    }
                }
            }
        });
    }
    int rounds = 0;
    for (uint64_t round = 1; round <= kRounds; ++round) {
        if (m.removeSections(ids.data() + firstChurn, nChurn) != nChurn) {
            ++mismatches;
            break;
        }
        bool added = true;
        for (size_t k = firstChurn; k < secs.size(); ++k) {
            std::string err;
            ids[k] = m.addSection(secs[k].data(), secs[k].size, StackMap::Ownership::Borrow, 0, &err);
            if (ids[k] == 0) {
                std::printf("re-add failed: %s\n", err.c_str());
                added = false;
                break;
            }
        }
        if (!added) {
            ++mismatches;
            break;
        }
        gen.store(round, std::memory_order_release);
        const double deadline = nowUs() + 5e6;
        while (seen.load() < round && nowUs() < deadline)
            std::this_thread::yield();
        if (seen.load() >= round)
            ++overlapped;
        else
            ++timeouts;
        ++rounds;
    }
    done.store(true, std::memory_order_release);
    for (auto& t : readers)
        t.join();
    const bool ok = mismatches.load() == 0 && timeouts.load() == 0 && overlapped.load() == rounds && rounds == kRounds;
    std::printf("churn %s rounds=%d overlapped=%d churned=%zu mismatches=%d timeouts=%d\n", ok ? "OK" : "FAILED",
                rounds, overlapped.load(), nChurn, mismatches.load(), timeouts.load());
    return ok;
}

int runSections(const Options& o, const uint8_t* data, size_t size, Reference ref) {
    std::vector<Sec> secs;
    if (o.synthN > 0) {
        secs = syntheticSections(o.synthN, o.synthR, ref);
    } else if (o.sections == 0) {
        secs = blobSections(data, size);
    } else {
        const std::vector<FnRecs> fns = functionsOf(data, size);
        secs = cutSections(fns, static_cast<size_t>(o.sections), o.interleave);
    }
    std::printf("sections=%zu%s\n", secs.size(), o.interleave ? " interleaved=1" : "");
    const Probes pr = probesOf(ref);

    std::vector<size_t> order(secs.size());
    for (size_t k = 0; k < order.size(); ++k)
        order[k] = k;
    if (o.shuffle)
        std::shuffle(order.begin(), order.end(), std::mt19937_64(42));

    StackMap m;
    std::vector<StackMap::SectionId> ids(secs.size(), 0);
    std::vector<double> addUs(secs.size(), 0);
    std::atomic<int> failed{0};
    const size_t heapBefore = heapInUse();
    const int nt = std::max(1, o.addThreads);
    std::latch start(nt);
    const double a0 = nowUs();
    {
        std::vector<std::thread> ts;
        for (int t = 0; t < nt; ++t) {
            ts.emplace_back([&, t] {
                start.arrive_and_wait();
                for (size_t i = static_cast<size_t>(t); i < order.size(); i += static_cast<size_t>(nt)) {
                    const size_t k = order[i];
                    std::string err;
                    const double b = nowUs();
                    ids[k] = m.addSection(secs[k].data(), secs[k].size, StackMap::Ownership::Borrow, 0, &err);
                    addUs[k] = nowUs() - b;
                    if (ids[k] == 0 && failed++ < 3)
                        std::fprintf(stderr, "addSection failed: %s\n", err.c_str());
                }
            });
        }
        for (auto& t : ts)
            t.join();
    }
    const double a1 = nowUs();
    if (failed.load() != 0) {
        std::printf("add FAILED (%d sections)\n", failed.load());
        return 1;
    }
    const bool any = firstQuery(m);
    const double a2 = nowUs();
    const size_t heapAfter = heapInUse();
    double sum = 0, worst = 0;
    for (double u : addUs) {
        sum += u;
        worst = std::max(worst, u);
    }
    std::printf("add_us=%.1f add_mean_us=%.2f add_max_us=%.1f first_query_us=%.2f hasRecords=%d numSections=%zu\n",
                a1 - a0, sum / std::max<size_t>(secs.size(), 1), worst, a2 - a1, any, m.numSections());
#if defined(__GLIBC__)
    std::printf("heap_per_section=%.0f\n",
                (static_cast<double>(heapAfter) - static_cast<double>(heapBefore)) / std::max<size_t>(secs.size(), 1));
#else
    (void)heapBefore;
    (void)heapAfter;
    std::printf("heap_per_section=n/a\n");
#endif

    if (o.churn) {
        if (o.threads < 2)
            die("--churn needs --threads N with N >= 2");
        return runChurn(m, secs, ids, ref, o.threads) ? 0 : 1;
    }
    if (o.verify && !verifyAll(m, ref, pr, false))
        return 1;
    const bool ok = timeHitsAndMisses(m, pr, o.passes);
    uint64_t lowest = ~static_cast<uint64_t>(0);
    for (const auto& [ra, locs] : ref.records)
        lowest = std::min(lowest, ra);
    timeOutsideAndLookup(m, pr, o.passes, lowest > 0x1000 ? 0x1000 : 0);
    const size_t removed = m.removeSections(ids.data(), ids.size());
    if (removed != secs.size() || m.numSections() != 0) {
        std::printf("removeSections removed %zu of %zu\n", removed, secs.size());
        return 1;
    }
    return ok ? 0 : 1;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const char* usage =
        "usage: stackmap-bench (<elf> | --synthetic N,R) [--verify] [--threads N] [--passes K]"
        " [--sections N] [--add-threads T] [--shuffle] [--interleave] [--churn]";
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--verify")
            o.verify = true;
        else if (a == "--threads" && i + 1 < argc)
            o.threads = std::atoi(argv[++i]);
        else if (a == "--passes" && i + 1 < argc)
            o.passes = std::atoi(argv[++i]);
#if BENCH_API >= 5
        else if (a == "--sections" && i + 1 < argc)
            o.sections = std::atol(argv[++i]);
        else if (a == "--synthetic" && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%ld,%ld", &o.synthN, &o.synthR) != 2 || o.synthN < 1 || o.synthR < 1)
                die("--synthetic takes N,R with N, R >= 1");
        } else if (a == "--add-threads" && i + 1 < argc)
            o.addThreads = std::atoi(argv[++i]);
        else if (a == "--shuffle")
            o.shuffle = true;
        else if (a == "--interleave")
            o.interleave = true;
        else if (a == "--churn")
            o.churn = true;
#endif
        else if (!a.empty() && a[0] != '-' && o.path.empty())
            o.path = a;
        else
            die(std::string("unknown argument ") + a + "\n" + usage);
    }
    if (o.path.empty() && o.synthN == 0)
        die(usage);
    if (o.interleave && o.sections < 2)
        die("--interleave needs --sections N with N >= 2");

    std::vector<uint64_t> buf;
    size_t size = 0;
    uint8_t* data = nullptr;
    Reference ref;
    if (o.synthN == 0) {
        buf = readStackMapSection(o.path, size);
        data = reinterpret_cast<uint8_t*>(buf.data());
        const bool synthetic = allFunctionAddressesZero(data, size);
        if (synthetic)
            synthesizeAddresses(data, size);
        std::printf("synthetic addresses: %s\n", synthetic ? "yes" : "no");
        ref = referenceDecode(data, size);
        std::printf("api=%d section=%zu B records=%zu functions=%zu\n", BENCH_API, size, ref.records.size(),
                    ref.functions);
    } else {
        std::printf("api=%d synthetic=%ld,%ld\n", BENCH_API, o.synthN, o.synthR);
    }
#if BENCH_API >= 5
    if (o.synthN > 0 || o.sections >= 0)
        return runSections(o, data, size, std::move(ref));
#endif
    return runParse(o, data, size, ref);
}
