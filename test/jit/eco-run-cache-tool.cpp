//===- eco-run-cache-tool.cpp - Inspect and doctor eco-run cache entries --===//
//
// This tool lets a test script examine the files of eco-run's object cache without knowing their formats. It shows what
// a file says about itself, checks a whole cache directory, and repairs the digests of a file that a test has altered.
// `EcoRunCache.h` describes the directory and the file format, and `EcoRunProfile.h` the run profiles. An entry is one
// compiled object together with its facts, which are a text.
//
//   eco-run-cache-tool info <file>      prints what the header of an entry or program item says: kind, key, offset and
//                                       size of the object, and size of the facts. For a program item, the object is
//                                       the item's bytes and the facts are its trailer. The digest of the object and
//                                       the facts is not checked.
//   eco-run-cache-tool verify <dir>     checks the entries of every build of eco-run in the cache directory <dir>.
//                                       Prints "ok <n>", where <n> is the number of entries, or one line
//                                       "bad <path>: <why>" for each bad one.
//   eco-run-cache-tool reseal <file>    computes both digests again for the bytes that are now in the file, and
//                                       writes a new header with them in place. A test can thus alter the object or
//                                       the facts of an entry without the digests giving it away. The kind, the key and
//                                       the sizes are taken from the old header. Only the sizes are checked: with
//                                       the size of the header they must add up to the size of the file.
//   eco-run-cache-tool runprof <file>   decodes a run profile. Prints one line for each section, with the first
//                                       12 digits of its engine key, `runs`, `run_ms`, the number of records, and how
//                                       many of them `profileVote` calls predicted and confident, or prints
//                                       "refused <why>".
//
// The exit status is 0 on success. It is 1 after an error that was noticed, a bad entry, a refused profile or a wrong
// command line. Lines that begin with "bad" or "refused" go to standard output, and other messages about a failure to
// standard error.
//
// `verify` looks at each file in a directory with a two-character name, whatever the file is called. Program items,
// last-run records, run profiles and temporary files are not checked. A directory that is missing or cannot be read
// counts as empty, so "ok 0" can also mean that there is no cache at <dir>.
//
// The build makes this tool only on request or for a target that needs it, and does not install it.
// There is no such tool on Windows, where eco-run has no cache.
//
//===----------------------------------------------------------------------===//

#include "EcoRunCache.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/Endian.h"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace cache = eco::run::cache;

namespace {

/// Reads the file at `path` into `out`, replacing what was there, and returns whether that succeeded. If the file
/// cannot be opened, `out` is unchanged. After a read error it holds the bytes read until then.
bool readFile(const std::string &path, std::vector<uint8_t> &out) {
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    out.clear();
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
        out.insert(out.end(), buf, buf + n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

/// Returns the names in the directory `dir`, without `.` and `..`, in no particular order. A directory that cannot be
/// opened gives an empty list, and a read error ends the list early. Neither is reported.
std::vector<std::string> list(const std::string &dir) {
    std::vector<std::string> names;
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, ".."))
                names.emplace_back(e->d_name);
        closedir(d);
    }
    return names;
}

/// Returns why the file at `path` is not a sound entry, or an empty string if it is one. `name` must be the last part
/// of `path`, and gives the key that the entry should have.
///
/// The file must be a regular one that belongs to the user and is not writable by its group or by others. Its header
/// must be valid, its key must match `name`, and the digest of its object and facts must be right.
///
/// These are checks that `Cache::lookup` makes too, written again here, but the two are not the same. `lookup` also
/// compares the kind with the one asked for and applies the size limit, and it normally deletes a bad file. This
/// function deletes nothing, accepts any kind that `decodeHeader` does, and does not check that the file is in the
/// directory named by the first two digits of its key.
std::string check(const std::string &path, const std::string &name) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0)
        return "cannot stat";
    if (!S_ISREG(st.st_mode))
        return "not a regular file";
    if (st.st_uid != geteuid() || (st.st_mode & 022))
        return "owner or mode";
    std::vector<uint8_t> bytes;
    if (!readFile(path, bytes))
        return "cannot read";
    auto h = cache::decodeHeader(bytes, bytes.size());
    if (!h)
        return "header: " + llvm::toString(h.takeError());
    if (name.size() != 66 || cache::toHex(h->key) + ".o" != name)
        return "key does not match the name";
    llvm::BLAKE3 p;
    p.update(llvm::ArrayRef<uint8_t>(bytes.data() + cache::kHeaderBytes, h->objectSize + h->factsSize));
    if (p.final() != h->payloadDigest)
        return "payload digest";
    return "";
}

} // namespace

/// Runs the command that the file comment describes under the name `argv[1]` on the path `argv[2]`, and returns the
/// exit status.
int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: eco-run-cache-tool info|verify|reseal|runprof <path>\n");
        return 1;
    }
    const std::string cmd = argv[1], path = argv[2];
    if (cmd == "info") {
        std::vector<uint8_t> bytes;
        if (!readFile(path, bytes)) {
            std::fprintf(stderr, "cannot read %s\n", path.c_str());
            return 1;
        }
        auto h = cache::decodeHeader(bytes, bytes.size());
        if (!h) {
            std::fprintf(stderr, "%s: %s\n", path.c_str(), llvm::toString(h.takeError()).c_str());
            return 1;
        }
        std::printf("kind %u\nkey %s\nobject-offset %zu\nobject-size %llu\nfacts-size %llu\n",
                    (unsigned)h->kind, cache::toHex(h->key).c_str(), cache::kHeaderBytes,
                    (unsigned long long)h->objectSize, (unsigned long long)h->factsSize);
        return 0;
    }
    if (cmd == "verify") {
        unsigned ok = 0, bad = 0;
        const std::string v1 = path + "/v1";
        for (const std::string &id : list(v1)) {
            // These two are not the directories of a build.
            if (id == "tmp" || id == "last")
                continue;
            for (const std::string &shard : list(v1 + "/" + id)) {
                if (shard.size() != 2)
                    continue;
                const std::string sd = v1 + "/" + id + "/" + shard;
                for (const std::string &e : list(sd)) {
                    const std::string why = check(sd + "/" + e, e);
                    if (why.empty()) {
                        ++ok;
                    } else {
                        ++bad;
                        std::printf("bad %s/%s: %s\n", sd.c_str(), e.c_str(), why.c_str());
                    }
                }
            }
        }
        if (bad == 0)
            std::printf("ok %u\n", ok);
        return bad ? 1 : 0;
    }
    if (cmd == "reseal") {
        std::vector<uint8_t> bytes;
        if (!readFile(path, bytes) || bytes.size() < cache::kHeaderBytes + 2) {
            std::fprintf(stderr, "cannot read %s\n", path.c_str());
            return 1;
        }
        // `decodeHeader` would refuse a header that no longer matches its own digest, so the fields are read at their
        // offsets.
        using namespace llvm::support::endian;
        const uint64_t objectSize = read64le(bytes.data() + 48);
        const uint64_t factsSize = read64le(bytes.data() + 56);
        if (objectSize > bytes.size() - cache::kHeaderBytes ||
            factsSize != bytes.size() - cache::kHeaderBytes - objectSize) {
            std::fprintf(stderr, "%s: sizes do not match the file\n", path.c_str());
            return 1;
        }
        const auto key = [&] {
            eco::jit::Digest d;
            std::memcpy(d.data(), bytes.data() + 16, 32);
            return d;
        }();
        const auto kind = (eco::jit::CachedKind)read32le(bytes.data() + 12);
        const auto header = cache::encodeHeader(
            kind, key, llvm::ArrayRef<uint8_t>(bytes.data() + cache::kHeaderBytes, objectSize),
            llvm::ArrayRef<uint8_t>(bytes.data() + cache::kHeaderBytes + objectSize, factsSize));
        std::FILE *f = std::fopen(path.c_str(), "r+b");
        if (!f || std::fwrite(header.data(), 1, header.size(), f) != header.size()) {
            std::fprintf(stderr, "cannot write %s\n", path.c_str());
            if (f)
                std::fclose(f);
            return 1;
        }
        std::fclose(f);
        return 0;
    }
    if (cmd == "runprof") {
        std::vector<uint8_t> bytes;
        if (!readFile(path, bytes)) {
            std::fprintf(stderr, "cannot read %s\n", path.c_str());
            return 1;
        }
        auto p = cache::decodeRunProfile(llvm::StringRef(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
        if (!p) {
            std::printf("refused %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        for (const cache::ProfileSection &s : p->sections) {
            unsigned predicted = 0, confident = 0;
            for (const cache::ProfileRecord &r : s.records) {
                const cache::ProfileVote v = cache::profileVote(r.seen, r.hot);
                predicted += v.predicted;
                confident += v.confident;
            }
            std::printf("section %s runs %u run_ms %llu records %zu predicted %u confident %u\n",
                        s.engine.substr(0, 12).c_str(), s.runs, (unsigned long long)s.runMs,
                        s.records.size(), predicted, confident);
        }
        return 0;
    }
    std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
    return 1;
}
