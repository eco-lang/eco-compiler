// A stack walk asks `Elm::StackMap` for the record of each frame, so a slow answer lengthens every collection
// that walks the stack, and a wrong one can corrupt the heap. This program times `StackMap` on the stack map
// section of a real executable, and checks its answers against a second decoder that shares no code with it.
// It can also make up sections, and then checks the answers against what it made up.
//
// A *record* belongs to one return address, and lists the locations of the values recorded for it. A stack map
// section is a sequence of *blobs*, each with its own header, function table and records.
//
// It reads `.llvm_stackmaps` from an ELF file on disk, not from a running image. In a position-independent
// executable the function addresses there can all be 0, to be filled in at load. Many records would then
// collide, so the functions are given made-up addresses that keep their records apart, and the program prints
// `synthetic addresses: yes`.
//
// Up to three kinds of address are looked up. A *hit* has a record. A *miss* is one byte past a hit and has
// none. An *outside* address, used only under `BENCH_API` 5, is meant to lie below all the records, where
// `StackMap` can reject it without a search.
//
// The program is compiled for one version of the `StackMap` interface, chosen by the macro `BENCH_API`:
//   0  `parse`, `hasRecords`, and `findRecord` returning a `const StackMapRecord*`
//   1  as 0, with `parseInPlace` in place of `parse`
//   2  `parseInPlace`, `lookup`, and `StackMapLookup::find` returning a `const StackMapRecord*`
//   4  as 2, with `find` returning a `StackMapRecordRef`
//   5  as 4, with `addSection`, `removeSections`, `verifySections` and `numSections`
// 3 is not a version of its own: it is not refused, and compiles as 4. The `StackMap` in this source tree fits 4 and
// 5. The others need sources that have that interface. Every version also needs `numRecords` and `numFunctions`, and
// those from 2 on need `StackMapLookup::empty`.
//
// By default the whole section is parsed at once (`runParse`). Under `BENCH_API` 5, `--sections` or
// `--synthetic` selects a second mode, which adds many sections one by one (`runSections`).
//
// The ELF file is given as a plain argument, and is required unless `--synthetic` is given. Options:
//   --verify           before the lookups are timed, check that every record is as the reference decoder read it, or as
//                      it was made up, and that every miss has no record
//   --passes K         make K passes (20 by default) for each of `hit_ns`, `miss_ns` and, under `BENCH_API` 5,
//                      `outside_ns`. A pass looks up every hit, every miss, or one outside address as many times as
//                      there are hits.
//   --threads N        parsed whole: from N threads at once, make the first query and look up every hit once, and
//                      nothing else, so `--verify` and `--passes` have no effect. With sections it matters to
//                      `--churn` only.
// With `BENCH_API` 5 also:
//   --sections N       write the records into at most N new sections, each of functions with neighbouring
//                      addresses, and add those. With N = 0, add each blob of the file as a section.
//   --interleave       with `--sections N`, N at least 2: deal the functions out in turn, so that the spans
//                      of sections can overlap
//   --synthetic N,R    make up N sections of R records each. An ELF file is then not read, and `--sections` and
//                      `--interleave` do not change the sections, though `--interleave` is still refused without
//                      `--sections` of at least 2.
// The next three have an effect only in the second mode. In the first they are accepted and ignored.
//   --add-threads T    share the adds among T threads
//   --shuffle          shuffle the list of sections to add, with a fixed seed. With `--add-threads` above 1
//                      the adds can still take effect in an order that varies.
//   --churn            with `--threads N`, N at least 2: remove and add sections on one thread while the other
//                      N - 1 look records up (`runChurn`). `--verify` and `--passes` then have no effect.
//
// The exit status is 2 if the command line was refused or the input could not be read, 1 if a check failed or a
// section could not be added, and 0 if the run ends without either. When `StackMap` refuses a section parsed whole,
// that alone is not a failed check: without `--threads` it is only printed, as `parsed=0`, and the status can be 0.
//
// It is built by hand, from the root of the source tree, and needs `<elf.h>`. Each command is one line, broken here:
//   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=5 -Iruntime/src/allocator
//       benchmarks/stackmap-bench.cpp runtime/src/allocator/StackMap.cpp -pthread -o stackmap-bench
// `--threads` and `--churn` are meant for a ThreadSanitizer build too:
//   g++ -std=c++20 -O1 -g -fsanitize=thread -DBENCH_API=5 -Iruntime/src/allocator
//       benchmarks/stackmap-bench.cpp runtime/src/allocator/StackMap.cpp -pthread -o stackmap-bench-tsan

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
// One set of functions over every version of the `StackMap` interface that `BENCH_API` can select.
// ---------------------------------------------------------------------------------------------

/// Makes the `size` bytes at `data` the only section of `m`, and returns whether `StackMap` accepted them.
///
/// Unless `BENCH_API` is 0, `m` reads the bytes in place, so they must stay valid and unchanged for as long as it
/// is used. The `StackMap` of this source tree refuses a null `data`.
bool doParse(StackMap& m, const uint8_t* data, size_t size) {
#if BENCH_API == 0
    return m.parse(data, size, 0);
#else
    return m.parseInPlace(data, size, 0);
#endif
}

/// Returns whether `m` holds any record. Asked first after a parse, this is the query that makes the `StackMap` of
/// this source tree index the section.
bool firstQuery(const StackMap& m) {
#if BENCH_API <= 1
    return m.hasRecords();
#else
    return !m.lookup().empty();
#endif
}

/// What one stack walk holds while it looks up its frames: a `StackMapLookup`, or, for the interfaces without one,
/// the map itself.
///
/// It must be destroyed before the map. One that holds a lookup must also be destroyed on the thread that made it.
struct Query {
#if BENCH_API <= 1
    const StackMap* map;  ///< Not null and not owned.
    /// Creates a query on `m`, which must outlive it.
    explicit Query(const StackMap& m) : map(&m) {}
#else
    Elm::StackMapLookup lookup;
    /// Takes a lookup on `m`, which must outlive it.
    explicit Query(const StackMap& m) : lookup(m.lookup()) {}
#endif
};

/// Calls `f` with each location, in order, of the record whose return address is `ra`, and returns whether there is
/// such a record. The `const StackMapLocation&` that `f` receives is valid only during that call.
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
// Reading the section, the reference decoder, and the measuring helpers.
// ---------------------------------------------------------------------------------------------

/// Prints `msg` to stderr and exits with status 2.
[[noreturn]] void die(const std::string& msg) {
    std::fprintf(stderr, "stackmap-bench: %s\n", msg.c_str());
    std::exit(2);
}

/// Returns the bytes of the first `.llvm_stackmaps` section of the ELF64 file at `path`, and sets `size` to their
/// number. Ends the program through `die` if the file cannot be read, is not an ELF64 file, or has no such section.
///
/// The bytes are held in 64-bit words so that they are aligned to 8. The last word is padded with zeros.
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

/// Reads a `T` in host byte order from `pos` bytes after `p`, which need not be aligned, and advances `pos` past it.
/// Nothing checks that the bytes are there. `p` must not be null. `T` must be trivially copyable.
template <class T>
T rd(const uint8_t* p, size_t& pos) {
    T v;
    std::memcpy(&v, p + pos, sizeof v);
    pos += sizeof v;
    return v;
}

/// What the records should be: the answers that `StackMap` is checked against.
struct Reference {
    std::map<uint64_t, std::vector<StackMapLocation>> records;  ///< The locations of each record, by return address.
    size_t functions = 0;  ///< Function entries, including those without records.
};

/// Decodes the `size` bytes at `d` without using `StackMap`. `d` may be null if `size` is 0.
///
/// The rules are meant to be those by which `StackMap` indexes a section. Blobs start at multiples of 8 bytes, and
/// decoding ends where fewer than 16 bytes remain or a version byte is not 3. Records beyond those that a blob's
/// function entries account for are dropped. Of two records with one return address, the later is kept.
///
/// The section must be well formed. Only the room for each blob's header is checked.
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

/// Returns whether every function address in the section is 0, as when the file leaves them to be filled in at load.
/// It is also true of a section without functions. Blobs are walked as `referenceDecode` walks them. `d` may be null
/// if `size` is 0.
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

/// Overwrites the address of every function in the section, so that no two functions have a return address in
/// common. Blobs are walked as `referenceDecode` walks them. `d` may be null if `size` is 0.
///
/// The first address is 0x7f0000000000. Each later one is the address of the function before it, plus the largest
/// instruction offset in that earlier function's records, plus 16, rounded up to a multiple of 16.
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

/// Returns what `loc` adds to a checksum: its register number plus its offset if it is an `Indirect` location, and
/// otherwise 0.
inline uint64_t mix(const StackMapLocation& loc) {
    return loc.kind == StackMapLocation::Indirect
               ? static_cast<uint64_t>(loc.dwarfRegNum) + static_cast<uint64_t>(static_cast<int64_t>(loc.offset))
               : 0;
}

/// Looks up every address in `addrs` through one `Query`, as a single stack walk would, and returns the sum of `mix`
/// over the locations found. Sets `found` to the number of addresses that have a record.
uint64_t walkAll(const StackMap& m, const std::vector<uint64_t>& addrs, size_t& found) {
    Query q(m);
    uint64_t sum = 0;
    found = 0;
    for (uint64_t ra : addrs)
        found += visit(q, ra, [&](const StackMapLocation& loc) { sum += mix(loc); });
    return sum;
}

/// Returns the time in microseconds on a steady clock. Only differences between two results mean anything.
double nowUs() {
    using namespace std::chrono;
    return duration<double, std::micro>(steady_clock::now().time_since_epoch()).count();
}

/// Returns the largest resident set size that the process has had so far, in KiB.
long maxRssKb() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_maxrss;
}


// ---------------------------------------------------------------------------------------------
// Options, checks and timings, and the mode that parses the section whole.
// ---------------------------------------------------------------------------------------------

/// The command line. The file comment describes the options.
struct Options {
    std::string path;          ///< The ELF file. May be empty, and is not read, if `synthN` is not 0.
    bool verify = false;
    int threads = 0;           ///< 0 if `--threads` was not given.
    int passes = 20;
    long sections = -1;        ///< If `synthN` is 0: negative to parse the section whole, 0 for one section per blob.
    long synthN = 0;           ///< The number of made-up sections, or 0 to read the ELF file.
    long synthR = 0;           ///< Records in each made-up section.
    int addThreads = 1;        ///< Values below 1 count as 1.
    bool shuffle = false;
    bool interleave = false;
    bool churn = false;
};

/// The hits and misses to look up, and the checksum expected of the hits.
///
/// All misses but the highest lie within the span of the return addresses, so `StackMap` cannot reject them by the
/// span of the whole set.
struct Probes {
    std::vector<uint64_t> hits;    ///< The return address of every record.
    std::vector<uint64_t> misses;  ///< Each hit plus 1, unless that is a hit too.
    uint64_t refSum = 0;           ///< The sum of `mix` over every location of every record.
};

/// Builds the probes for the records of `ref`. Hits and misses are each shuffled, with a fixed seed so that every run
/// looks them up in the same order.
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

/// Checks `m` against `ref`, prints the result with the first few differences, and returns whether there were none.
///
/// It compares the number of records, all four fields of each location of each record, and, if `checkFunctions` is
/// true, the number of functions. It checks that no address in `pr.misses` has a record. Under `BENCH_API` 5 it also
/// requires `StackMap::verifySections` to succeed. An address with records in two sections aborts the process before
/// that, when it is looked up.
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

/// Times `passes` walks over the hits and as many over the misses, and returns whether the checksum of the hits was
/// the expected one.
///
/// Prints `hit_ns` and `miss_ns`, the mean time for each address in nanoseconds. For a hit that includes reading the
/// record's locations. `passes` must be at least 1 and there must be a hit, or the printed times mean
/// nothing. This is not checked.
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
/// Prints two mean times in nanoseconds: `outside_ns`, to look up the address `outside`, and `lookup_ns`, to take a
/// `StackMapLookup` and destroy it.
///
/// `outside` should be below every return address in `m`. Nothing checks that. Each of the `passes` walks looks it up
/// as many times as there are hits. `passes` must be at least 1 and there must be a hit, or `outside_ns` means
/// nothing. This is not checked either.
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

/// Runs the mode that parses the `size` bytes at `data` as one section, checks and times it against `ref`, and
/// returns the exit status. `data` may be null if `size` is 0.
///
/// With `--threads`, all the threads make the first query at once, which must find that there are records, and each
/// then walks the hits, checking that all are found and that the checksum is right. Nothing is timed. Otherwise it
/// prints `parse_us` and `first_query_us`, the times of the parse and of the first query in microseconds, and the peak
/// resident size before the parse and after that query. It then verifies if asked to, and, unless that fails, times the
/// lookups.
int runParse(const Options& o, const uint8_t* data, size_t size, const Reference& ref) {
    const Probes pr = probesOf(ref);
    const long rssBefore = maxRssKb();

    StackMap m;
    double t0 = nowUs();
    const bool parsed = doParse(m, data, size);
    double t1 = nowUs();

    if (o.threads > 0) {
        // A map that indexes at its first query, as this source tree's does, has every thread racing to do so here.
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
// The mode that adds many sections (`BENCH_API` 5).
// ---------------------------------------------------------------------------------------------

/// One function and its records, in a form that can be written into a new section.
struct FnRecs {
    uint64_t address;
    std::vector<std::pair<uint32_t, std::vector<StackMapLocation>>> recs;  ///< (instruction offset, locations)
};

/// Returns the functions of the section that have records, in ascending order of address, each with its records in
/// ascending order of instruction offset.
///
/// Records are read and dropped by the rules of `referenceDecode`, so of two with one return address only the later
/// is returned. Function entries with the same address become one function. `d` may be null if `size` is 0.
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

/// A stack map section under construction: a sequence of complete version 3 blobs, empty at first.
///
/// The blobs have no constants and no live-outs, and give every function a stack size of 0.
class SectionWriter {
public:
    /// Appends one blob that holds the functions `fns` and their records, in the order given. The records get the IDs
    /// 0, 1, 2 and so on. No pointer may be null, and none is kept.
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
    /// Returns the section so far. The reference is valid while the writer exists, and its contents change with the
    /// next `blob`.
    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    /// Appends the bytes of `v`, in host byte order. `T` must be trivially copyable.
    template <class T>
    void put(T v) {
        const size_t at = bytes_.size();
        bytes_.resize(at + sizeof v);
        std::memcpy(bytes_.data() + at, &v, sizeof v);
    }
    /// Appends zeros until the length is a multiple of 8.
    void pad8() {
        while (bytes_.size() % 8)
            bytes_.push_back(0);
    }
    std::vector<uint8_t> bytes_;
};

/// One section to add to a map, and the return addresses of its records.
///
/// Maps borrow its bytes, so it must outlive its place in every map it was added to.
struct Sec {
    std::vector<uint64_t> words;  ///< The bytes, aligned to 8 and padded with zeros to a whole word.
    size_t size = 0;              ///< The length in bytes, without the padding.
    std::vector<uint64_t> ras;
    /// Returns a pointer to the first byte, valid until `words` is changed or destroyed. It may be null if there are
    /// no bytes.
    const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(words.data()); }
};

/// Returns a section with a copy of `bytes`, whose records have the return addresses `ras`.
Sec secOf(const std::vector<uint8_t>& bytes, std::vector<uint64_t> ras) {
    Sec s;
    s.size = bytes.size();
    s.words.assign((bytes.size() + 7) / 8, 0);
    std::memcpy(s.words.data(), bytes.data(), bytes.size());
    s.ras = std::move(ras);
    return s;
}

/// Returns the return address of every record of `fns`, in the order `SectionWriter::blob` writes them. No
/// pointer may be null.
std::vector<uint64_t> rasOf(const std::vector<const FnRecs*>& fns) {
    std::vector<uint64_t> out;
    for (const FnRecs* f : fns)
        for (const auto& r : f->recs)
            out.push_back(f->address + r.first);
    return out;
}

/// Writes `fns` into `n` new sections, or into one for each function if there are fewer functions than that. `n` must
/// be at least 1.
///
/// Each section gets a run of neighbours in `fns`. With `interleave` the functions are dealt out in turn instead, so
/// that the spans of sections can overlap.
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

/// Returns one section for each blob in the `size` bytes at `d`, holding a copy of the blob's bytes. Blobs are walked
/// as `referenceDecode` walks them. A return address that occurs twice in a blob is listed twice in `Sec::ras`.
/// `d` may be null if `size` is 0.
std::vector<Sec> blobSections(const uint8_t* d, size_t size) {
    std::vector<Sec> out;
    size_t pos = 0;
    while (pos + 16 <= size) {
        pos = (pos + 7) & ~static_cast<size_t>(7);
        if (pos + 16 > size || d[pos] != 3)
            break;
        const size_t start = pos;
        // A blob does not record its length, so its end is found by walking it.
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

/// Makes up `n` sections, each of one function with `r` records, and adds the functions and records to `ref`.
///
/// Each record has 4 `Indirect` locations, whose offsets vary a little between records and between functions. The
/// functions are packed closely from the address 0x7f0000000000 up: records are 16 bytes apart, and the next function
/// starts 32 bytes after the last record. The spans of the sections do not overlap.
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

/// Returns the number of bytes now allocated with `malloc`, as glibc reports them, or 0 with another C library.
size_t heapInUse() {
#if defined(__GLIBC__)
    const struct mallinfo2 mi = mallinfo2();
    return mi.uordblks + mi.hblkhd;
#else
    return 0;
#endif
}

/// Removes and adds sections of `m` 1,000 times on the calling thread, while `threads` - 1 others look up every record
/// and compare it with `ref`. Prints the result, starting `churn OK` or `churn FAILED`, and returns whether all went
/// well.
///
/// `m` must hold exactly the sections `secs`, of which there must be at least one, under the ids `ids`. `threads` must
/// be at least 2. The churned sections get new ids, which are written to `ids`.
///
/// Each round removes the churned sections in one call and adds them again one by one. They are the last section, or
/// the last 300 if there are more than 400. The round ends when one lookup taken after the adds has found a record of
/// each churned section that has any, or after 5 seconds without that. Running out of time is a failure, but the next
/// round still follows.
///
/// A record that is wrong is a failure too, as is one that is missing from a section that is not churned, and a
/// churned section of which a lookup sees only some records. A remove or an add that fails is one as well, and ends
/// the rounds early.
bool runChurn(StackMap& m, const std::vector<Sec>& secs, std::vector<StackMap::SectionId>& ids, const Reference& ref,
              int threads) {
    constexpr int kRounds = 1000;
    // `StackMap` collects new sections in a small group of at most 256 and merges that into the rest when it
    // overflows. Adding 300 therefore makes every round cross a merge while the readers walk.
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
    // `gen` is the last round whose adds are done, and `seen` the last one for which a reader has found a record of
    // each churned section that has any.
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

/// Runs the mode that adds many sections to one map, checks and times it, and returns the exit status.
///
/// The sections come from the `size` bytes at `data`, whose decoding is `ref`. With `--synthetic` they are made up
/// instead, `data` is not read, and `ref` must be empty. `data` may be null if `size` is 0.
///
/// If an add fails, it reports that and returns 1. Otherwise it prints, with times in microseconds:
///
/// - `add_us`, the elapsed time of all the adds, including starting and joining the threads that make them;
/// - `add_mean_us` and `add_max_us`, the mean and the longest time of one add;
/// - `first_query_us`, the time of the first query, by when every section is indexed already;
/// - `heap_per_section`, the growth of the `malloc` heap over the adds and that query, in bytes for each section. The
///   sections' own bytes are borrowed and not in it. It is `n/a` without glibc.
///
/// With `--churn` it then runs `runChurn` and does nothing more, or ends the program through `die` if `--threads` is
/// below 2. Without `--churn` it verifies if asked to, and, unless that fails, times the lookups and checks that all
/// the sections can be removed.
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

/// Reads the command line, decodes the section with the reference decoder unless sections are to be made up, and runs
/// the mode that the options select. Returns the exit status that the file comment gives.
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
