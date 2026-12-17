//===- JitDebugRegistration.h - gdb names for JIT code (JITLink) ----------===//
//
// A debugger finds JIT code through the GDB JIT interface: the process links
// an in-memory object file into `__jit_debug_descriptor` and calls
// `__jit_debug_register_code`, where gdb has a breakpoint. eco emits no DWARF,
// but an object's symbol table is enough for gdb to name functions once each
// allocated section's `sh_addr` holds its load address
// (plans/eco-run-jit-15-tooling-and-release.md, D5).
//
// LLVM's ELFDebugObjectPlugin allocates its copies through the link's memory
// manager, which is eco-run's code slab; master ruling M24 forbids that. This
// plugin keeps its copies on the heap. JITLink only; Linux (ELF) only.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_DEBUG_REGISTRATION_H
#define ECO_JIT_DEBUG_REGISTRATION_H

#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"

namespace eco::run {

/**
 * Registers a heap copy of every ELF object JITLink links with the GDB JIT
 * interface, its allocated sections' `sh_addr` set to their load addresses.
 */
class GdbJitRegistrationPlugin final : public llvm::orc::ObjectLinkingLayer::Plugin {
public:
    GdbJitRegistrationPlugin();
    ~GdbJitRegistrationPlugin() override;

    // Copies the input object; objects that are not ELF64 little-endian, or
    // whose section headers lie outside the buffer, are not registered.
    void notifyMaterializing(llvm::orc::MaterializationResponsibility &mr,
                             llvm::jitlink::LinkGraph &g, llvm::jitlink::JITLinkContext &ctx,
                             llvm::MemoryBufferRef inputObject) override;
    // Adds a post-allocation pass that writes each uniquely named allocated
    // section's load address into the copy.
    void modifyPassConfig(llvm::orc::MaterializationResponsibility &mr, llvm::jitlink::LinkGraph &g,
                          llvm::jitlink::PassConfiguration &config) override;
    // Registers the copy with the debugger, under the object's resource key.
    llvm::Error notifyEmitted(llvm::orc::MaterializationResponsibility &mr) override;
    // Drops the copy of an object that failed to link.
    llvm::Error notifyFailed(llvm::orc::MaterializationResponsibility &mr) override;
    // Unregisters and frees the copies filed under `key`.
    llvm::Error notifyRemovingResources(llvm::orc::JITDylib &jd,
                                        llvm::orc::ResourceKey key) override;
    // Files the copies of `src` under `dst`.
    void notifyTransferringResources(llvm::orc::JITDylib &jd, llvm::orc::ResourceKey dst,
                                     llvm::orc::ResourceKey src) override;

private:
    struct Copy;

    std::mutex mu_;
    std::map<llvm::orc::MaterializationResponsibility *, std::unique_ptr<Copy>> pending_;
    std::map<llvm::orc::ResourceKey, std::vector<std::unique_ptr<Copy>>> registered_;
};

} // namespace eco::run

#endif // ECO_JIT_DEBUG_REGISTRATION_H
