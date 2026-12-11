// Measures and checks the runtime's stack map table (runtime/src/allocator/StackMap.cpp) against the
// stack map section of a real ELF binary, as plans/lazy-stackmap-index.md describes (measurement M2).
//
// It reads `.llvm_stackmaps` from the file (not from a running image), decodes it with its own
// reference decoder, independent of `StackMap`, and then, through the `StackMap` API selected by
// `BENCH_API`, times the parse, the first query and the lookups a stack walk makes. With `--verify` it
// compares every record with the reference; with `--threads N` it runs the first query and the lookups
// from N threads at once (for ThreadSanitizer builds).
//
// BENCH_API selects the API generation the source tree has:
//   0  the eager parser:        parse, hasRecords, findRecord -> const StackMapRecord*
//   1  PR #41 as submitted:     parseInPlace, hasRecords, findRecord -> const StackMapRecord*
//   2  plan steps 2 and 3:      parseInPlace, lookup(), StackMapLookup::find -> const StackMapRecord*
//   4  plan step 4 (final):     parseInPlace, lookup(), StackMapLookup::find -> StackMapRecordRef
//
// Build against the tree to measure (the eager arm against a copy of the old StackMap.hpp/.cpp):
//   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=4 -Iruntime/src/allocator \
//       benchmarks/stackmap-bench.cpp runtime/src/allocator/StackMap.cpp -pthread -o stackmap-bench
// Run:
//   stackmap-bench <elf> [--verify] [--threads N] [--passes K]
//
// Linux only (reads ELF64 with <elf.h>).

#include "StackMap.hpp"

#include <elf.h>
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
#error "define BENCH_API (0, 1, 2 or 4)"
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

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2)
        die("usage: stackmap-bench <elf> [--verify] [--threads N] [--passes K]");
    const std::string path = argv[1];
    bool verify = false;
    int threads = 0;
    int passes = 20;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--verify")
            verify = true;
        else if (a == "--threads" && i + 1 < argc)
            threads = std::atoi(argv[++i]);
        else if (a == "--passes" && i + 1 < argc)
            passes = std::atoi(argv[++i]);
        else
            die("unknown argument " + a);
    }

    size_t size = 0;
    const std::vector<uint64_t> buf = readStackMapSection(path, size);
    const auto* data = reinterpret_cast<const uint8_t*>(buf.data());
    const Reference ref = referenceDecode(data, size);

    std::vector<uint64_t> hits;
    hits.reserve(ref.records.size());
    uint64_t refSum = 0;
    for (const auto& [ra, locs] : ref.records) {
        hits.push_back(ra);
        for (const auto& l : locs)
            refSum += mix(l);
    }
    std::vector<uint64_t> misses;
    for (uint64_t ra : hits)
        if (!ref.records.count(ra + 1))
            misses.push_back(ra + 1);
    std::mt19937_64 rng(0x5EED);
    std::shuffle(hits.begin(), hits.end(), rng);
    std::shuffle(misses.begin(), misses.end(), rng);

    std::printf("api=%d section=%zu B records=%zu functions=%zu\n", BENCH_API, size, ref.records.size(),
                ref.functions);
    const long rssBefore = maxRssKb();

    StackMap m;
    double t0 = nowUs();
    const bool parsed = doParse(m, data, size);
    double t1 = nowUs();

    if (threads > 0) {
        // The first query races from every thread: the lazy arms build the index here.
        std::latch start(threads);
        std::atomic<int> bad{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < threads; ++t) {
            ts.emplace_back([&] {
                start.arrive_and_wait();
                if (!firstQuery(m))
                    ++bad;
                size_t found = 0;
                if (walkAll(m, hits, found) != refSum || found != hits.size())
                    ++bad;
            });
        }
        for (auto& t : ts)
            t.join();
        std::printf("threads=%d %s\n", threads, bad.load() == 0 ? "OK" : "MISMATCH");
        return bad.load() == 0 ? 0 : 1;
    }

    const bool any = firstQuery(m);
    double t2 = nowUs();
    const long rssAfter = maxRssKb();
    std::printf("parse_us=%.1f first_query_us=%.1f parsed=%d hasRecords=%d maxrss_kb before=%ld after=%ld (+%ld)\n",
                t1 - t0, t2 - t1, parsed, any, rssBefore, rssAfter, rssAfter - rssBefore);

    if (verify) {
        int errors = 0;
        if (m.numRecords() != ref.records.size()) {
            std::printf("numRecords %zu, reference %zu\n", m.numRecords(), ref.records.size());
            ++errors;
        }
        if (m.numFunctions() != ref.functions) {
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
        for (uint64_t ra : misses)
            if (visit(q, ra, [](const StackMapLocation&) {}) && errors++ < 10)
                std::printf("absent address 0x%llx found\n", static_cast<unsigned long long>(ra));
        if (errors) {
            std::printf("verify FAILED (%d errors)\n", errors);
            return 1;
        }
        std::printf("verify OK %zu records, %zu absent addresses\n", ref.records.size(), misses.size());
    }

    size_t found = 0;
    uint64_t sum = 0;
    double t3 = nowUs();
    for (int p = 0; p < passes; ++p)
        sum += walkAll(m, hits, found);
    double t4 = nowUs();
    size_t missFound = 0;
    for (int p = 0; p < passes; ++p)
        walkAll(m, misses, missFound);
    double t5 = nowUs();
    const double hitNs = 1000.0 * (t4 - t3) / (static_cast<double>(passes) * hits.size());
    const double missNs = 1000.0 * (t5 - t4) / (static_cast<double>(passes) * std::max<size_t>(misses.size(), 1));
    const bool sumOk = sum == refSum * static_cast<uint64_t>(passes);
    std::printf("hit_ns=%.2f miss_ns=%.2f checksum=%016llx %s\n", hitNs, missNs,
                static_cast<unsigned long long>(refSum), sumOk ? "OK" : "MISMATCH");
    return sumOk ? 0 : 1;
}
