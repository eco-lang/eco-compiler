//===- EcoDeferredBodies.cpp - Function bodies read when they are needed --===//

#include "EcoDeferredBodies.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"

#include "llvm/ADT/STLExtras.h"

using namespace mlir;

namespace eco {

OwningOpRef<ModuleOp> DeferredBodies::readModule(std::unique_ptr<llvm::MemoryBuffer> bytes, size_t offset,
                                                 MLIRContext *context) {
    Source *source;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        source = &sources_.emplace_back(context);
    }
    source->bytes = std::move(bytes);
    const llvm::MemoryBufferRef ref(source->bytes->getBuffer().substr(offset), source->bytes->getBufferIdentifier());
    source->reader = std::make_unique<BytecodeReader>(ref, source->config, /*lazyLoad=*/true);
    Block block;
    // Everything but the functions is read at once.
    auto now = [&](Operation *op) {
        if (!isa<LLVM::LLVMFuncOp>(op))
            return true;
        source->functions.push_back(op);
        return false;
    };
    if (failed(source->reader->readTopLevel(&block, now)) || !llvm::hasSingleElement(block))
        return nullptr;
    auto module = dyn_cast<ModuleOp>(&block.front());
    if (!module)
        return nullptr;
    module->remove();
    return OwningOpRef<ModuleOp>(module);
}

void DeferredBodies::index() {
    size_t count = 0;
    for (Source &s : sources_)
        count += s.functions.size();
    bodyOf_.reserve(count);
    for (Source &s : sources_) {
        for (Operation *f : s.functions)
            bodyOf_[f] = &bodies_.emplace_back(&s);
        s.functions = {};
    }
}

bool DeferredBodies::ensure(Operation *op) const {
    auto it = bodyOf_.find(op);
    if (it == bodyOf_.end())
        return true;
    Body &body = *it->second;
    if (body.read.load(std::memory_order_acquire))
        return true;
    std::lock_guard<std::mutex> lock(body.source->mutex);
    if (body.read.load(std::memory_order_relaxed))
        return true;
    if (body.source->reader->isMaterializable(op)) {
        if (failed(body.source->reader->materialize(op)))
            return false;
        if (afterRead_)
            afterRead_(op);
    }
    body.read.store(true, std::memory_order_release);
    return true;
}

bool DeferredBodies::ensureAll(llvm::function_ref<bool()> stop) const {
    for (auto &b : bodyOf_)
        if ((stop && stop()) || !ensure(b.first))
            return false;
    return true;
}

void DeferredBodies::forget(Operation *op) { bodyOf_.erase(op); }

} // namespace eco
