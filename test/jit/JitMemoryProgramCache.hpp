#pragma once

// The lazy JIT can find a unit's cached objects through the manifest, a program item that lists their keys. A test of
// that needs a program cache that keeps the manifest from one load to the next. This header has one with no files, so
// that such a test does not depend on the cache on disk.
//
// `eco::jit::ProgramCache`, in EcoProgramCache.h, is the interface, and explains items, set ids and program keys. The
// cache here implements only as much of it as those tests need. The comment on `MemoryProgramCache` says where it
// falls short.

#include "../../runtime/src/jit/EcoProgramCache.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/MemoryBuffer.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

/// A program cache in memory, which holds the items of one program and writes no files.
///
/// The set id is the BLAKE3 digest of the module item last committed through a sink. The cache is simpler than
/// `ProgramCache` asks:
///
/// - Program keys are ignored. An object must be used for one program only, because the items of one would be returned
///   for another.
/// - Committing another module changes the set id but keeps the other items, which are then found under the new one.
/// - `store` treats the module item like any other: it drops it unless the set id matches, and never changes
///   the set id.
/// - An empty item is accepted, by `store` and by `commit` of a sink.
/// - `loadFailed` removes the item even if it was stored after the load that failed.
///
/// The overridden functions may be called from several threads at once. All but `streamModule`, which uses none of the
/// data members, lock `m`, and so does `commit` of a sink. A test that reads a data member while another thread may use
/// the cache must hold `m` itself.
struct MemoryProgramCache : eco::jit::ProgramCache {
    std::mutex m; ///< Guards the other data members.
    std::map<eco::jit::ProgramItem, std::string> items;
    eco::jit::Digest setId{};    ///< The set id of the last module committed. All zeros before the first.
    unsigned manifestStores = 0; ///< How many times `store` has accepted a manifest.

    /// Returns the BLAKE3 digest of `b`. The set id is made with it when a module item is committed.
    static eco::jit::Digest digestOf(llvm::StringRef b) {
        return llvm::BLAKE3::hash(
            llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(b.data()), b.size()));
    }
    std::optional<eco::jit::LoadedProgramModule> loadModule(const eco::jit::ProgramKey &) override {
        std::lock_guard<std::mutex> lock(m);
        auto it = items.find(eco::jit::ProgramItem::Module);
        if (it == items.end())
            return std::nullopt;
        eco::jit::LoadedProgramModule out;
        out.bytes = llvm::MemoryBuffer::getMemBufferCopy(it->second, "module");
        out.setId = digestOf(it->second);
        return out;
    }
    std::unique_ptr<llvm::MemoryBuffer> load(const eco::jit::ProgramKey &, eco::jit::ProgramItem item,
                                             const eco::jit::Digest &set) override {
        std::lock_guard<std::mutex> lock(m);
        auto it = items.find(item);
        if (it == items.end() || set != setId)
            return nullptr;
        return llvm::MemoryBuffer::getMemBufferCopy(it->second, "item");
    }
    /// Stores the item before it returns, or drops it if `set` is not the present set id.
    void store(const eco::jit::ProgramKey &, eco::jit::ProgramItem item, const eco::jit::Digest &set,
               std::string bytes) override {
        std::lock_guard<std::mutex> lock(m);
        if (set != setId)
            return;
        items[item] = std::move(bytes);
        if (item == eco::jit::ProgramItem::Manifest)
            ++manifestStores;
    }
    /// A module item being collected in memory, which reaches the cache only when it is committed.
    ///
    /// It refers to the cache that made it, which must outlive it.
    struct Sink : eco::jit::ProgramItemSink {
        MemoryProgramCache &c; ///< The cache to commit to. Not owned.
        std::string bytes;
        /// Creates an empty sink for `c`, and keeps the reference.
        explicit Sink(MemoryProgramCache &c) : c(c) {}
        bool write(const char *d, size_t n) override {
            bytes.append(d, n);
            return true;
        }
        /// Stores the module item before it returns, and makes its digest the set id of the cache. It always succeeds.
        std::optional<eco::jit::Digest> commit() override {
            std::lock_guard<std::mutex> lock(c.m);
            c.setId = digestOf(bytes);
            c.items[eco::jit::ProgramItem::Module] = bytes;
            return c.setId;
        }
    };
    std::unique_ptr<eco::jit::ProgramItemSink> streamModule(const eco::jit::ProgramKey &) override {
        return std::make_unique<Sink>(*this);
    }
    void loadFailed(const eco::jit::ProgramKey &, eco::jit::ProgramItem item, llvm::StringRef) override {
        std::lock_guard<std::mutex> lock(m);
        items.erase(item);
    }
};

