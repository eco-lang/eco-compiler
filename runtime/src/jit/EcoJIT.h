//===- EcoJIT.h - The JIT's object engine ---------------------------------===//
//
// A compiled part of a program reaches the JIT as an object file in memory. Before its code can run, a linker must
// give the object an address and resolve its references. Two more things are needed that an executable file would
// otherwise supply. The garbage collector finds the heap pointers in a running function's frame by looking the return
// address up in a *stack map*, a table that LLVM writes into the object. And an unwinder, which goes from a
// function's frame to its caller's for an exception or a crash report, needs the object's *unwind data*. This
// component links objects into the running process and supplies both.
//
// `EcoJIT` is the engine that does it. It is built on LLVM's `LLJIT` and links with one of two LLVM linkers, JITLink
// or RuntimeDyld (`jit::selectJITLinker` in EcoJITLink.h chooses). A few facts explain the rest:
//
// - All memory for linked objects comes from one code slab (CodeSlab.h). The engine checks that an object fits before
//   the linker sees it, because RuntimeDyld ends the process if it cannot get memory.
// - One link runs at a time, and the caller must see to that. Each link handles one object, except that
//   `linkDataObjects` links several objects without code together. A link that fails is undone, so the same object
//   can be linked again, but the slab memory it took stays used.
// - A link can take away, for a while, the right to execute code that was linked before. `jit::LinkPlacement` says
//   when other code may run during a link.
// - The engine does not search the process for symbols. The caller defines the names that the program needs and no
//   linked object defines, with `registerSymbols`, `defineAbsolute` or `addAbsoluteGenerator`. Under RuntimeDyld LLVM
//   itself also defines a few names, such as `atexit`. Names passed to the engine are written without the target's
//   global prefix, the character that some object formats put before every name.
// - How unwind data is registered depends on the linker and the system. EcoJITLink.h describes it for JITLink. Under
//   RuntimeDyld each FDE, the record that describes one function, is registered by itself. On Windows nothing is
//   registered, so a stack walk cannot leave a frame of JIT code there.
//
// Where the collector walks the stack with the public libunwind, it needs that registration too. On Linux x86-64 it
// normally does not (allocator/StackUnwind.hpp).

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

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

namespace jit {
class LinkRecord;

/// A function that makes one JITLink plugin for a new engine. `EcoJIT::create` calls it once, on the calling thread,
/// before any link and before the caller can have defined a symbol. An error makes `create` fail.
///
/// The two arguments live as long as the engine, which also shares ownership of the plugin. The plugin's passes run
/// in the middle of a link, so they must not look symbols up in the engine.
using LinkPluginFactory =
    std::function<llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>>(
        llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)>;

/// A function that rewrites an object before the engine links it. It is called on the thread that links, once for
/// each object. An error or a null result makes the link fail.
///
/// The type is that of `llvm::orc::ObjectTransformLayer::TransformFunction`.
using ObjectTransform = std::function<llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>(
    std::unique_ptr<llvm::MemoryBuffer>)>;
} // namespace jit

//===----------------------------------------------------------------------===//
// EcoJIT Options
//===----------------------------------------------------------------------===//

/// The settings that `EcoJIT::create` builds an engine with.
struct EcoJITOptions {
    /// The size of the code slab in bytes. 0 means the size that `jit::codeSlabBytesFromEnvironment()` returns.
    uint64_t codeSlabBytes = 0;
    /// The stack map that receives the stack map section of each linked object. It is not owned and must outlive the
    /// engine. Null means `Elm::globalStackMap()`.
    Elm::StackMap *stackMap = nullptr;
    /// The listeners to tell of each object that is linked or announced, in this order. They are not owned. None may
    /// be null, and each must outlive the last such call.
    std::vector<jit::JitObjectListener *> objectListeners;
    /// Applied first to each object that is given to be linked. If it is empty, the caller has no rewrite to make.
    /// The engine's own treatment of thread-local references, which `hostTls` decides, follows in either case.
    jit::ObjectTransform objectTransform;
    /// The linker to use. If it is empty, `jit::selectJITLinker` chooses.
    std::optional<jit::JITLinkerKind> linker;
    /// Makers of plugins for the JITLink layer, which come after the engine's own. `create` fails if there are any
    /// and the linker is RuntimeDyld.
    std::vector<jit::LinkPluginFactory> linkPlugins;
    /// The offsets from the thread pointer of the runtime's two thread-local variables that compiled code may access
    /// without a call. `create` fails if they are given and the linker is RuntimeDyld.
    ///
    /// With them, each object goes through `jit::rewriteInlineTlsRelocations` after `objectTransform`, and
    /// `registerSymbols` defines the names of the two variables. The offsets must be right for the thread that runs
    /// the code, which the engine does not check.
    ///
    /// Without them, each object goes through `jit::refuseInlineTlsRelocations` instead. An x86-64 ELF object with a
    /// thread-local reference then fails to link, where RuntimeDyld could bind the reference wrongly without an
    /// error.
    std::optional<jit::HostTlsOffsets> hostTls;
};

//===----------------------------------------------------------------------===//
// EcoJIT
//===----------------------------------------------------------------------===//

/// A linker for objects in memory, which also gives the stack maps and unwind data of their code to the collector and
/// the unwinder.
///
/// `create` makes one. It owns the code slab and everything linked into it. An engine can be neither copied nor
/// moved.
///
/// Linked code and data stay valid until the engine is destroyed. Destroying it takes the stack map sections it added
/// out of the stack map, then removes the objects and their unwind data, and then frees the slab. By then no frame of
/// the code may be on any stack, and the code must not be entered again. The destroying thread must hold no
/// `Elm::StackMapLookup` that is not empty, as `Elm::StackMap::removeSections` requires.
///
/// The engine has no lock around a link: at most one call of `linkObject` or `linkDataObjects` may run at a time.
class EcoJIT {
public:
    /// Builds an engine for the host with the settings `options`. No symbol is defined in it yet.
    ///
    /// Returns an error if the slab size is not valid or the slab cannot be reserved, if the linker cannot be used
    /// here or does not support what `options` asks for, if LLVM cannot build its part, or if a plugin factory fails.
    static llvm::Expected<std::unique_ptr<EcoJIT>> create(const EcoJITOptions &options);

    ~EcoJIT();

    /// Defines each name of `symbols` as a symbol with the address beside it. Later links and lookups find it.
    /// `callable` says whether the symbols are marked as code. Returns an error if a name is already defined.
    llvm::Error defineAbsolute(llvm::ArrayRef<std::pair<std::string, uint64_t>> symbols,
                               bool callable = true);

    /// A function that knows the addresses of symbols which are defined only when they are first needed.
    ///
    /// It gets a name without the target's global prefix. If it knows the name, it sets `address`, and `callable` to
    /// whether the symbol is code, and returns true. If it returns false, what it set is ignored and this source does
    /// not define the symbol. If nothing else defines it either, the link or lookup normally fails.
    ///
    /// It is called in the middle of a link or lookup, on whichever thread makes that, but never twice at the same
    /// time. It must not call the engine or take a lock that a caller of the engine may hold. The first address it
    /// gives for a name is the one that counts, so it must not give different ones. It may refuse a name now and know
    /// it later.
    using AbsoluteSymbolSource =
        std::function<bool(llvm::StringRef name, uint64_t &address, bool &callable)>;

    /// Makes `source` answer for names that nothing defines yet. A name it knows is defined when a link or lookup
    /// first needs it. A name that was already defined when the link or lookup began keeps its definition: `source` is
    /// not asked, and no error reports the clash. `firstEagerlyDefined` can look beforehand for names that
    /// `registerSymbols` or `defineAbsolute` was given.
    ///
    /// More than one source may be added, and they are asked in that order. A source must be added before the first
    /// link that needs it. The engine keeps `source`, so what it refers to must stay valid until the last link or
    /// lookup.
    void addAbsoluteGenerator(AbsoluteSymbolSource source);

    /// Returns the character that the target puts before each global name in an object, or 0 if there is none.
    char globalPrefix() const;

    /// Returns the first name that `names` reports and that `registerSymbols` or `defineAbsolute` was given, with the
    /// target's global prefix, or an empty string if there is none.
    ///
    /// `names` is called once with a visitor, which it calls for one name after another, without the prefix. The
    /// visitor returns true at a match, and `names` should then stop, because a later match would replace the result.
    /// The visitor is valid only during the call. `names` must not call this function, `registerSymbols` or
    /// `defineAbsolute`, because a lock is held.
    ///
    /// The two names that `EcoJITOptions::hostTls` adds count as given to `registerSymbols`. Names defined by linked
    /// objects or by an `AbsoluteSymbolSource` do not count.
    std::string firstEagerlyDefined(
        llvm::function_ref<void(llvm::function_ref<bool(llvm::StringRef)>)> names) const;

    /// Links one object into the code slab. Later links and lookups then find its global symbols. The work is done on
    /// the calling thread, and is complete when the function returns.
    ///
    /// `anchors` names symbols that the object defines, each once. Looking them up is what makes the linker load the
    /// object, all of it. If `anchors` is empty, every global symbol of the object is looked up. If there is none
    /// either, the object is not linked: the result holds only its name, and no listener is told.
    ///
    /// Returns the object's final address ranges and symbols, after its stack map section has been added to the stack
    /// map and the listeners have been told. `JitObject::initArray` gives its `.init_array` section, whose functions
    /// this does not call.
    ///
    /// Before anything is linked, the object is refused with an error if:
    ///
    /// - a transform of `EcoJITOptions` fails or refuses it, or the result is not an object file;
    /// - it has a section of initialisers that the result would not report: `.ctors` or `.preinit_array`, with or
    ///   without a priority suffix, `.init_array` with one, such as `.init_array.5`, or `__mod_init_func`;
    /// - it has an `.init_array` section and `placement` is `FreshPages`;
    /// - it needs more of the slab than is free (`slabNeed`), and then the text is the slab's `exhaustedMessage`;
    /// - the slab's pages cannot be made writable.
    ///
    /// It also fails if LLVM refuses the object because a name it defines is already defined, if a reference cannot be
    /// resolved, if code pages cannot be made executable, if the linker reports success without having finished the
    /// object's memory or registered its unwind data, or if the stack map refuses the section. The error text
    /// includes what LLVM reported during the link. A failed link is undone, so the object's symbols are not defined;
    /// if undoing fails too, the text says so.
    ///
    /// With `Packed`, no thread may execute code of the slab during the call. With `FreshPages`, code linked earlier
    /// may run meanwhile, and its thread may walk its stack.
    llvm::Expected<jit::JitObject>
    linkObject(std::unique_ptr<llvm::MemoryBuffer> object, llvm::ArrayRef<std::string> anchors,
               jit::LinkPlacement placement = jit::LinkPlacement::Packed);

    /// Returns how many bytes of the slab must be free for `linkObject` to accept `object` with `placement`. It is an
    /// estimate, made to be at least what the link takes. `object` is measured as given, without the transforms of
    /// `EcoJITOptions`. Returns an error if it is not an object file.
    llvm::Expected<uint64_t> slabNeed(const llvm::MemoryBuffer &object,
                                      jit::LinkPlacement placement) const;

    /// Links objects that hold data and no code, and that may refer to each other's symbols, in one link. It needs
    /// JITLink and returns an error under RuntimeDyld.
    ///
    /// Returns one description for each object, in the order given, but leaves out the objects that define no global
    /// symbol, which are not linked. So the result can be shorter than `objects`, or empty. The listeners are told of
    /// each linked object in the same order, after all of them are linked.
    ///
    /// The objects must have different buffer names, because the results are matched to them by name. Objects are
    /// refused for the reasons `linkObject` gives, and also if one has code or a stack map section. If one object is
    /// refused or fails, none of them stays linked. No thread may execute code of the slab during the call.
    llvm::Expected<std::vector<jit::JitObject>>
    linkDataObjects(std::vector<std::unique_ptr<llvm::MemoryBuffer>> objects);

    /// Tells the listeners about `object`, which the engine did not link, such as code that the caller wrote into the
    /// slab itself. Nothing else happens: its symbols are not defined and no stack map or unwind data is registered.
    void announceObject(const jit::JitObject &object);

    /// Returns the addresses of the symbols `names`, in order. The names must all be different. Hidden symbols are
    /// found too. The value of a symbol that `EcoJITOptions::hostTls` adds is an offset and not an address.
    ///
    /// Returns an error if any of them cannot be found. It includes what LLVM reported during the call.
    llvm::Expected<std::vector<uint64_t>> lookupAll(llvm::ArrayRef<std::string> names);

    /// Defines the symbols of the map that `symbolMap` returns, and adds their names to the table that
    /// `expectExternalNames` checks against. `symbolMap` is called once, before this returns, with a function that adds
    /// the target's global prefix to a name and interns it. The keys of the map must be made with that function.
    ///
    /// With `EcoJITOptions::hostTls` it also defines the names of the two thread-local variables, each with the
    /// variable's offset from the thread pointer as its value. The map must not hold them then.
    ///
    /// Returns an error if it does, or if a name is already defined. This function must not run at the same time as
    /// `expectExternalNames` or `checkUnitSymbols`, which read the table without a lock.
    llvm::Error registerSymbols(
        llvm::function_ref<llvm::orc::SymbolMap(llvm::orc::MangleAndInterner)> symbolMap);

    /// Returns an error that lists each of `names` that is not in the table `registerSymbols` adds to, or success if
    /// there is none. Names defined in any other way count as missing. It may run on another thread during a link.
    llvm::Error expectExternalNames(llvm::ArrayRef<std::string> names);
    /// Does the same as `expectExternalNames`. It is meant for the names that one unit uses from outside the program.
    llvm::Error checkUnitSymbols(llvm::ArrayRef<std::string> names);

    /// Asks LLVM's `LLJIT` to run the initialisers of the engine's symbol library. Under JITLink the `LLJIT` is set
    /// up without the support that would find any. It does not call the functions that `JitObject::initArray` gives.
    /// Returns an error if `LLJIT` reports one.
    llvm::Error initialize();

    /// From now on writes each error that LLVM reports for this engine to `os` too, as it happens, on a line of the
    /// form `<prefix>JIT session error: <message>`. `os` must outlive the engine. It is written to on the thread that
    /// met the error. A second call replaces `prefix` and `os`.
    void echoSessionErrors(std::string prefix, llvm::raw_ostream &os = llvm::errs());

    /// Returns the linker that this engine links with.
    jit::JITLinkerKind linker() const { return linker_; }
    /// Returns the offsets that `EcoJITOptions::hostTls` gave, or an empty value if there were none. The reference is
    /// valid as long as the engine.
    const std::optional<jit::HostTlsOffsets> &hostTls() const { return hostTls_; }
    /// Returns the JITLink layer, or null under RuntimeDyld. The engine owns it.
    llvm::orc::ObjectLinkingLayer *objectLinkingLayer() { return objectLayer_; }
    /// Returns the `LLJIT` that the engine is built on. The reference is valid as long as the engine.
    llvm::orc::LLJIT &lljit() { return *jit_; }

    /// Returns the code slab. The reference is valid as long as the engine.
    jit::CodeSlab &codeSlab() { return *slab_; }
    /// Returns the first address of the code slab and the address just past its end.
    std::pair<uint64_t, uint64_t> codeSlabRange() const;
    /// Returns how many stack map sections this engine has added to the stack map.
    unsigned stackMapSectionCount() const;
    /// Returns the stack map that receives the objects' sections. The engine does not own it.
    Elm::StackMap &stackMap() { return *stackMap_; }

    /// Gives `llvmModule` the data layout and target triple of `tm`. Neither pointer may be null.
    static void setupTargetTripleAndDataLayout(llvm::Module *llvmModule, llvm::TargetMachine *tm);

    /// Appends to `text` each error that LLVM has reported for this engine, except the first `from`, with "; " before
    /// each.
    void appendSessionErrors(std::string &text, size_t from = 0) const;
    /// Returns how many errors LLVM has reported for this engine so far. Passing the number to `appendSessionErrors`
    /// later gives the errors reported in between, on any thread.
    size_t sessionErrorCount() const;

private:
    /// Creates an engine without a slab or an `LLJIT`, for `create` to fill in.
    EcoJIT() = default;

    /// Creates `jit_`, which links with `linker_` into `slab_`. Both must be set. Returns an error if LLVM cannot
    /// make it.
    llvm::Error buildObjectEngine();
    /// Finishes the link of an object: adds its stack map section to the stack map and then tells the listeners.
    ///
    /// `record` and `symbols` say what the linker made of it. If the stack map refuses the section, no listener is
    /// told, and the result is what `failed` returns for a text that says so. `failed` must undo the link.
    llvm::Expected<jit::JitObject>
    publishLinked(const std::string &objectName, const jit::ObjectRecord &record,
                  std::vector<jit::JitSymbol> symbols,
                  llvm::function_ref<llvm::Error(std::string)> failed);
    /// Makes `session` add the errors it reports to `sessionErrors_`, and write them where `echoSessionErrors` asked.
    void installSessionErrorReporter(llvm::orc::ExecutionSession &session);
    /// Returns `object` as `objectTransform_` rewrites it. An error names the object.
    llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
    transformObject(std::unique_ptr<llvm::MemoryBuffer> object);
    /// Returns those of `names` that are not in `tableNames_`, in the order given and each with a space before it.
    std::string missingTableNames(llvm::ArrayRef<std::string> names) const;

    std::unique_ptr<jit::CodeSlab> slab_;
    jit::ObjectTransform objectTransform_;
    std::optional<jit::HostTlsOffsets> hostTls_;
    jit::JITLinkerKind linker_ = jit::JITLinkerKind::RuntimeDyld;
    /// Under JITLink, the record of the link in progress, or of the last one; else null. The parts of `jit_` that
    /// JITLink calls write to it, so it is declared before `jit_` and destroyed after it.
    std::unique_ptr<jit::LinkRecord> linkRecord_;
    /// The JITLink layer, which `jit_` owns. Null under RuntimeDyld.
    llvm::orc::ObjectLinkingLayer *objectLayer_ = nullptr;
    std::unique_ptr<llvm::orc::LLJIT> jit_;
    /// The stack map that the sections go to. Not owned; it must outlive the engine. Null only until `create` sets
    /// it.
    Elm::StackMap *stackMap_ = nullptr;
    /// Told of each object, in this order. Not owned; none is null.
    std::vector<jit::JitObjectListener *> listeners_;

    // The ids of the stack map sections added, in order. The mutex guards the list and is mutable so that
    // `stackMapSectionCount` can lock it.
    mutable std::mutex sectionsMutex_;
    std::vector<uint64_t> stackMapSections_;
    // Under RuntimeDyld, where the link in progress writes what became of its object. They point to local variables
    // of `linkObject`, and are null outside a link and under JITLink.
    jit::ObjectRecord *currentRecord_ = nullptr;
    std::vector<jit::JitSymbol> *currentSymbols_ = nullptr;

    // Every error that `jit_` has reported, as "JIT session error: <message>", in order. The mutex guards this and
    // the two members after it, because errors are reported on whichever thread meets them. It is mutable so that
    // `const` functions can lock it.
    mutable std::mutex sessionErrorsMutex_;
    std::vector<std::string> sessionErrors_;
    /// The stream that `echoSessionErrors` was given, not owned, or null before that call.
    llvm::raw_ostream *sessionErrorEcho_ = nullptr;
    std::string sessionErrorEchoPrefix_;
    /// The names that `registerSymbols` was given, with the target's prefix. They refer to the string pool of `jit_`,
    /// so they must be cleared before it is destroyed.
    llvm::DenseSet<llvm::orc::SymbolStringPtr> tableNames_;
    // The names that `registerSymbols` and `defineAbsolute` were given, without the target's prefix. Plain strings,
    // so that looking a name up does not intern it. The mutex guards them and is mutable so that
    // `firstEagerlyDefined` can lock it.
    mutable std::mutex eagerNamesMutex_;
    llvm::StringSet<> eagerNames_;
};

/// Returns the names of the functions and global variables that `module`, a module in MLIR's LLVM dialect, needs from
/// outside, sorted and each once.
///
/// These are its `llvm.func` operations without a body and its `llvm.mlir.global` operations without an initialiser
/// that some operation of the module refers to. If MLIR cannot tell which symbols are used, every such declaration
/// counts as used. Four kinds are left out:
///
/// - LLVM intrinsics, whose names start with `llvm.`;
/// - markers, whose names start with `__eco_`, because the back end replaces calls to them with code;
/// - `extern_weak` declarations, which are allowed to have no definition;
/// - thread-local variables, because one address cannot stand for each thread's copy.
///
/// `module` must not be null, and must not change during the call. With `parallel`, the search for uses is shared
/// among the threads of the module's MLIR context. The result is the same.
///
/// `scan`, which may be null, is the scan of the module. With it no function is looked into, so other threads may read
/// functions' bodies in meanwhile.
std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel = false,
                                                  const symscan::ProgramScan *scan = nullptr);

} // namespace eco

#endif // ECO_JIT_H
