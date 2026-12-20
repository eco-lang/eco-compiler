//===- EcoProgramManifest.cpp - The unit manifest of a program set ---------===//
//
// See EcoProgramManifest.h.
//
//===----------------------------------------------------------------------===//

#include "EcoProgramManifest.h"

#include "EcoByteCodec.h"

#include "llvm/Support/BLAKE3.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace eco::jit {

namespace {
constexpr llvm::StringLiteral kManifestMagic("eco-unit-manifest=1\n");
} // namespace

Digest manifestRequestDigest(llvm::StringRef requestLines) {
    return llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(
        reinterpret_cast<const uint8_t *>(requestLines.data()), requestLines.size()));
}

std::optional<Digest> ProgramManifest::find(CachedKind kind, uint32_t id, const Digest &request) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(slot(kind, id));
    if (it == map_.end() || it->second.request != request)
        return std::nullopt;
    return it->second.entry;
}

void ProgramManifest::record(CachedKind kind, uint32_t id, const Digest &request, const Digest &entry) {
    if (!holds(kind))
        return;
    std::lock_guard<std::mutex> lock(mu_);
    Entry &e = map_[slot(kind, id)];
    if (e.request == request && e.entry == entry)
        return;
    e.request = request;
    e.entry = entry;
    ++generation_;
}

uint64_t ProgramManifest::generation() const {
    std::lock_guard<std::mutex> lock(mu_);
    return generation_;
}

size_t ProgramManifest::size() const {
    std::lock_guard<std::mutex> lock(mu_);
    return map_.size();
}

std::string ProgramManifest::encode() const {
    std::vector<std::pair<uint64_t, Entry>> entries;
    {
        std::lock_guard<std::mutex> lock(mu_);
        entries.assign(map_.begin(), map_.end());
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    bytes::Writer w;
    w.raw(kManifestMagic);
    w.u32((uint32_t)entries.size());
    for (const auto &[s, e] : entries) {
        w.u32((uint32_t)(s >> 32));
        w.u32((uint32_t)s);
        w.raw(llvm::StringRef(reinterpret_cast<const char *>(e.request.data()), 32));
        w.raw(llvm::StringRef(reinterpret_cast<const char *>(e.entry.data()), 32));
    }
    return w.take();
}

llvm::Error ProgramManifest::decode(llvm::StringRef in) {
    bytes::Reader r(in);
    r.expect(kManifestMagic);
    const uint32_t n = r.count(72);
    std::unordered_map<uint64_t, Entry> map;
    map.reserve(n);
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        const uint32_t kind = r.u32();
        const uint32_t id = r.u32();
        llvm::StringRef req = r.raw(32), ent = r.raw(32);
        if (!r.ok())
            break;
        if (!holds((CachedKind)kind))
            return llvm::createStringError("manifest: entry kind " + std::to_string(kind));
        Entry e;
        std::memcpy(e.request.data(), req.data(), 32);
        std::memcpy(e.entry.data(), ent.data(), 32);
        if (!map.emplace(slot((CachedKind)kind, id), e).second)
            return llvm::createStringError("manifest: an entry named twice");
    }
    if (!r.atEnd())
        return llvm::createStringError("manifest: truncated, malformed or trailing bytes");
    std::lock_guard<std::mutex> lock(mu_);
    map_ = std::move(map);
    ++generation_;
    return llvm::Error::success();
}

void ProgramManifest::noteHit() const {
    std::lock_guard<std::mutex> lock(mu_);
    ++hits_;
}
void ProgramManifest::noteMiss() const {
    std::lock_guard<std::mutex> lock(mu_);
    ++misses_;
}
uint64_t ProgramManifest::hits() const {
    std::lock_guard<std::mutex> lock(mu_);
    return hits_;
}
uint64_t ProgramManifest::misses() const {
    std::lock_guard<std::mutex> lock(mu_);
    return misses_;
}

} // namespace eco::jit
