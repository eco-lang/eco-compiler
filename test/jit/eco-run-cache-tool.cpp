//===- eco-run-cache-tool.cpp - Inspect and doctor eco-run cache entries --===//
//
// A test tool of the eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md, step 5).
// Not built by ALL, not installed, not shipped.
//
//   eco-run-cache-tool info <entry>     kind, key, object offset and size, facts size
//   eco-run-cache-tool verify <dir>     checks every v1/*/??/*.o as a lookup would: "ok <n>", or
//                                       one "bad <path>: <why>" line per failure
//   eco-run-cache-tool reseal <entry>   recomputes both digests over the bytes now in the file and
//                                       writes them back (makes an entry that verifies but whose
//                                       object or facts the test broke)
//   eco-run-cache-tool runprof <file>   decodes a run profile (JitRunProfile): one line per section
//                                       (engine prefix, runs, records, predicted), or the refusal
//
// Each prints a message and exits 1 on an error.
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

// Checks `path` as Cache::lookup does, with the key from its file name; "" when it verifies.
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
