//===- JitDebugRegistration.cpp - gdb names for JIT code (JITLink) --------===//
//
// A copy goes through three steps, each in a different callback. It is made when JITLink starts on the object, its
// section headers receive the load addresses once memory is allocated, and it is added to the debugger's list once the
// object is emitted. All three are part of the link. The lazy engine points a function's slot at a new body only after
// the link has returned, so gdb knows the body before a call through the slot can reach it.
//
// This file has two locks. The plugin's own guards its maps. `gDescriptorMu` guards the debugger's list, which
// belongs to the process and is shared by every plugin object. The destructor takes the second while holding the
// first, so no function may take them in the opposite order. `notifyEmitted` takes each of them while LLVM holds the
// lock of its session, so code that holds either must not call into the session.
//
//===----------------------------------------------------------------------===//

#include "JitDebugRegistration.h"

#include <elf.h>

#include <cstring>
#include <string>
#include <unordered_map>

#include "llvm/ExecutionEngine/JITLink/JITLink.h"
#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderGDB.h"   // jit_descriptor, jit_code_entry

// LLVM defines both of these, but its header declares neither. gdb finds them by name, so the command that strips a
// release `eco-run` has to keep the two symbols.
extern "C" {
/// The head of the debugger's list of objects, with the latest change to it.
extern jit_descriptor __jit_debug_descriptor;
/// Tells an attached debugger that `__jit_debug_descriptor` describes a change.
void __jit_debug_register_code();
}

namespace eco::run {
namespace {

/// The lock held while `__jit_debug_descriptor` and its list are changed and the debugger is told. It protects them
/// only from the functions of this file, which are the only code in `eco-run` that registers objects.
std::mutex gDescriptorMu;

/// The section headers and section name table of an ELF64 little-endian object in memory.
///
/// The pointers refer into the object's bytes and are valid for as long as those are. They are null until `viewElf`
/// fills the view in.
struct ElfView {
    Elf64_Shdr *headers = nullptr;
    size_t count = 0;
    const char *names = nullptr;   ///< The name table, `namesSize` bytes. The last string may lack a terminator.
    size_t namesSize = 0;
};

/// Fills in `out` from the object of `size` bytes at `bytes`, and returns whether it could. It returns false, leaving
/// `out` as it was, if the object is not ELF64 little-endian, or if its ELF header does not lead to usable section
/// headers and a section name table inside it. The contents of the sections are not checked. `bytes` must be
/// aligned for the ELF64 header types.
bool viewElf(char *bytes, size_t size, ElfView &out) {
    if (size < sizeof(Elf64_Ehdr))
        return false;
    auto *eh = reinterpret_cast<Elf64_Ehdr *>(bytes);
    if (std::memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_ident[EI_DATA] != ELFDATA2LSB || eh->e_shentsize != sizeof(Elf64_Shdr) ||
        eh->e_shoff == 0 || eh->e_shoff > size || (eh->e_shoff % alignof(Elf64_Shdr)) != 0)
        return false;
    if (size - eh->e_shoff < sizeof(Elf64_Shdr))
        return false;
    auto *sh = reinterpret_cast<Elf64_Shdr *>(bytes + eh->e_shoff);
    // An object with too many sections for the 16-bit fields keeps the real count and index in section header 0.
    const uint64_t count = eh->e_shnum != 0 ? eh->e_shnum : sh[0].sh_size;
    const uint64_t namesIndex = eh->e_shstrndx != SHN_XINDEX ? eh->e_shstrndx : sh[0].sh_link;
    if (count == 0 || count > (size - eh->e_shoff) / sizeof(Elf64_Shdr) || namesIndex >= count)
        return false;
    const Elf64_Shdr &names = sh[namesIndex];
    if (names.sh_offset > size || names.sh_size > size - names.sh_offset)
        return false;
    out.headers = sh;
    out.count = static_cast<size_t>(count);
    out.names = bytes + names.sh_offset;
    out.namesSize = static_cast<size_t>(names.sh_size);
    return true;
}

/// Returns the name of `header`, a section header of `view`, or an empty string if the name does not start and end
/// inside the name table. The result refers into the object's bytes and is valid for as long as they are.
llvm::StringRef sectionName(const ElfView &view, const Elf64_Shdr &header) {
    if (header.sh_name >= view.namesSize)
        return {};
    const char *start = view.names + header.sh_name;
    const size_t max = view.namesSize - header.sh_name;
    const size_t len = strnlen(start, max);
    return len == max ? llvm::StringRef() : llvm::StringRef(start, len);
}

} // namespace

/// A copy of one object, together with its entry in the debugger's list.
///
/// While registered, a copy must be neither moved nor freed, because the list points at `entry` and `entry` at `bytes`.
/// Destroying a copy does not unregister it.
struct GdbJitRegistrationPlugin::Copy {
    std::unique_ptr<char[]> bytes;
    size_t size = 0;
    jit_code_entry entry{};
    bool registered = false;
};

namespace {

/// Adds `entry`, describing the object of `size` bytes at `bytes`, to the debugger's list and tells the debugger. Both
/// `entry` and the bytes must stay in place until `unregisterWithDebugger` has returned.
void registerWithDebugger(jit_code_entry &entry, const char *bytes, size_t size) {
    std::lock_guard<std::mutex> lock(gDescriptorMu);
    entry.symfile_addr = bytes;
    entry.symfile_size = size;
    entry.prev_entry = nullptr;
    entry.next_entry = __jit_debug_descriptor.first_entry;
    if (entry.next_entry)
        entry.next_entry->prev_entry = &entry;
    __jit_debug_descriptor.first_entry = &entry;
    __jit_debug_descriptor.relevant_entry = &entry;
    __jit_debug_descriptor.action_flag = JIT_REGISTER_FN;
    __jit_debug_register_code();
}

/// Removes `entry` from the debugger's list and tells the debugger. `entry` must be in the list. Once this returns, the
/// entry and its object may be freed.
void unregisterWithDebugger(jit_code_entry &entry) {
    std::lock_guard<std::mutex> lock(gDescriptorMu);
    if (entry.prev_entry)
        entry.prev_entry->next_entry = entry.next_entry;
    else
        __jit_debug_descriptor.first_entry = entry.next_entry;
    if (entry.next_entry)
        entry.next_entry->prev_entry = entry.prev_entry;
    __jit_debug_descriptor.relevant_entry = &entry;
    __jit_debug_descriptor.action_flag = JIT_UNREGISTER_FN;
    __jit_debug_register_code();
}

} // namespace

GdbJitRegistrationPlugin::GdbJitRegistrationPlugin() = default;

GdbJitRegistrationPlugin::~GdbJitRegistrationPlugin() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto &[key, copies] : registered_)
        for (std::unique_ptr<Copy> &c : copies)
            if (c->registered)
                unregisterWithDebugger(c->entry);
}

void GdbJitRegistrationPlugin::notifyMaterializing(llvm::orc::MaterializationResponsibility &mr,
                                                   llvm::jitlink::LinkGraph &,
                                                   llvm::jitlink::JITLinkContext &,
                                                   llvm::MemoryBufferRef inputObject) {
    auto c = std::make_unique<Copy>();
    c->size = inputObject.getBufferSize();
    c->bytes = std::make_unique<char[]>(c->size);
    std::memcpy(c->bytes.get(), inputObject.getBufferStart(), c->size);
    ElfView view;
    if (!viewElf(c->bytes.get(), c->size, view))
        return;
    std::lock_guard<std::mutex> lock(mu_);
    pending_[&mr] = std::move(c);
}

void GdbJitRegistrationPlugin::modifyPassConfig(llvm::orc::MaterializationResponsibility &mr,
                                                llvm::jitlink::LinkGraph &,
                                                llvm::jitlink::PassConfiguration &config) {
    Copy *c = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = pending_.find(&mr);
        if (it == pending_.end())
            return;
        c = it->second.get();
    }
    // The pass may keep `c`: the copy stays in `pending_` until `notifyEmitted` or `notifyFailed` takes it out,
    // when the passes are over.
    //
    // JITLink's graph has one section per name, so it cannot tell apart two ELF sections that share one. eco puts each
    // function in a section of its own by default, and then only data is affected.
    config.PostAllocationPasses.push_back([c](llvm::jitlink::LinkGraph &g) -> llvm::Error {
        ElfView view;
        if (!viewElf(c->bytes.get(), c->size, view))
            return llvm::Error::success();
        std::unordered_map<std::string, unsigned> uses;
        for (size_t i = 0; i < view.count; ++i)
            if (view.headers[i].sh_flags & SHF_ALLOC)
                ++uses[sectionName(view, view.headers[i]).str()];
        for (size_t i = 0; i < view.count; ++i) {
            Elf64_Shdr &h = view.headers[i];
            if (!(h.sh_flags & SHF_ALLOC))
                continue;
            const llvm::StringRef name = sectionName(view, h);
            if (name.empty() || uses[name.str()] != 1)
                continue;
            llvm::jitlink::Section *sec = g.findSectionByName(name);
            if (!sec)
                continue;
            llvm::jitlink::SectionRange range(*sec);
            if (!range.empty())
                h.sh_addr = range.getStart().getValue();
        }
        return llvm::Error::success();
    });
}

llvm::Error GdbJitRegistrationPlugin::notifyEmitted(llvm::orc::MaterializationResponsibility &mr) {
    std::unique_ptr<Copy> c;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = pending_.find(&mr);
        if (it == pending_.end())
            return llvm::Error::success();
        c = std::move(it->second);
        pending_.erase(it);
    }
    return mr.withResourceKeyDo([&](llvm::orc::ResourceKey key) {
        registerWithDebugger(c->entry, c->bytes.get(), c->size);
        c->registered = true;
        std::lock_guard<std::mutex> lock(mu_);
        registered_[key].push_back(std::move(c));
    });
}

llvm::Error GdbJitRegistrationPlugin::notifyFailed(llvm::orc::MaterializationResponsibility &mr) {
    std::lock_guard<std::mutex> lock(mu_);
    pending_.erase(&mr);
    return llvm::Error::success();
}

llvm::Error GdbJitRegistrationPlugin::notifyRemovingResources(llvm::orc::JITDylib &,
                                                              llvm::orc::ResourceKey key) {
    std::vector<std::unique_ptr<Copy>> copies;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = registered_.find(key);
        if (it == registered_.end())
            return llvm::Error::success();
        copies = std::move(it->second);
        registered_.erase(it);
    }
    for (std::unique_ptr<Copy> &c : copies)
        if (c->registered)
            unregisterWithDebugger(c->entry);
    return llvm::Error::success();
}

void GdbJitRegistrationPlugin::notifyTransferringResources(llvm::orc::JITDylib &,
                                                           llvm::orc::ResourceKey dst,
                                                           llvm::orc::ResourceKey src) {
    if (dst == src)
        return;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = registered_.find(src);
    if (it == registered_.end())
        return;
    std::vector<std::unique_ptr<Copy>> &to = registered_[dst];
    for (std::unique_ptr<Copy> &c : it->second)
        to.push_back(std::move(c));
    registered_.erase(src);
}

} // namespace eco::run
