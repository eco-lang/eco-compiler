//===- JitDebugRegistration.h - gdb names for JIT code (JITLink) ----------===//
//
// Without help, gdb cannot name a function that the JIT compiled, because it does not know of an object file that the
// code belongs to. This component gives gdb those names.
//
// It uses the GDB JIT interface. The process keeps a list of object files that are in its memory, headed by the
// variable `__jit_debug_descriptor`. After each change to the list it calls `__jit_debug_register_code`, a function
// where gdb has a breakpoint, and gdb then reads the object that was added or forgets the one removed.
//
// The object gdb reads is a copy of the one that was linked. eco emits no DWARF debug information, so gdb learns the
// names of functions and not their source lines. The symbol table is enough for the names, provided that each section
// header gives the address at which the section was loaded (`sh_addr`), which is what this component writes into the
// copy.
//
// LLVM has a plugin for the same purpose, `ELFDebugObjectPlugin`, but it allocates its copies through the memory
// manager of the link. In eco's JIT engine that is the code slab, whose space is for the program, so the copies here
// are on the C++ heap instead.
//
// Only objects linked by JITLink are seen, and only ELF ones are registered. The component is built only on Linux.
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

/// A JITLink plugin that keeps gdb informed of the ELF objects its layer links.
///
/// The plugin owns a copy of each object that it can register, from the start of the object's link. Once the object is
/// emitted the copy is registered with the debugger, and it stays registered until the object's resources are removed
/// or the plugin is destroyed. The destructor unregisters every copy before freeing it, so that the debugger's list
/// never names freed memory.
///
/// The layer calls the member functions as it links and removes objects, which can be while the program runs on another
/// thread. Calls for different links may overlap.
class GdbJitRegistrationPlugin final : public llvm::orc::ObjectLinkingLayer::Plugin {
public:
    /// Creates a plugin that has registered nothing.
    GdbJitRegistrationPlugin();
    ~GdbJitRegistrationPlugin() override;

    /// Copies `inputObject`, for registration once it is emitted. An object that is not ELF64 little-endian, or whose
    /// ELF header does not lead to usable section headers and a section name table inside the buffer, is left
    /// unregistered without an error.
    void notifyMaterializing(llvm::orc::MaterializationResponsibility &mr,
                             llvm::jitlink::LinkGraph &g, llvm::jitlink::JITLinkContext &ctx,
                             llvm::MemoryBufferRef inputObject) override;
    /// Arranges for the load addresses of the object's `SHF_ALLOC` sections to be written into its copy, once memory
    /// has been allocated for them. Such a section is skipped, and keeps the `sh_addr` it came with, if it has no
    /// readable name, if another of them has the same name, or if it has nothing left in the link graph.
    void modifyPassConfig(llvm::orc::MaterializationResponsibility &mr, llvm::jitlink::LinkGraph &g,
                          llvm::jitlink::PassConfiguration &config) override;
    /// Registers the object's copy with the debugger and files it under the object's resource key. Does
    /// nothing for an object that has no copy. If the object's resource tracker has already been removed, returns an
    /// error, and the copy is freed unregistered.
    llvm::Error notifyEmitted(llvm::orc::MaterializationResponsibility &mr) override;
    /// Frees the copy of an object whose link failed before `notifyEmitted` was called for it. After that call, this
    /// does nothing.
    llvm::Error notifyFailed(llvm::orc::MaterializationResponsibility &mr) override;
    /// Unregisters and frees the copies filed under `key`.
    llvm::Error notifyRemovingResources(llvm::orc::JITDylib &jd,
                                        llvm::orc::ResourceKey key) override;
    /// Files the copies of `src` under `dst`, beside those already there. They stay registered throughout.
    void notifyTransferringResources(llvm::orc::JITDylib &jd, llvm::orc::ResourceKey dst,
                                     llvm::orc::ResourceKey src) override;

private:
    struct Copy;

    std::mutex mu_;   ///< Guards both maps.
    /// Copies of objects still being linked. The key only identifies the link and is never dereferenced.
    std::map<llvm::orc::MaterializationResponsibility *, std::unique_ptr<Copy>> pending_;
    /// Copies the debugger has been told about.
    std::map<llvm::orc::ResourceKey, std::vector<std::unique_ptr<Copy>>> registered_;
};

} // namespace eco::run

#endif // ECO_JIT_DEBUG_REGISTRATION_H
