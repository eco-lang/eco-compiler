#pragma once

// A program cache in memory (tiering 12, A3/A4) for the lazy JIT's C++ tests: item bytes by item,
// the set id the BLAKE3 of the module's. Moved here from JitTierCacheTest.cpp for U21, whose
// feedback-fallback case (JitProfileTest.cpp) needs a program manifest too.

#include "../../runtime/src/jit/EcoProgramCache.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/MemoryBuffer.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

/**
 * Enough for the manifest's tests.
 */
struct MemoryProgramCache : eco::jit::ProgramCache {
    std::mutex m;
    std::map<eco::jit::ProgramItem, std::string> items;
    eco::jit::Digest setId{};
    unsigned manifestStores = 0;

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
    void store(const eco::jit::ProgramKey &, eco::jit::ProgramItem item, const eco::jit::Digest &set,
               std::string bytes) override {
        std::lock_guard<std::mutex> lock(m);
        if (set != setId)
            return;
        items[item] = std::move(bytes);
        if (item == eco::jit::ProgramItem::Manifest)
            ++manifestStores;
    }
    struct Sink : eco::jit::ProgramItemSink {
        MemoryProgramCache &c;
        std::string bytes;
        explicit Sink(MemoryProgramCache &c) : c(c) {}
        bool write(const char *d, size_t n) override {
            bytes.append(d, n);
            return true;
        }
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

