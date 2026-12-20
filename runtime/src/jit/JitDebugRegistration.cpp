//===- JitDebugRegistration.cpp - gdb names for JIT code (JITLink) --------===//
//
// plans/eco-run-jit-15-tooling-and-release.md, D5. Each linked ELF object is
// copied to the heap when JITLink starts on it; once its sections have final
// addresses, the copy's section headers get them (`sh_addr`); once it is
// emitted, the copy is linked into the GDB JIT descriptor. Under the lazy
// engine that happens per unit as it links, on the compile thread that links
// it, before any slot points into the unit (M33f), so gdb knows a function
// before it can run; tier-1 objects the same way on the tier thread that links
// them, while the program runs. Nothing else in eco-run registers objects, so one mutex
// guards the descriptor.
//
//===----------------------------------------------------------------------===//

#include "JitDebugRegistration.h"

#include <elf.h>

#include <cstring>
#include <string>
#include <unordered_map>

#include "llvm/ExecutionEngine/JITLink/JITLink.h"
#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderGDB.h"   // jit_descriptor, jit_code_entry

// The GDB JIT interface (LLVM's JITLoaderGDB.cpp, linked into eco-run): gdb
// sets a breakpoint in the function and reads the descriptor by name, so the
// release strip keeps both symbols (SYS_012).
extern "C" {
extern jit_descriptor __jit_debug_descriptor;
void __jit_debug_register_code();
}

namespace eco::run {
namespace {

// Guards `__jit_debug_descriptor` and the call that tells the debugger.
std::mutex gDescriptorMu;

/**
 * The section headers of a validated ELF64 little-endian object in memory.
 */
struct ElfView {
    Elf64_Shdr *headers = nullptr;
    size_t count = 0;
    const char *names = nullptr;   // the section name string table
    size_t namesSize = 0;
};

// Returns the section headers of `bytes` when it is an ELF64 little-endian
// object whose headers and name table lie inside it; false otherwise.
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
    // Extended numbering: the real count and name table index are in header 0.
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

// The name of `header` in `view`, or empty when it is out of range.
llvm::StringRef sectionName(const ElfView &view, const Elf64_Shdr &header) {
    if (header.sh_name >= view.namesSize)
        return {};
    const char *start = view.names + header.sh_name;
    const size_t max = view.namesSize - header.sh_name;
    const size_t len = strnlen(start, max);
    return len == max ? llvm::StringRef() : llvm::StringRef(start, len);
}

} // namespace

/**
 * One object's heap copy and its descriptor entry.
 */
struct GdbJitRegistrationPlugin::Copy {
    std::unique_ptr<char[]> bytes;
    size_t size = 0;
    jit_code_entry entry{};
    bool registered = false;
};

namespace {

// Links `entry` (for `size` bytes at `bytes`) at the head of the descriptor's list and tells
// the debugger.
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

// Unlinks `entry` from the descriptor's list and tells the debugger.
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
    // The debugger must never read a freed copy.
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
        return;   // not registered, not an error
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
    // After allocation every section has its final address. A section name
    // that occurs twice in the object keeps sh_addr 0: with function sections
    // every function has a section of its own, so only data can be affected.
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
