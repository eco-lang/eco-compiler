//===- EcoJIT.h - The JIT's object engine ---------------------------------===//
//
// The collector finds the roots held by a running function by unwinding the
// machine stack and looking each return address up in a stack map, a table
// LLVM emits for each safepoint call site. Code linked in-process has no
// executable file to read those tables and its unwind information from, so
// this component links objects in memory and supplies both from the loaded
// code (plans/eco-run-jit-05-lazy-engine.md, Design 9 and 11).
//
// `EcoJIT` is an in-memory linker and loader for objects the AOT backend
// lowers (the lazy engine's units, EcoLazyEngine.h). It wraps an ORC `LLJIT`
// that links with JITLink (the default on Linux) or RuntimeDyld
// (ECO_JIT_LINKER=rtdyld|jitlink, `selectJITLinker` in EcoJITLink.h;
// plans/eco-run-jit-11-jitlink.md, CGEN_105), one object per link, the
// caller holding the link lock, inside one code slab. It adds:
//
// - One code slab (`CodeSlab`, M19) from which every object's memory comes,
//   packed under both linkers (RuntimeDyld through `EcoSectionMemoryManager`,
//   JITLink through `makeSlabJITLinkMemoryManager`), so 32-bit pc-relative
//   references between objects always reach. Its free space is checked
//   before an object reaches the linker (RuntimeDyld aborts on a full slab
//   instead of reporting it).
// - Serialised links with a record of their own: `linkObject` links one
//   object under its own ORC resource tracker (removed on any failure, so the
//   object can be linked again), records its sections and whether unwind
//   registration and finalisation ran, adds its stack map section to the
//   stack map (`Elm::StackMap::addSection`, borrowed, HEAP_100) and tells
//   the object listeners. It never relies on ORC's listener timing.
//   A link normally runs while no thread executes JIT code (before main, or
//   with the mutator parked, HEAP_102), because it re-opens the page that
//   holds the packed code end. A link with `LinkPlacement::FreshPages`
//   starts its code on a page of its own instead and so may run while the
//   mutator executes and walks its stack (a tier-up's link, HEAP_105); it
//   refuses an object with initialisers, which nothing could run then.
// - Unwind registration. Under JITLink (Linux) each object's `.eh_frame` is
//   registered with LLVM libunwind by an allocation action
//   (`__unw_add_dynamic_eh_frame_section`, EcoJITLink.h). Under RuntimeDyld
//   on POSIX hosts it is registered one FDE (frame description entry) at a
//   time with `__register_frame`, skipping CIEs; on Apple hosts a shift
//   RuntimeDyld applies to each FDE's start address is undone first. On
//   Windows nothing is registered (a known defect: a GC walk sees only the
//   innermost JIT frame).
//
// - An optional object transform (`EcoJITOptions::objectTransform`), applied
//   to every object before anything else of its link, for a rewrite a
//   linker needs before it can read the object
//   (plans/eco-run-jit-11-jitlink.md, Design 6). With
//   `EcoJITOptions::hostTls` the TLS rewrite of
//   plans/eco-run-jit-12-tls-fast-paths.md (CGEN_104) runs after it.
//
// The engine never searches the process for symbols: a name the objects do
// not define resolves only if `registerSymbols` (the JIT symbol table,
// plans/eco-run-jit-03-symbol-table.md) or `defineAbsolute` (the stub block)
// defined it. A missing name is reported by name: `expectExternalNames` and
// `checkUnitSymbols` check names against the table, and every link error
// carries the errors ORC reported for the session.

#ifndef ECO_JIT_H
#define ECO_JIT_H

#include "CodeSlab.h"
#include "EcoJITTypes.h"
#include "EcoJitTls.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mlir {
class Operation;
}

namespace llvm {
class Module;
class TargetMachine;
} // namespace llvm

namespace Elm {
class StackMap;
}

namespace eco {

namespace jit {
class LinkRecord;

// Makes a JITLink plugin once, at engine creation, before any link (JITLink
// only). A factory may look symbols up; the plugin's passes must not.
using LinkPluginFactory =
    std::function<llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>>(
        llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)>;

// Rewrites one object before `EcoJIT::linkObject` links it; an error fails
// that link. The same type as llvm::orc::ObjectTransformLayer::TransformFunction
// (plans/eco-run-jit-11-jitlink.md, Design 6).
using ObjectTransform = std::function<llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>(
    std::unique_ptr<llvm::MemoryBuffer>)>;
} // namespace jit

//===----------------------------------------------------------------------===//
// EcoJIT Options
//===----------------------------------------------------------------------===//

/**
 * The settings `EcoJIT::create` builds an engine with.
 */
struct EcoJITOptions {
    // The size of the code slab every object is linked into; 0 means
    // `jit::codeSlabBytesFromEnvironment()` (ECO_RUN_CODE_SLAB_MB).
    uint64_t codeSlabBytes = 0;
    // The stack map each linked object's stack map section is added to
    // (`Elm::globalStackMap()` when null).
    Elm::StackMap *stackMap = nullptr;
    // Told about every object linked or announced (M28).
    std::vector<jit::JitObjectListener *> objectListeners;
    // Applied by `linkObject` to every object first; null: objects are
    // linked as given.
    jit::ObjectTransform objectTransform;
    // The linker; empty: `jit::selectJITLinker`'s choice (ECO_JIT_LINKER, then
    // the platform default).
    std::optional<jit::JITLinkerKind> linker;
    // Plugins added to the JITLink layer after eco's own; `create` fails if
    // any is given under RuntimeDyld.
    std::vector<jit::LinkPluginFactory> linkPlugins;
    // Thread-pointer offsets of the host's TLS words, for objects lowered
    // with inline TLS (CGEN_104). Set only by eco::jit::loadProgram from
    // eco::jit::decideHostTls, and by tests. Needs the JITLink linker; create()
    // fails otherwise. With it, every object `linkObject` and
    // `linkDataObjects` take goes through `jit::rewriteInlineTlsRelocations`
    // after `objectTransform`, and `registerSymbols` defines the two names as
    // absolute symbols holding the offsets. Without it every such object goes
    // through `jit::refuseInlineTlsRelocations` instead: a thread-local
    // reference is an error, never a silent mis-link.
    std::optional<jit::HostTlsOffsets> hostTls;
};

//===----------------------------------------------------------------------===//
// EcoJIT
//===----------------------------------------------------------------------===//

/**
 * An in-memory linker for objects, with the stack maps and unwind
 * information the collector needs to walk their frames.
 *
 * The only way to make one is `create`. Every object it links stays callable
 * until the engine is destroyed. An `EcoJIT` can be neither copied nor moved.
 */
class EcoJIT {
public:
    // Builds an engine that links objects into one code slab of
    // `options.codeSlabBytes` with the linker `options.linker` selects, for
    // the host. Symbols the
    // objects do not define resolve only against `registerSymbols` and
    // `defineAbsolute`; the process is never searched. Returns an error if the
    // slab cannot be reserved or the engine cannot be built.
    static llvm::Expected<std::unique_ptr<EcoJIT>> create(const EcoJITOptions &options);

    // Takes every stack map section it added out of the stack map (one
    // `removeSections` call), then destroys the linker (and every object with
    // it, which deregisters their unwind data), then frees the slab.
    ~EcoJIT();

    // Defines `symbols` (name, address) as absolute symbols in the engine's
    // library, flagged exported, and callable when `callable`. Each name is
    // mangled with the target's global prefix, as lookups are. Returns an
    // error if a name is already defined.
    llvm::Error defineAbsolute(llvm::ArrayRef<std::pair<std::string, uint64_t>> symbols,
                               bool callable = true);

    // Where a lazily defined absolute symbol is (tiering 12, B2): given an
    // unmangled name, returns true with its address, and whether it is
    // callable, for a name it knows; false leaves the name alone (a missing
    // symbol then fails the link as before). Must give the same answer for a
    // name every time, read only what is fixed before the first link, and
    // take no engine lock: ORC may call it on any thread that links or looks up.
    using AbsoluteSymbolSource =
        std::function<bool(llvm::StringRef name, uint64_t &address, bool &callable)>;

    // Adds to the engine's library a definition generator that defines, on
    // first request, the absolute symbols `source` knows, each exactly once
    // (ORC serialises one generator's calls, but a lookup that filtered its
    // names before another call defined them can still hand one over again:
    // such names are skipped). Call once, before anything links.
    void addAbsoluteGenerator(AbsoluteSymbolSource source);

    // The target's global prefix ('_' on Darwin, 0 on ELF and COFF x86-64).
    char globalPrefix() const;

    // Calls `names` with a visitor; the visitor returns true, and stops the
    // walk, at the first unmangled name that the library defines eagerly (the
    // symbol table, the inline-TLS words, every `defineAbsolute` name). Returns
    // that name with the target's global prefix, or an empty string. The
    // check a generator's names need, since a generated name never collides
    // (B2); interns nothing.
    std::string firstEagerlyDefined(
        llvm::function_ref<void(llvm::function_ref<bool(llvm::StringRef)>)> names) const;

    // Links one object into the code slab and makes its symbols resolvable.
    // Applies `EcoJITOptions::objectTransform` first (its error fails the
    // link before anything is allocated). Then: (1) refuses an object the
    // slab may not hold (`exhaustedMessage`, before the linker sees it) or
    // that has a `.ctors`, `.preinit_array` or `__mod_init_func` section;
    // (2) adds it under its own resource tracker and looks up `anchors` (or,
    // when empty, every global symbol it defines), on the calling thread,
    // which loads, relocates, finalises it and registers its unwind data
    // (under JITLink the link must materialise exactly one graph);
    // (3) adds its stack map section to the stack map (borrowed); (4) tells
    // the object listeners. On any failure the tracker is removed, so the
    // object's symbols are no longer defined and the same object can be linked
    // again; the error text includes the session errors raised by this link.
    // The caller serialises links (one at a time). Returns the object's final
    // ranges and symbols; an object that defines no global symbol is not
    // linked at all.
    //
    // `placement` is where the object's code starts (CodeSlab.h). A `Packed`
    // link may change the protection of a page that holds published code, so
    // the caller guarantees that no thread executes JIT code during it. A
    // `FreshPages` link changes the protection only of pages that hold
    // nothing reachable, so it may run while JIT code runs and while the
    // mutator walks its stack (HEAP_105); it also refuses an object with an
    // `.init_array` section, whose initialisers nothing could run in order
    // then, and needs one page more of the slab (`slabNeed`).
    llvm::Expected<jit::JitObject>
    linkObject(std::unique_ptr<llvm::MemoryBuffer> object, llvm::ArrayRef<std::string> anchors,
               jit::LinkPlacement placement = jit::LinkPlacement::Packed);

    // Returns an upper bound of the slab bytes `linkObject(object, ...,
    // placement)` takes: the bound of the object's sections, plus under
    // `FreshPages` the page the code end may skip. `linkObject` refuses an
    // object whose bound exceeds the slab's free bytes. Returns an error if
    // `object` is not an object file. The object transform is not applied.
    llvm::Expected<uint64_t> slabNeed(const llvm::MemoryBuffer &object,
                                      jit::LinkPlacement placement) const;

    // Links the data unit's slices (objects that define data and no code, and
    // refer to each other's globals) with one lookup of every global they
    // define: one link of several graphs, JITLink only (step 0's
    // configuration B, plans/eco-run-jit-11-jitlink.md). Otherwise as
    // `linkObject`: transform, capacity check, one tracker removed on any
    // failure, then the listeners, once per object, in order.
    llvm::Expected<std::vector<jit::JitObject>>
    linkDataObjects(std::vector<std::unique_ptr<llvm::MemoryBuffer>> objects);

    // Tells the object listeners about a region the engine wrote itself (the
    // stub block), as `linkObject` does for a linked object.
    void announceObject(const jit::JitObject &object);

    // Returns the addresses of `names`, in order (mangled lookups over every
    // symbol of the engine's library, hidden ones included). Returns an error
    // naming what cannot be found.
    llvm::Expected<std::vector<uint64_t>> lookupAll(llvm::ArrayRef<std::string> names);

    // Defines, in the engine's library, the absolute symbols that `symbolMap`
    // returns when called with the engine's name mangler, and remembers them
    // as the symbol table the checks below use. `symbolMap` is called once,
    // before this returns. With `EcoJITOptions::hostTls` it also defines
    // `eco_tl_bump_state` and `eco_tl_root_sp` as absolute symbols whose
    // values are their thread-pointer offsets (CGEN_104); `symbolMap` must
    // not hold them. Returns an error if a name is already defined.
    llvm::Error registerSymbols(
        llvm::function_ref<llvm::orc::SymbolMap(llvm::orc::MangleAndInterner)> symbolMap);

    // The up-front missing-symbol check (plans/eco-run-jit-03-symbol-table.md):
    // returns `Symbols not found in the JIT symbol table: [ a b ]` naming
    // every name of `names` that `registerSymbols` did not define.
    llvm::Error expectExternalNames(llvm::ArrayRef<std::string> names);
    // The per-unit check: the same test for the names one unit's final LLVM
    // module uses from outside the program.
    llvm::Error checkUnitSymbols(llvm::ArrayRef<std::string> names);

    // Runs the initializers of the engine's main library. Objects the lazy
    // engine links have none that ORC runs (it runs `.init_array` itself);
    // kept for hosts that define symbols through other means. Returns an
    // error naming what failed to resolve.
    llvm::Error initialize();

    // From now on, also writes each error ORC reports for this engine to `os`,
    // at once, as `<prefix>JIT session error: <message>`. For debugging only:
    // the lazy engine reports its failures itself. `os` must outlive the
    // engine.
    void echoSessionErrors(std::string prefix, llvm::raw_ostream &os = llvm::errs());

    // Returns the linker this engine links with.
    jit::JITLinkerKind linker() const { return linker_; }
    // The host's TLS offsets the engine links inline-TLS objects with
    // (EcoJITOptions::hostTls), or empty.
    const std::optional<jit::HostTlsOffsets> &hostTls() const { return hostTls_; }
    // Returns the JITLink object layer, or null under RuntimeDyld.
    llvm::orc::ObjectLinkingLayer *objectLinkingLayer() { return objectLayer_; }
    // Returns the ORC JIT the engine wraps.
    llvm::orc::LLJIT &lljit() { return *jit_; }

    // Returns the code slab.
    jit::CodeSlab &codeSlab() { return *slab_; }
    // Returns [start, end) of the code slab.
    std::pair<uint64_t, uint64_t> codeSlabRange() const;
    // Returns how many stack map sections this engine has added.
    unsigned stackMapSectionCount() const;
    // Returns the stack map the objects' sections are added to.
    Elm::StackMap &stackMap() { return *stackMap_; }

    // Sets the data layout and target triple of `llvmModule` to those of
    // `tm`. Neither may be null.
    static void setupTargetTripleAndDataLayout(llvm::Module *llvmModule, llvm::TargetMachine *tm);

    // Appends "; <message>" for each recorded session error, from the
    // `from`-th on, to `text`.
    void appendSessionErrors(std::string &text, size_t from = 0) const;
    // Returns how many session errors are recorded; a mark for
    // `appendSessionErrors`.
    size_t sessionErrorCount() const;

private:
    EcoJIT() = default;

    // Builds the LLJIT over the slab, with the linker `linker_`.
    llvm::Error buildObjectEngine();
    // Linking steps 3-4 of an object that linked: its stack map section added
    // (borrowed), then the listeners told. `failed` undoes the link and
    // returns the error.
    llvm::Expected<jit::JitObject>
    publishLinked(const std::string &objectName, const jit::ObjectRecord &record,
                  std::vector<jit::JitSymbol> symbols,
                  llvm::function_ref<llvm::Error(std::string)> failed);
    // Makes ORC's session errors go to `sessionErrors_` (and the echo).
    void installSessionErrorReporter(llvm::orc::ExecutionSession &session);
    // `objectTransform_` on `object`, if set.
    llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
    transformObject(std::unique_ptr<llvm::MemoryBuffer> object);
    // Returns " a b" for each of `names` that `tableNames_` does not define,
    // in the order given; empty when all are defined.
    std::string missingTableNames(llvm::ArrayRef<std::string> names) const;

    std::unique_ptr<jit::CodeSlab> slab_;
    jit::ObjectTransform objectTransform_;
    // The host's TLS offsets (EcoJITOptions::hostTls), if inline TLS is on.
    std::optional<jit::HostTlsOffsets> hostTls_;
    jit::JITLinkerKind linker_ = jit::JITLinkerKind::RuntimeDyld;
    // JITLink: the record of the link in progress (outlives jit_) and the layer.
    std::unique_ptr<jit::LinkRecord> linkRecord_;
    llvm::orc::ObjectLinkingLayer *objectLayer_ = nullptr;
    std::unique_ptr<llvm::orc::LLJIT> jit_;
    Elm::StackMap *stackMap_ = nullptr;
    std::vector<jit::JitObjectListener *> listeners_;

    // The stack map sections added, in order (Elm::StackMap::SectionId).
    mutable std::mutex sectionsMutex_;
    std::vector<uint64_t> stackMapSections_;
    // The record of the object being linked (one link at a time): set by
    // linkObject, filled by the memory manager and the load notification.
    jit::ObjectRecord *currentRecord_ = nullptr;
    std::vector<jit::JitSymbol> *currentSymbols_ = nullptr;

    // Every error ORC reported for this engine's session, as
    // "JIT session error: <message>", in order; kept for the engine's
    // lifetime. Appended by the session's error reporter, which may run on any
    // thread that links, so guarded by `sessionErrorsMutex_`.
    mutable std::mutex sessionErrorsMutex_;
    std::vector<std::string> sessionErrors_;
    // Where `echoSessionErrors` writes, and its prefix; null until it is
    // called. Guarded by `sessionErrorsMutex_`.
    llvm::raw_ostream *sessionErrorEcho_ = nullptr;
    std::string sessionErrorEchoPrefix_;
    // The mangled names `registerSymbols` defined (the whole table), for the
    // checks. They point into the session's string pool, so `~EcoJIT` clears
    // them before it destroys `jit_`.
    llvm::DenseSet<llvm::orc::SymbolStringPtr> tableNames_;
    // Every unmangled name defined eagerly in the library (`registerSymbols`
    // and `defineAbsolute`), as plain strings for `firstEagerlyDefined`.
    // Guarded by `eagerNamesMutex_`.
    mutable std::mutex eagerNamesMutex_;
    llvm::StringSet<> eagerNames_;
};

// The names the LLVM-dialect module `module` uses but does not define: each
// llvm.func without a body and each llvm.mlir.global without an initializer
// that an operation of the module references, except LLVM intrinsics
// ("llvm." names), the backend's markers ("__eco_" names, expanded before code
// generation), extern_weak declarations and thread-local globals (sub-plan
// 12). Sorted, each name once. The JIT symbol table must define every one:
// the lazy engine checks them before `main` with `expectExternalNames`,
// although it lowers most code later (plans/eco-run-jit-03-symbol-table.md).
// With `parallel` (tiering 12, coordinator ruling R-B39) the symbol uses of the
// top-level operations are collected on the module context's thread pool, idle
// before main, in parts that are merged; the result is the same list.
std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel = false);

} // namespace eco

#endif // ECO_JIT_H
