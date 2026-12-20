//===- EcoJIT.cpp - The JIT's object engine -------------------------------===//
//
// See EcoJIT.h. The memory manager's per-FDE registration and the Apple FDE
// shift fix come from the engine this one replaced, itself derived from
// MLIR's ExecutionEngine (mlir/lib/ExecutionEngine/ExecutionEngine.cpp,
// Apache License v2.0 with LLVM Exceptions).
//
//===----------------------------------------------------------------------===//

#include "EcoJIT.h"
#include "EcoJITLink.h"
#include "JitExternalNames.h"
#include "EcoTlsSymbols.h"

#include "allocator/StackMap.hpp"

#include "llvm/ExecutionEngine/RTDyldMemoryManager.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <cstring>

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"

#include "llvm/ADT/StringSet.h"
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h"
#include "llvm/IR/Module.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Error.h"
#include "llvm/TargetParser/Host.h"

using namespace llvm;
using namespace llvm::orc;

// The unwinder's entry points for adding and removing one FDE, declared at
// file scope so that they name the C functions and not members of a namespace.
#if !defined(_WIN32)
extern "C" void __register_frame(void *);
extern "C" void __deregister_frame(void *);
#endif

namespace {

#if !defined(_WIN32)
#if defined(__APPLE__)
// RuntimeDyldMachO::registerEHFrames moves every FDE's pc_begin by -DeltaForText (processFDE: the
// change in distance between __text and __eh_frame from object file to memory). That is right for
// objects whose __eh_frame pc_begin carries no relocation (x86-64 MachO), but on arm64 MachO the
// pc_begin is relocated to the final address first, so the move shifts every FDE's range off its
// function: libunwind then finds no unwind info for JIT code, the GC's stack walk stops at the
// first JIT frame, and no JIT stack root is ever updated. recordEhFrameDelta (NotifyLoaded, after
// placement and before registerEHFrames) recomputes the delta per __eh_frame load address, and
// registerEHFrames adds it back.

// Guards `g_ehFrameDelta`, which load notifications and EH-frame registration
// both touch.
std::mutex g_ehFrameDeltaMu;
// The delta to add back to each FDE's pc_begin, keyed by the load address of
// the `__eh_frame` section it applies to. An entry is removed when used.
std::unordered_map<uint64_t, int64_t> g_ehFrameDelta;

// Records, for the `__eh_frame` section of `Obj`, how far the distance from
// `__text` to `__eh_frame` changed between the object file and memory. Does
// nothing unless both sections exist and `__eh_frame` has a load address.
void recordEhFrameDelta(const llvm::object::ObjectFile &Obj,
                        const llvm::RuntimeDyld::LoadedObjectInfo &Info) {
    bool haveText = false, haveEH = false;
    int64_t textObj = 0, ehObj = 0, textLoad = 0, ehLoad = 0;
    for (const llvm::object::SectionRef &Sec : Obj.sections()) {
        auto Name = Sec.getName();
        if (!Name) {
            llvm::consumeError(Name.takeError());
            continue;
        }
        if (*Name == "__text") {
            textObj = static_cast<int64_t>(Sec.getAddress());
            textLoad = static_cast<int64_t>(Info.getSectionLoadAddress(Sec));
            haveText = true;
        } else if (*Name == "__eh_frame") {
            ehObj = static_cast<int64_t>(Sec.getAddress());
            ehLoad = static_cast<int64_t>(Info.getSectionLoadAddress(Sec));
            haveEH = true;
        }
    }
    if (!haveText || !haveEH || ehLoad == 0)
        return;
    std::lock_guard<std::mutex> Lock(g_ehFrameDeltaMu);
    g_ehFrameDelta[static_cast<uint64_t>(ehLoad)] = (textObj - ehObj) - (textLoad - ehLoad);
}

// Returns and forgets the delta recorded for the `__eh_frame` loaded at
// `ehLoad`, or 0 if none was recorded.
int64_t takeEhFrameDelta(uint64_t ehLoad) {
    std::lock_guard<std::mutex> Lock(g_ehFrameDeltaMu);
    auto It = g_ehFrameDelta.find(ehLoad);
    if (It == g_ehFrameDelta.end())
        return 0;
    const int64_t Delta = It->second;
    g_ehFrameDelta.erase(It);
    return Delta;
}

// Adds `Delta` to the 8-byte pc_begin field of every FDE in the `Size` bytes
// of `.eh_frame` at `Addr`. Stops at a zero length or an extended (64-bit)
// length.
void undoProcessFdeShift(uint8_t *Addr, size_t Size, int64_t Delta) {
    for (uint8_t *P = Addr; P + 8 <= Addr + Size;) {
        uint32_t Length;
        memcpy(&Length, P, 4);
        if (Length == 0 || Length == 0xffffffff)
            break;
        uint32_t CiePointer;
        memcpy(&CiePointer, P + 4, 4);
        if (CiePointer != 0 && P + 16 <= Addr + Size) {
            uint64_t PcBegin;
            memcpy(&PcBegin, P + 8, 8);
            PcBegin += static_cast<uint64_t>(Delta);
            memcpy(P + 8, &PcBegin, 8);
        }
        P += 4 + static_cast<size_t>(Length);
    }
}
#endif

#endif

// Registers each FDE of the `.eh_frame` section at [Addr, Addr + Size) with
// the unwinder (LLVM libunwind's `__register_frame` takes one FDE, so the
// section is walked, skipping CIEs), or deregisters them with `remove`.
// Nothing on Windows, where no `.eh_frame` registration is done (the known
// defect, U2).
void forEachFde(uint8_t *Addr, size_t Size, bool remove) {
#if defined(_WIN32)
    (void)Addr;
    (void)Size;
    (void)remove;
#else
    uint8_t *P = Addr;
    uint8_t *End = Addr + Size;
    while (P < End) {
        uint32_t length;
        memcpy(&length, P, 4);
        if (length == 0)
            break; // terminator
        size_t fullLen = 4 + length;
        if (length == 0xffffffff) {
            uint64_t extLen;
            memcpy(&extLen, P + 4, 8);
            fullLen = 4 + 8 + extLen;
        }
        uint32_t ciePointer;
        memcpy(&ciePointer, P + 4, 4);
        if (ciePointer != 0) {
            // The public libunwind keeps every JIT FDE, registered per unit, for C++ exceptions, check mode and
            // crash reports; the GC walk's private copy never sees them (HEAP_101).
            if (remove)
                __deregister_frame(P);
            else
                __register_frame(P);
        }
        P += fullLen;
    }
#endif
}

/**
 * The memory manager of one JIT object: its sections come from the code
 * slab, packed (code from the bottom, data from the top, CodeSlab.h), so the
 * code of many small units shares pages as in an executable. The code
 * section pages are writable from allocation until `finalizeMemory` seals
 * them read-execute. Each FDE of the object's `.eh_frame` is registered with
 * the unwinder (on Apple after undoing RuntimeDyld's FDE shift), and
 * `record` is told that unwind registration and finalisation ran (Design 9,
 * "The engine's own order").
 */
class EcoSectionMemoryManager : public llvm::RTDyldMemoryManager {
public:
    EcoSectionMemoryManager(eco::jit::CodeSlab &slab, eco::jit::ObjectRecord *record)
        : slab_(slab), record_(record) {}
    // A link that failed before `finalizeMemory` sealed its code (review
    // finding F1): its code pages may share a page with code published
    // before it, which `allocateCode` made writable, so every unsealed range
    // is filled with traps and made executable again. The bytes are never
    // handed out again.
    ~EcoSectionMemoryManager() override {
        deregisterEHFrames();
        for (auto [p, n] : code_) {
            std::memset(p, 0xcc, n);
            (void)slab_.sealCode(p, n);
        }
    }

    uint8_t *allocateCodeSection(uintptr_t Size, unsigned Alignment, unsigned,
                                 StringRef) override {
        uint8_t *p = slab_.allocateCode(Size, Alignment);
        if (p)
            code_.push_back({p, Size});
        return p;
    }
    uint8_t *allocateDataSection(uintptr_t Size, unsigned Alignment, unsigned, StringRef,
                                 bool) override {
        return slab_.allocateData(Size, Alignment);
    }

    bool finalizeMemory(std::string *ErrMsg) override {
        // Every range is sealed even after one fails, so no page of earlier
        // code stays writable (F1); the failed ones stay for the destructor.
        std::vector<std::pair<uint8_t *, uintptr_t>> unsealed;
        for (auto [p, n] : code_)
            if (!slab_.sealCode(p, n))
                unsealed.push_back({p, n});
        code_ = std::move(unsealed);
        if (!code_.empty()) {
            if (ErrMsg)
                *ErrMsg = "cannot make JIT code executable";
            return true;
        }
        if (record_)
            record_->finalised = true;
        return false;
    }

    void registerEHFrames(uint8_t *Addr, uint64_t LoadAddr, size_t Size) override {
        if (record_)
            record_->unwindRegistered = true;
        if (!Addr || Size == 0)
            return;
#if defined(__APPLE__)
        if (const int64_t Delta = takeEhFrameDelta(LoadAddr))
            undoProcessFdeShift(Addr, Size, Delta);
#else
        (void)LoadAddr;
#endif
        forEachFde(Addr, Size, /*remove=*/false);
        frames_.push_back({Addr, Size});
    }

    void deregisterEHFrames() override {
        for (auto [a, n] : frames_)
            forEachFde(a, n, /*remove=*/true);
        frames_.clear();
    }

private:
    eco::jit::CodeSlab &slab_;
    eco::jit::ObjectRecord *record_ = nullptr;
    std::vector<std::pair<uint8_t *, uintptr_t>> code_;     // not yet sealed
    std::vector<std::pair<uint8_t *, size_t>> frames_;      // registered .eh_frame sections
};

} // anonymous namespace

namespace eco {

// Returns an error carrying `message`, with no error code.
static Error makeStringError(const Twine &message) {
    return make_error<StringError>(message.str(), inconvertibleErrorCode());
}

EcoJIT::~EcoJIT() {
    // The sections borrow the objects' memory: take them out of the stack map
    // first, in one change (HEAP_100).
    {
        std::lock_guard<std::mutex> lock(sectionsMutex_);
        if (stackMap_ && !stackMapSections_.empty())
            stackMap_->removeSections(stackMapSections_.data(), stackMapSections_.size());
        stackMapSections_.clear();
    }
    // The interned names refer into the session's string pool, which must
    // hold no reference when it is destroyed with the JIT.
    tableNames_.clear();
    jit_.reset();
    slab_.reset();
}

void EcoJIT::setupTargetTripleAndDataLayout(Module *llvmModule,
                                            TargetMachine *tm) {
    llvmModule->setDataLayout(tm->createDataLayout());
    llvmModule->setTargetTriple(tm->getTargetTriple());
}

Error EcoJIT::initialize() {
    if (Error err = jit_->initialize(jit_->getMainJITDylib())) {
        std::string text = toString(std::move(err));
        appendSessionErrors(text);
        return makeStringError(text);
    }
    return Error::success();
}

Error EcoJIT::registerSymbols(
    function_ref<SymbolMap(MangleAndInterner)> symbolMap) {
    auto &mainJD = jit_->getMainJITDylib();
    MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
    SymbolMap map = symbolMap(mangle);
    for (const char *name : eco::kInlineTlsSymbols)
        if (hostTls_ && map.count(mangle(name)))
            return makeStringError(std::string("thread-local name in the JIT symbol table: ") +
                                   name);
    for (const auto &entry : map)
        tableNames_.insert(entry.first);
    {
        const char prefix = jit_->getDataLayout().getGlobalPrefix();
        std::lock_guard<std::mutex> lock(eagerNamesMutex_);
        for (const auto &entry : map) {
            llvm::StringRef n = *entry.first;
            if (prefix)
                n.consume_front(llvm::StringRef(&prefix, 1));
            eagerNames_.insert(n);
        }
        if (hostTls_) {
            eagerNames_.insert(eco::kTlsBumpStateName);
            eagerNames_.insert(eco::kTlsRootSpName);
        }
    }
    if (hostTls_) {   // CGEN_104: the two words as absolute symbols holding their TP offsets
        const std::pair<const char *, int64_t> words[] = {
            {eco::kTlsBumpStateName, hostTls_->bumpState},
            {eco::kTlsRootSpName, hostTls_->rootSp}};
        for (const auto &[name, offset] : words)
            map[mangle(name)] =
                ExecutorSymbolDef(ExecutorAddr(static_cast<uint64_t>(offset)),
                                  JITSymbolFlags::Exported | JITSymbolFlags::Absolute);
    }
    return mainJD.define(absoluteSymbols(std::move(map)));
}

std::string EcoJIT::missingTableNames(ArrayRef<std::string> names) const {
    MangleAndInterner mangle(jit_->getExecutionSession(), jit_->getDataLayout());
    std::string missing;
    for (const std::string &name : names)
        if (!tableNames_.contains(mangle(name)))
            missing += " " + name;
    return missing;
}

void EcoJIT::appendSessionErrors(std::string &text, size_t from) const {
    std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
    for (size_t i = from; i < sessionErrors_.size(); ++i)
        text += "; " + sessionErrors_[i];
}

size_t EcoJIT::sessionErrorCount() const {
    std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
    return sessionErrors_.size();
}

void EcoJIT::echoSessionErrors(std::string prefix, raw_ostream &os) {
    std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
    sessionErrorEchoPrefix_ = std::move(prefix);
    sessionErrorEcho_ = &os;
}

// externalDeclarationNames: EcoProgramItems.cpp (tiering 12: the tool and the program cache
// use it without the engine).

//===----------------------------------------------------------------------===//
// Linking (plans/eco-run-jit-05-lazy-engine.md, Design 9 and 11)
//===----------------------------------------------------------------------===//

namespace {

// Whether `name` is a stack map section's name (ELF, or Mach-O under
// RuntimeDyld). JITLink names Mach-O sections `<segment>,<section>`
// (`__LLVM_STACKMAPS,__llvm_stackmaps`, EcoJITLink.cpp): 11's step 6 (macOS on
// JITLink) must share one predicate with EcoJITLink.cpp (11 review L5).
bool isStackMapSection(StringRef name) {
    return name == ".llvm_stackmaps" || name == "__llvm_stackmaps";
}

// Whether RuntimeDyld loads `section`: an allocated section of an ELF object,
// every section of another format.
bool isLoadedSection(const object::SectionRef &section) {
    if (auto *elf = dyn_cast<object::ELFObjectFileBase>(section.getObject()))
        return (object::ELFSectionRef(section).getFlags() & ELF::SHF_ALLOC) != 0;
    return !section.isVirtual() || section.getSize() > 0;
}

// Returns an upper bound of the slab bytes linking `obj` takes (the packed
// sections of EcoSectionMemoryManager take at most this): per group (code,
// read-only, read-write) the loaded sections, each rounded up to its
// alignment plus that alignment, plus room for a stub (code) and a GOT entry
// (read-write) per relocation, plus common symbols, each group rounded up to
// whole pages plus one page.
uint64_t slabBound(const object::ObjectFile &obj) {
    const uint64_t page = sys::Process::getPageSizeEstimate();
    uint64_t code = 0, ro = 0, rw = 0, relocs = 0;
    for (const object::SectionRef &sec : obj.sections()) {
        relocs += (uint64_t)std::distance(sec.relocation_begin(), sec.relocation_end());
        if (!isLoadedSection(sec))
            continue;
        const uint64_t align = std::max<uint64_t>(sec.getAlignment().value(), 16);
        const uint64_t bytes = (sec.getSize() + align - 1) / align * align + align;
        bool writable = false;
        if (auto *elf = dyn_cast<object::ELFObjectFileBase>(&obj)) {
            (void)elf;
            writable = (object::ELFSectionRef(sec).getFlags() & ELF::SHF_WRITE) != 0;
        } else {
            writable = sec.isData() || sec.isBSS();
        }
        if (sec.isText())
            code += bytes;
        else if (writable || sec.isBSS())
            rw += bytes;
        else
            ro += bytes;
    }
    for (const object::SymbolRef &sym : obj.symbols()) {
        Expected<uint32_t> flags = sym.getFlags();
        if (!flags) {
            consumeError(flags.takeError());
            continue;
        }
        if (*flags & object::SymbolRef::SF_Common)
            rw += sym.getCommonSize() + 16;
    }
    code += 32 * relocs;
    rw += 16 * relocs;
    auto group = [&](uint64_t n) { return n ? (n + 64 + page - 1) / page * page + page : 0; };
    return group(code) + group(ro) + group(rw);
}

// Returns the name of a section of `obj` that holds initialisers the engine
// does not run (`.ctors`, `.preinit_array`, `__mod_init_func`, and the
// prioritised `.init_array.<n>`: the engine runs only `.init_array`), or
// empty. Under Mach-O the JITLink section names carry the segment
// (`__DATA,__mod_init_func`); 11's step 6 must match those (review L5).
std::string refusedInitSection(const object::ObjectFile &obj) {
    for (const object::SectionRef &sec : obj.sections()) {
        Expected<StringRef> name = sec.getName();
        if (!name) {
            consumeError(name.takeError());
            continue;
        }
        if (*name == ".ctors" || name->starts_with(".ctors.") || *name == ".preinit_array" ||
            name->starts_with(".preinit_array.") || name->starts_with(".init_array.") ||
            *name == "__mod_init_func")
            return name->str();
    }
    return "";
}

// Returns every global symbol `obj` defines, by name.
std::vector<std::string> definedGlobalNames(const object::ObjectFile &obj) {
    std::vector<std::string> names;
    for (const object::SymbolRef &sym : obj.symbols()) {
        Expected<uint32_t> flags = sym.getFlags();
        if (!flags) {
            consumeError(flags.takeError());
            continue;
        }
        if (!(*flags & object::SymbolRef::SF_Global) || (*flags & object::SymbolRef::SF_Undefined))
            continue;
        Expected<StringRef> name = sym.getName();
        if (!name) {
            consumeError(name.takeError());
            continue;
        }
        if (!name->empty())
            names.push_back(name->str());
    }
    return names;
}

} // namespace

Expected<std::unique_ptr<EcoJIT>> EcoJIT::create(const EcoJITOptions &options) {
    auto engine = std::unique_ptr<EcoJIT>(new EcoJIT());
    uint64_t bytes = options.codeSlabBytes;
    if (bytes == 0) {
        Expected<uint64_t> fromEnv = jit::codeSlabBytesFromEnvironment();
        if (!fromEnv)
            return fromEnv.takeError();
        bytes = *fromEnv;
    }
    Expected<std::unique_ptr<jit::CodeSlab>> slab = jit::CodeSlab::create(bytes);
    if (!slab)
        return slab.takeError();
    engine->slab_ = std::move(*slab);
    engine->stackMap_ = options.stackMap ? options.stackMap : &Elm::globalStackMap();
    engine->listeners_ = options.objectListeners;
    Expected<jit::JITLinkerKind> linker = jit::selectJITLinker(options.linker);
    if (!linker)
        return linker.takeError();
    engine->linker_ = *linker;
    if (options.hostTls && engine->linker_ != jit::JITLinkerKind::JITLink)
        return makeStringError("EcoJITOptions::hostTls needs the JITLink linker; this engine "
                               "uses RuntimeDyld");
    engine->hostTls_ = options.hostTls;
    if (options.hostTls) {
        // CGEN_104: the TLS rewrite runs after the caller's transform, first
        // in linkObject and linkDataObjects.
        engine->objectTransform_ =
            [user = options.objectTransform](std::unique_ptr<MemoryBuffer> object)
            -> Expected<std::unique_ptr<MemoryBuffer>> {
            if (user) {
                auto transformed = user(std::move(object));
                if (!transformed)
                    return transformed.takeError();
                if (!*transformed)
                    return makeStringError("the object transform returned no object");
                object = std::move(*transformed);
            }
            return jit::rewriteInlineTlsRelocations(std::move(object));
        };
    } else {
        // No host TLS offsets (RuntimeDyld, macOS, Windows, ECO_JIT_TLS=0, any
        // direct caller): an object with a thread-local reference is refused
        // before the linker sees it, never linked silently wrong (the 12
        // review's T2; RuntimeDyld accepts GOTTPOFF and binds it wrongly).
        engine->objectTransform_ =
            [user = options.objectTransform](std::unique_ptr<MemoryBuffer> object)
            -> Expected<std::unique_ptr<MemoryBuffer>> {
            if (user) {
                auto transformed = user(std::move(object));
                if (!transformed)
                    return transformed.takeError();
                if (!*transformed)
                    return makeStringError("the object transform returned no object");
                object = std::move(*transformed);
            }
            return jit::refuseInlineTlsRelocations(std::move(object));
        };
    }
    if (engine->linker_ != jit::JITLinkerKind::JITLink && !options.linkPlugins.empty())
        return makeStringError("EcoJITOptions::linkPlugins needs the JITLink linker; this engine "
                               "uses RuntimeDyld");
    if (Error err = engine->buildObjectEngine())
        return std::move(err);
    // Plugin factories run once, before any link (they may look symbols up).
    for (const jit::LinkPluginFactory &factory : options.linkPlugins) {
        auto plugin = factory(*engine->jit_, *engine->objectLayer_);
        if (!plugin)
            return plugin.takeError();
        engine->objectLayer_->addPlugin(std::move(*plugin));
    }
    return std::move(engine);
}

Error EcoJIT::buildObjectEngine() {
    auto tmBuilder = JITTargetMachineBuilder::detectHost();
    if (!tmBuilder)
        return tmBuilder.takeError();
    auto dataLayout = tmBuilder->getDefaultDataLayoutForTarget();
    if (!dataLayout)
        return dataLayout.takeError();

    EcoJIT *self = this;
    // JITLink: an ObjectLinkingLayer over the packed slab (EcoJITLink.h), eco's
    // record and unwind plugins, and the inactive platform (no stock EH-frame
    // plugin, which would register nothing with LLVM libunwind and twice with
    // ours, and no initialisers: the lazy engine runs `.init_array` itself).
    if (linker_ == jit::JITLinkerKind::JITLink) {
        linkRecord_ = std::make_unique<jit::LinkRecord>();
        auto jitLinkLayerCreator = [self](ExecutionSession &session, jitlink::JITLinkMemoryManager &)
            -> Expected<std::unique_ptr<ObjectLayer>> {
            auto layer = std::make_unique<ObjectLinkingLayer>(
                session, jit::makeSlabJITLinkMemoryManager(*self->slab_, jit::SlabLayout::Packed,
                                                           self->linkRecord_.get()));
            if (Error err = jit::addEcoLinkPlugins(session, *layer, *self->linkRecord_))
                return std::move(err);
            self->objectLayer_ = layer.get();
            return std::unique_ptr<ObjectLayer>(std::move(layer));
        };
        auto jit = LLJITBuilder()
                       .setJITTargetMachineBuilder(std::move(*tmBuilder))
                       .setDataLayout(*dataLayout)
                       .setObjectLinkingLayerCreator(jitLinkLayerCreator)
                       .setPlatformSetUp(setUpInactivePlatform)
                       // No process search (plans/eco-run-jit-03-symbol-table.md).
                       .setProcessSymbolsJITDylibSetup([](LLJIT &J) -> Expected<JITDylibSP> {
                           return &J.getExecutionSession().createBareJITDylib(
                               "<eco: no process symbols>");
                       })
                       .create();
        if (!jit)
            return jit.takeError();
        installSessionErrorReporter((*jit)->getExecutionSession());
        jit_ = std::move(*jit);
        return Error::success();
    }

    // RuntimeDyld: one EcoSectionMemoryManager per object over the packed slab.
    auto objectLinkingLayerCreator = [self](ExecutionSession &session,
                                            jitlink::JITLinkMemoryManager &) {
        auto layer = std::make_unique<RTDyldObjectLinkingLayer>(
            session, [self](const MemoryBuffer &) {
                return std::make_unique<EcoSectionMemoryManager>(*self->slab_,
                                                                 self->currentRecord_);
            });
        // Right after the object is loaded and before it is finalised: the
        // record's sections and the symbols' final addresses.
        layer->setNotifyLoaded([self](MaterializationResponsibility &,
                                      const object::ObjectFile &obj,
                                      const RuntimeDyld::LoadedObjectInfo &info) {
#if defined(__APPLE__)
            recordEhFrameDelta(obj, info);
#endif
            jit::ObjectRecord *record = self->currentRecord_;
            std::vector<jit::JitSymbol> *symbols = self->currentSymbols_;
            if (!record)
                return;
            DenseMap<uint64_t, uint64_t> loadOf;   // section index -> load address
            for (const object::SectionRef &sec : obj.sections()) {
                uint64_t load = info.getSectionLoadAddress(sec);
                if (!load)
                    continue;
                loadOf[sec.getIndex()] = load;
                Expected<StringRef> name = sec.getName();
                if (!name) {
                    consumeError(name.takeError());
                    continue;
                }
                record->sections.push_back({name->str(), load, sec.getSize(), sec.isText()});
            }
            if (!symbols)
                return;
            for (const object::SymbolRef &sym : obj.symbols()) {
                Expected<uint32_t> flags = sym.getFlags();
                Expected<StringRef> name = sym.getName();
                Expected<object::section_iterator> sec = sym.getSection();
                Expected<uint64_t> value = sym.getValue();
                if (!flags || !name || !sec || !value) {
                    if (!flags) consumeError(flags.takeError());
                    if (!name) consumeError(name.takeError());
                    if (!sec) consumeError(sec.takeError());
                    if (!value) consumeError(value.takeError());
                    continue;
                }
                if ((*flags & object::SymbolRef::SF_Undefined) || name->empty() ||
                    *sec == obj.section_end())
                    continue;
                auto it = loadOf.find((*sec)->getIndex());
                if (it == loadOf.end())
                    continue;
                Expected<object::SymbolRef::Type> type = sym.getType();
                bool code = type && *type == object::SymbolRef::ST_Function;
                if (!type)
                    consumeError(type.takeError());
                uint64_t size = 0;
                if (auto *elf = dyn_cast<object::ELFObjectFileBase>(&obj)) {
                    (void)elf;
                    size = object::ELFSymbolRef(sym).getSize();
                }
                symbols->push_back({name->str(),
                                    it->second + (*value - (*sec)->getAddress()), size, code});
            }
        });
        return layer;
    };

    auto jit = LLJITBuilder()
                   .setJITTargetMachineBuilder(std::move(*tmBuilder))
                   .setDataLayout(*dataLayout)
                   .setObjectLinkingLayerCreator(objectLinkingLayerCreator)
                   // No process search (plans/eco-run-jit-03-symbol-table.md).
                   .setProcessSymbolsJITDylibSetup([](LLJIT &J) -> Expected<JITDylibSP> {
                       return &J.getExecutionSession().createBareJITDylib(
                           "<eco: no process symbols>");
                   })
                   .create();
    if (!jit)
        return jit.takeError();
    installSessionErrorReporter((*jit)->getExecutionSession());
    jit_ = std::move(*jit);
    return Error::success();
}

void EcoJIT::installSessionErrorReporter(ExecutionSession &session) {
    EcoJIT *self = this;
    session.setErrorReporter([self](Error err) {
        std::string msg = "JIT session error: " + toString(std::move(err));
        std::lock_guard<std::mutex> lock(self->sessionErrorsMutex_);
        if (self->sessionErrorEcho_) {
            *self->sessionErrorEcho_ << self->sessionErrorEchoPrefix_ << msg << "\n";
            self->sessionErrorEcho_->flush();
        }
        self->sessionErrors_.push_back(std::move(msg));
    });
}

Error EcoJIT::defineAbsolute(ArrayRef<std::pair<std::string, uint64_t>> symbols, bool callable) {
    auto &mainJD = jit_->getMainJITDylib();
    MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
    JITSymbolFlags flags = JITSymbolFlags::Exported;
    if (callable)
        flags |= JITSymbolFlags::Callable;
    SymbolMap map;
    map.reserve(symbols.size());
    for (const auto &[name, address] : symbols)
        map[mangle(name)] = ExecutorSymbolDef(ExecutorAddr(address), flags);
    {
        std::lock_guard<std::mutex> lock(eagerNamesMutex_);
        for (const auto &entry : symbols)
            eagerNames_.insert(entry.first);
    }
    return mainJD.define(absoluteSymbols(std::move(map)));
}

namespace {

// EcoJIT::addAbsoluteGenerator's generator (tiering 12, B2).
class AbsoluteGenerator final : public DefinitionGenerator {
public:
    AbsoluteGenerator(EcoJIT::AbsoluteSymbolSource source, char prefix)
        : source_(std::move(source)), prefix_(prefix) {}

    Error tryToGenerate(LookupState &, LookupKind, JITDylib &jd, JITDylibLookupFlags,
                        const SymbolLookupSet &lookupSet) override {
        SymbolMap map;
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[name, lookupFlags] : lookupSet) {
            (void)lookupFlags;
            StringRef n = *name;
            if (prefix_ && !n.consume_front(StringRef(&prefix_, 1)))
                continue;
            uint64_t address = 0;
            bool callable = false;
            if (!source_(n, address, callable))
                continue;
            // Defined by an earlier call: a lookup that filtered its candidates before that call
            // defined them (Core.cpp, OL_applyQueryPhase1) finds it defined once this returns.
            if (!generated_.insert(n).second)
                continue;
            JITSymbolFlags flags = JITSymbolFlags::Exported;
            if (callable)
                flags |= JITSymbolFlags::Callable;
            map[name] = ExecutorSymbolDef(ExecutorAddr(address), flags);
        }
        if (map.empty())
            return Error::success();
        return jd.define(absoluteSymbols(std::move(map)));
    }

private:
    EcoJIT::AbsoluteSymbolSource source_;
    char prefix_;
    std::mutex mutex_;
    StringSet<> generated_;   // unmangled; plain strings, so no pool reference outlives the session
};

} // namespace

void EcoJIT::addAbsoluteGenerator(AbsoluteSymbolSource source) {
    jit_->getMainJITDylib().addGenerator(std::make_unique<AbsoluteGenerator>(
        std::move(source), jit_->getDataLayout().getGlobalPrefix()));
}

char EcoJIT::globalPrefix() const { return jit_->getDataLayout().getGlobalPrefix(); }

std::string EcoJIT::firstEagerlyDefined(
    function_ref<void(function_ref<bool(StringRef)>)> names) const {
    std::string found;
    std::lock_guard<std::mutex> lock(eagerNamesMutex_);
    names([&](StringRef name) {
        if (!eagerNames_.contains(name))
            return false;
        const char prefix = globalPrefix();
        found = (prefix ? std::string(1, prefix) : std::string()) + name.str();
        return true;
    });
    return found;
}

Expected<uint64_t> EcoJIT::slabNeed(const MemoryBuffer &object,
                                    jit::LinkPlacement placement) const {
    auto parsed = object::ObjectFile::createObjectFile(object.getMemBufferRef());
    if (!parsed)
        return makeStringError(object.getBufferIdentifier().str() + ": not an object file: " +
                               toString(parsed.takeError()));
    return slabBound(**parsed) + (placement == jit::LinkPlacement::FreshPages
                                      ? (uint64_t)sys::Process::getPageSizeEstimate()
                                      : 0);
}

Expected<jit::JitObject> EcoJIT::linkObject(std::unique_ptr<MemoryBuffer> object,
                                            ArrayRef<std::string> anchors,
                                            jit::LinkPlacement placement) {
    if (!slab_)
        return makeStringError("linkObject needs an object-mode engine");
    // The object transform, before anything else sees the object.
    Expected<std::unique_ptr<MemoryBuffer>> transformed = transformObject(std::move(object));
    if (!transformed)
        return transformed.takeError();
    object = std::move(*transformed);
    const std::string objectName = object->getBufferIdentifier().str();
    auto parsed = object::ObjectFile::createObjectFile(object->getMemBufferRef());
    if (!parsed)
        return makeStringError(objectName + ": not an object file: " +
                               toString(parsed.takeError()));
    // Initialisers the engine does not run: refused before the slab's link
    // window opens (11 review L1: a return between prepareLink and endLink
    // would leave published code on the shared page non-executable).
    if (std::string refused = refusedInitSection(**parsed); !refused.empty())
        return makeStringError(objectName + ": the JIT does not run initialisers in " + refused);
    const bool fresh = placement == jit::LinkPlacement::FreshPages;
    // A link made while JIT code runs carries no initialiser at all: nothing
    // could run it in order (HEAP_105; CGEN_107 keeps them out of tier-1
    // objects, and this is the second line).
    if (fresh)
        for (const object::SectionRef &sec : (*parsed)->sections()) {
            Expected<StringRef> name = sec.getName();
            if (!name) {
                consumeError(name.takeError());
                continue;
            }
            if (*name == ".init_array" || *name == "__mod_init_func")
                return makeStringError(objectName +
                                       ": a link on fresh pages runs no initialisers, and the "
                                       "object has a " + name->str() + " section (HEAP_105)");
        }
    // 1. The slab: RuntimeDyld aborts on a full one, so it never sees one.
    // Under FreshPages the code end may first skip the rest of its page.
    const uint64_t need = slabBound(**parsed);
    const uint64_t skip = fresh ? (uint64_t)sys::Process::getPageSizeEstimate() : 0;
    if (need + skip > slab_->freeBytes())
        return makeStringError(slab_->exhaustedMessage(need + skip));
    // Commit the pages the object can take now (review finding F3): making
    // pages writable can fail (strict overcommit, the map count), and
    // RuntimeDyld would turn a failed allocation into a fatal error.
    if (std::string error = slab_->prepareLink(need, placement); !error.empty()) {
        (void)slab_->endLink();
        return makeStringError(objectName + ": " + error);
    }
    // From here on every return closes the window (`endLink`): pages holding
    // code are executable again when linkObject returns, also after a failed
    // object's memory manager filled and sealed its own code (F1).
    std::vector<std::string> lookupNames(anchors.begin(), anchors.end());
    if (lookupNames.empty())
        lookupNames = definedGlobalNames(**parsed);
    jit::JitObject result;
    result.name = objectName;
    if (lookupNames.empty()) {
        if (!slab_->endLink())
            return makeStringError(objectName + ": cannot make JIT code executable");
        return result;   // defines nothing: nothing to link
    }
    parsed->reset();

    // 2. Link under its own tracker, so a failure leaves no definition.
    const size_t mark = sessionErrorCount();
    auto &mainJD = jit_->getMainJITDylib();
    ResourceTrackerSP tracker = mainJD.createResourceTracker();
    jit::ObjectRecord record;
    std::vector<jit::JitSymbol> symbols;
    const bool jitLink = linker_ == jit::JITLinkerKind::JITLink;
    if (jitLink)
        linkRecord_->begin(objectName);
    else {
        currentRecord_ = &record;
        currentSymbols_ = &symbols;
    }
    // Process-wide counters: a registration by another engine during this
    // link would count as this object's (11 review L6; to be recorded per
    // link before a second engine links concurrently, 11's step 6).
    const jit::EHFrameCounts ehBefore = jit::ehFrameRegistrationCounts();
    auto failed = [&](std::string text) -> Error {
        currentRecord_ = nullptr;
        currentSymbols_ = nullptr;
        appendSessionErrors(text, mark);
        if (Error e = tracker->remove())
            text += "; removing the failed object: " + toString(std::move(e));
        if (!slab_->endLink())
            text += "; cannot make JIT code executable again";
        return makeStringError(text);
    };
    if (Error err = jit_->addObjectFile(tracker, std::move(object)))
        return failed(objectName + ": " + toString(std::move(err)));
    MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
    SymbolLookupSet lookupSet;
    for (const std::string &n : lookupNames)
        lookupSet.add(mangle(n));
    auto found = jit_->getExecutionSession().lookup(
        JITDylibSearchOrder{{&mainJD, JITDylibLookupFlags::MatchAllSymbols}}, std::move(lookupSet),
        LookupKind::Static, SymbolState::Ready);
    if (!found)
        return failed(objectName + ": " + toString(found.takeError()));
    currentRecord_ = nullptr;
    currentSymbols_ = nullptr;
    if (jitLink) {
        // One object per link: exactly one graph, finalised (CGEN_105).
        if (Error err = linkRecord_->checkComplete(1))
            return failed(objectName + ": " + toString(std::move(err)));
        jit::LinkRecord::Graph &g = linkRecord_->graphs()[0];
        record = std::move(g.record);
        symbols = std::move(g.symbols);
        const jit::EHFrameCounts ehAfter = jit::ehFrameRegistrationCounts();
        record.unwindRegistered =
            ehAfter.section + ehAfter.perFDE > ehBefore.section + ehBefore.perFDE;
    }
    if (!record.finalised)
        return failed(objectName + ": the linker did not finalise the object's memory");
    if (!slab_->endLink())
        return failed(objectName + ": cannot make JIT code executable");
    bool hasUnwind = false;
    for (const jit::ObjectRecord::Section &sec : record.sections)
        // Mach-O under JITLink: `__TEXT,__eh_frame` (11 review L5, step 6).
        hasUnwind |= sec.name == ".eh_frame" || sec.name == "__eh_frame";
    if (hasUnwind && !record.unwindRegistered)
        return failed(objectName + ": the linker did not register the object's unwind data");

    return publishLinked(objectName, record, std::move(symbols), failed);
}

Expected<std::unique_ptr<MemoryBuffer>>
EcoJIT::transformObject(std::unique_ptr<MemoryBuffer> object) {
    if (!objectTransform_)
        return std::move(object);
    const std::string given = object->getBufferIdentifier().str();
    Expected<std::unique_ptr<MemoryBuffer>> transformed = objectTransform_(std::move(object));
    if (!transformed)
        return makeStringError(given + ": " + toString(transformed.takeError()));
    if (!*transformed)
        return makeStringError(given + ": the object transform returned no object");
    return std::move(*transformed);
}

Expected<jit::JitObject> EcoJIT::publishLinked(const std::string &objectName,
                                               const jit::ObjectRecord &record,
                                               std::vector<jit::JitSymbol> symbols,
                                               function_ref<Error(std::string)> failed) {
    jit::JitObject result;
    result.name = objectName;
    // 3. The stack map section, borrowed from the object's loaded bytes.
    for (const jit::ObjectRecord::Section &sec : record.sections) {
        if (!isStackMapSection(sec.name) || sec.size == 0)
            continue;
        std::string error;
        Elm::StackMap::SectionId id = stackMap_->addSection(
            reinterpret_cast<const uint8_t *>(sec.address), sec.size,
            Elm::StackMap::Ownership::Borrow, 0, &error);
        if (id == 0)
            return failed(objectName + ": its stack map section was refused: " + error);
        std::lock_guard<std::mutex> lock(sectionsMutex_);
        stackMapSections_.push_back(id);
    }

    // 4. The listeners.
    for (const jit::ObjectRecord::Section &sec : record.sections) {
        auto range = std::make_pair(sec.address, sec.address + sec.size);
        if (sec.code)
            result.code.push_back(range);
        else
            result.data.push_back(range);
        // ELF only; Mach-O's `__DATA,__mod_init_func` is step 6's (11 review L5).
        if (sec.name == ".init_array")
            result.initArray = range;
    }
    result.symbols = std::move(symbols);
    for (jit::JitObjectListener *l : listeners_)
        l->objectLinked(result);
    return result;
}

Expected<std::vector<jit::JitObject>>
EcoJIT::linkDataObjects(std::vector<std::unique_ptr<MemoryBuffer>> objects) {
    if (!slab_)
        return makeStringError("linkDataObjects needs an object-mode engine");
    if (linker_ != jit::JITLinkerKind::JITLink)
        return makeStringError("linkDataObjects needs the JITLink linker; this engine uses "
                               "RuntimeDyld");
    uint64_t need = 0;
    std::vector<std::string> names, lookupNames;
    std::vector<std::unique_ptr<MemoryBuffer>> toLink;
    for (std::unique_ptr<MemoryBuffer> &object : objects) {
        Expected<std::unique_ptr<MemoryBuffer>> transformed = transformObject(std::move(object));
        if (!transformed)
            return transformed.takeError();
        object = std::move(*transformed);
        const std::string name = object->getBufferIdentifier().str();
        auto parsed = object::ObjectFile::createObjectFile(object->getMemBufferRef());
        if (!parsed)
            return makeStringError(name + ": not an object file: " + toString(parsed.takeError()));
        // Graphs in flight together must not share pages of packed code.
        for (const object::SectionRef &sec : (*parsed)->sections())
            if (sec.isText() && sec.getSize() > 0)
                return makeStringError(name + ": a data object holds code");
        if (std::string refused = refusedInitSection(**parsed); !refused.empty())
            return makeStringError(name + ": the JIT does not run initialisers in " + refused);
        std::vector<std::string> defined = definedGlobalNames(**parsed);
        // An object that defines no global is not linked at all, as in
        // linkObject: no lookup would materialise it (11 review L9).
        if (defined.empty())
            continue;
        need += slabBound(**parsed);
        lookupNames.insert(lookupNames.end(), defined.begin(), defined.end());
        names.push_back(name);
        parsed->reset();
        toLink.push_back(std::move(object));
    }
    if (toLink.empty())
        return std::vector<jit::JitObject>();
    if (need > slab_->freeBytes())
        return makeStringError(slab_->exhaustedMessage(need));
    if (std::string error = slab_->prepareLink(need); !error.empty()) {
        (void)slab_->endLink();
        return makeStringError("the data objects: " + error);
    }
    const size_t mark = sessionErrorCount();
    auto &mainJD = jit_->getMainJITDylib();
    ResourceTrackerSP tracker = mainJD.createResourceTracker();
    linkRecord_->begin("<data objects>");
    auto failed = [&](std::string text) -> Error {
        appendSessionErrors(text, mark);
        if (Error e = tracker->remove())
            text += "; removing the failed objects: " + toString(std::move(e));
        if (!slab_->endLink())
            text += "; cannot make JIT code executable again";
        return makeStringError(text);
    };
    for (std::unique_ptr<MemoryBuffer> &object : toLink)
        if (Error err = jit_->addObjectFile(tracker, std::move(object)))
            return failed("the data objects: " + toString(std::move(err)));
    MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
    SymbolLookupSet lookupSet;
    for (const std::string &n : lookupNames)
        lookupSet.add(mangle(n));
    auto found = jit_->getExecutionSession().lookup(
        JITDylibSearchOrder{{&mainJD, JITDylibLookupFlags::MatchAllSymbols}},
        std::move(lookupSet), LookupKind::Static, SymbolState::Ready);
    if (!found)
        return failed("the data objects: " + toString(found.takeError()));
    // Every object's graph, in input order (11 review L7: ORC materialises
    // them in its own order, and callers pair the results with the inputs).
    std::vector<jit::LinkRecord::Graph *> graphs;
    for (const std::string &name : names) {
        jit::LinkRecord::Graph *match = nullptr;
        for (jit::LinkRecord::Graph &g : linkRecord_->graphs())
            if (g.name == name)
                match = &g;
        if (match)
            graphs.push_back(match);
    }
    if (Error err = linkRecord_->checkComplete((unsigned)graphs.size()))
        return failed("the data objects: " + toString(std::move(err)));
    if (graphs.size() != names.size())
        return failed("the data objects: " + std::to_string(names.size() - graphs.size()) +
                      " of them were not linked");
    // Data objects carry no stack map section: publishing one and failing a
    // later one would leave its section and events behind (11 review L8).
    for (const jit::LinkRecord::Graph *g : graphs)
        for (const jit::ObjectRecord::Section &sec : g->record.sections)
            if (isStackMapSection(sec.name) && sec.size > 0)
                return failed(g->name + ": a data object holds a stack map section");
    if (!slab_->endLink())
        return failed("the data objects: cannot make JIT code executable");
    std::vector<jit::JitObject> out;
    for (jit::LinkRecord::Graph *g : graphs) {
        auto object = publishLinked(g->name, g->record, std::move(g->symbols), failed);
        if (!object)
            return object.takeError();
        out.push_back(std::move(*object));
    }
    return out;
}

void EcoJIT::announceObject(const jit::JitObject &object) {
    for (jit::JitObjectListener *l : listeners_)
        l->objectLinked(object);
}

Expected<std::vector<uint64_t>> EcoJIT::lookupAll(ArrayRef<std::string> names) {
    auto &mainJD = jit_->getMainJITDylib();
    MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
    SymbolLookupSet lookupSet;
    std::vector<SymbolStringPtr> keys;
    keys.reserve(names.size());
    for (const std::string &n : names) {
        keys.push_back(mangle(n));
        lookupSet.add(keys.back(), SymbolLookupFlags::RequiredSymbol);
    }
    const size_t mark = sessionErrorCount();
    auto found = jit_->getExecutionSession().lookup(
        JITDylibSearchOrder{{&mainJD, JITDylibLookupFlags::MatchAllSymbols}}, std::move(lookupSet),
        LookupKind::Static, SymbolState::Ready);
    if (!found) {
        std::string text = toString(found.takeError());
        appendSessionErrors(text, mark);
        return makeStringError(text);
    }
    std::vector<uint64_t> out;
    out.reserve(keys.size());
    for (const SymbolStringPtr &k : keys)
        out.push_back((*found)[k].getAddress().getValue());
    return out;
}

Error EcoJIT::expectExternalNames(ArrayRef<std::string> names) {
    std::string missing = missingTableNames(names);
    if (!missing.empty())
        return makeStringError("Symbols not found in the JIT symbol table: [" + missing + " ]");
    return Error::success();
}

Error EcoJIT::checkUnitSymbols(ArrayRef<std::string> names) {
    return expectExternalNames(names);
}

std::pair<uint64_t, uint64_t> EcoJIT::codeSlabRange() const {
    return slab_ ? slab_->range() : std::pair<uint64_t, uint64_t>{0, 0};
}

unsigned EcoJIT::stackMapSectionCount() const {
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    return (unsigned)stackMapSections_.size();
}

} // namespace eco
