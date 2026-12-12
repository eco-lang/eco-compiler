//===- JvmSymbols.h - Symbol map of the JVM lowering ------------------------===//
//
// Module pass 1 of the lowering (plans/jvm-backend-05-lowering.md, D7): every
// func.func of the module gets one entry saying where it lives on the JVM
// (class, method name, descriptor) before any body is lowered, and calls
// resolve only through this map, so every signature has one derivation.
//
//   * Kernel declarations (is_kernel) bind mechanically through one table
//     (kernelBindingRules, E1): Elm_Kernel_<Module>_<name> ->
//     eco/kernel/elm/<Module>.<name>, Eco_Kernel_<Module>_<name> ->
//     eco/kernel/eco/<Module>.<name>, Eco_System_registerManager_<Home> ->
//     eco/kernel/eco/Managers.registerManager_<Home>; a name that is a Java
//     reserved word gets `_` appended (MVar.new_); descriptor from the
//     declaration's MLIR function type (KERN_006).
//   * Defined functions are partitioned in module order into classes
//     <pkg>P0, P1, ... of bounded estimated constant-pool use and method count.
//   * A function whose parameters take more than 255 JVM slots is "wide": its
//     descriptor is (Object[]) -> R, every argument boxed (D4 heap form).
//   * An eco.caf_memo thunk memoises its value in a private static field
//     beside it (CGEN_068).
//   * Any other eco.global (hand-written fixtures) is a public static Object
//     field of the class <pkg>G, null at start as natively every global is 0
//     (EcoToLLVMGlobals.cpp); an `initializer` is ignored, as natively.
//   * A closure target (named by eco.papCreate / eco.papCreateGroup) gets a
//     generic entry `<method>~entry` of type (Object[]) -> Object (D5); for a
//     kernel target the entry lives in the class <pkg>K. As natively
//     (eco_intern_closure0, HEAP_033), a closure with no captures, no
//     self-captures and an arity of at most 20 is one shared object per
//     target, made on first use by `<entry>~clo()`: closure identity is
//     observable through eco.value.eq's identity fast path.
//
// Method names are the MLIR symbols with `~` and the characters JVMS 4.2.2
// forbids (. ; [ / < >) escaped as `~XX` (two upper-case hex digits), which is
// injective. Names the lowering adds use `~` followed by lower-case letters,
// which no escaped symbol contains.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMSYMBOLS_H
#define ECO_JVM_JVMSYMBOLS_H

#include "JvmTypes.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/BuiltinOps.h"

#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace eco::jvm {

/**
 * Where one MLIR function lives on the JVM.
 */
struct FuncSym {
    std::string name;               // MLIR symbol.
    bool kernel = false;            // An is_kernel declaration, bound by kernelBindingRules.
    std::string owner;              // Internal name of the class holding the method.
    std::string method;             // JVM method name.
    std::string desc;               // JVM method descriptor.
    std::vector<SsaKind> params;    // Parameter kinds, in order.
    std::vector<SsaKind> results;   // Result kinds (zero or one).
    mlir::FunctionType type;        // The MLIR signature, for call checks.
    bool wide = false;              // Parameters passed as one Object[] (over 255 slots).
    bool caf = false;               // eco.caf_memo thunk.
    std::string caf_field;          // CAF: the static field (in `owner`) caching its value.
    bool needs_entry = false;       // Closure target: has a generic entry.
    std::string entry_owner;        // Class of the generic entry.
    std::string entry_method;       // Name of the generic entry, descriptor rt::EntryDesc.
    bool intern = false;            // Has a shared closure with no captures (HEAP_033).
    std::string intern_method;      // `()Object` method returning it, in entry_owner.
    std::string intern_field;       // Static field caching it, in entry_owner.
    mlir::func::FuncOp op;          // The function.
    size_t size_estimate = 0;       // Ops in the body (defined functions), for partitioning.
};

/**
 * The module's functions by MLIR symbol, in module order, plus the classes they were
 * partitioned into.
 */
struct SymbolMap {
    std::vector<FuncSym> funcs;                       // Module order.
    std::unordered_map<std::string, size_t> index;    // Symbol -> position in funcs.
    std::vector<std::string> classes;                 // Program classes in order (P0, P1, ...).
    std::map<std::string, std::vector<size_t>> members; // Class -> defined functions in it.
    std::map<std::string, std::string> globals;       // Non-CAF eco.global -> static field in globals_class.
    std::vector<std::string> global_order;            // Their symbols, in module order.
    std::string globals_class;                        // Class holding them (<pkg>G).
    std::vector<std::string> kernel_entries;          // Kernel symbols needing a generic entry.
    std::string kernel_entry_class;                   // Class holding kernel entries.

    // The entry for `name`, or nullptr.
    const FuncSym *lookup(llvm::StringRef name) const;
};

/**
 * Options of the partition.
 */
struct PartitionOptions {
    std::string package = "eco/program/"; // Prefix of every generated class.
    size_t pool_budget = 40000;           // Estimated constant-pool slots per class.
    size_t method_budget = 2000;          // Methods per class.
};

// Escapes an MLIR symbol into a valid, injective JVM method name.
std::string sanitizeMethodName(llvm::StringRef symbol);

/**
 * One row of the kernel binding table: an is_kernel symbol starting with `prefix` binds either to
 * class `package` + <Module> and method <name> (the rest of the symbol split at its first `_`), or,
 * when `fixed_class` is set, to class `fixed_class` and method `method_prefix` + the rest.
 */
struct KernelBindingRule {
    std::string prefix;
    std::string package;
    std::string fixed_class;
    std::string method_prefix;
};

// The table, in match order (test/scripts/jvm-check-kernel-abi.sh carries a copy).
const std::vector<KernelBindingRule> &kernelBindingRules();

// Whether `name` is a Java reserved keyword, `_` or one of the literals true, false, null (JLS 3.9).
bool isJavaReservedWord(llvm::StringRef name);

// Binds kernel `symbol`: sets `owner` (internal class name) and `method`, or returns an error. A
// function name that is a Java reserved word gets `_` appended (Eco_Kernel_MVar_new -> MVar.new_).
std::string bindKernel(llvm::StringRef symbol, std::string &owner, std::string &method);

// Builds the map: binds kernels, partitions the defined functions, marks CAF thunks and
// closure targets. Appends one message per problem to `errors` (an unavailable kernel, an
// unsupported signature, a CAF slot without its thunk, ...).
void buildSymbolMap(mlir::ModuleOp module, const PartitionOptions &opts, SymbolMap &map,
                    std::vector<std::string> &errors);

// Writes the map as text, one function per line: `symbol<TAB>class.method<TAB>descriptor` plus
// flags, for --emit-map.
std::string symbolMapText(const SymbolMap &map);

} // namespace eco::jvm

#endif // ECO_JVM_JVMSYMBOLS_H
