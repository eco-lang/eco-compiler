//===- JvmSymbols.h - Symbol map of the JVM lowering ------------------------===//
//
// Module pass 1 of the lowering (plans/jvm-backend-05-lowering.md, D7): every
// func.func of the module gets one entry saying where it lives on the JVM
// (class, method name, descriptor) before any body is lowered, and calls
// resolve only through this map, so every signature has one derivation.
//
//   * Kernel declarations (is_kernel) bind mechanically through one table
//     (kernelBindingRules, E1): Elm_Kernel_<Module>_<name> ->
//     eco/kernel/explorations/<jpkg>/<Module>.<name> when an elm-explorations
//     row (one per package, before the catch-all) lists <Module>, else
//     eco/kernel/elm/<Module>.<name>; Eco_Kernel_<Module>_<name> ->
//     eco/kernel/{eco,system,experimental}/<Module>.<name> by a module table
//     (the package of the library that owns <Module>);
//     Eco_System_registerManager_<Home> ->
//     eco/kernel/system/Managers.registerManager_<Home>; a name that is a Java
//     reserved word gets `_` appended (MVar.new_); descriptor from the
//     declaration's MLIR function type (KERN_006).
//   * Defined functions are partitioned in module order into classes
//     <pkg>P0, P1, ... of bounded estimated constant-pool use and method count.
//   * A function whose parameters take more than 255 JVM slots is "wide": its
//     descriptor is (Object[]) -> R, every argument boxed (D4 heap form).
//   * An eco.caf_memo thunk memoises its value in a private static field
//     beside it (CGEN_068): an Object field for a () -> !eco.value thunk
//     (slot __eco_caf$), a long, double or int field plus a boolean flag
//     field for a scalar thunk returning i64, f64 or i32 (slot __eco_cafs$).
//   * Any other eco.global (hand-written fixtures) is a public static Object
//     field of the class <pkg>G, null at start as natively every global is 0
//     (EcoToLLVMGlobals.cpp); an `initializer` is ignored, as natively.
//   * A closure target (named by eco.papCreate / eco.papCreateGroup) must be a
//     function of the map; its closure classes are EcoToJvmClosures.h's.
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
    bool caf_scalar = false;        // CAF returning i64, f64 or i32: caf_field has that type.
    std::string caf_flag;           // Scalar CAF: the static boolean field set once caf_field holds the value.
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
 * when `fixed_class` is set, to class `fixed_class` and method `method_prefix` + the rest. A row
 * with `modules` matches only a <Module> in that list: the eco/* libraries share the prefix
 * Eco_Kernel_ and each has its own package, so every module is listed in the row of its package,
 * and a module in no row is an error, as a prefix in no row is. The prefix Elm_Kernel_ has rows with
 * `modules` too, one per elm-explorations package (eco/kernel/explorations/<jpkg>/), placed before
 * its catch-all row (empty `modules`, eco/kernel/elm/): the first row that matches wins, and a module
 * an earlier row does not list falls through to a later row.
 */
struct KernelBindingRule {
    std::string prefix;
    std::string package;
    std::string fixed_class;
    std::string method_prefix;
    std::vector<std::string> modules;
};

// The table, in match order (test/scripts/jvm-check-kernel-abi.sh and test/scripts/jvm-e2e/report.js
// carry copies, which test/scripts/jvm-check-kernel-table.py compares with it).
const std::vector<KernelBindingRule> &kernelBindingRules();

// Whether `name` is a Java reserved keyword, `_` or one of the literals true, false, null (JLS 3.9).
bool isJavaReservedWord(llvm::StringRef name);

// Binds kernel `symbol`: sets `owner` (internal class name) and `method`, or returns an error. A
// function name that is a Java reserved word gets `_` appended (Eco_Kernel_MVar_new -> MVar.new_).
std::string bindKernel(llvm::StringRef symbol, std::string &owner, std::string &method);

// Builds the map: binds kernels, partitions the defined functions, marks CAF thunks and
// checks closure targets. Appends one message per problem to `errors` (an unavailable kernel, an
// unsupported signature, a CAF slot without its thunk, ...).
void buildSymbolMap(mlir::ModuleOp module, const PartitionOptions &opts, SymbolMap &map,
                    std::vector<std::string> &errors);

// Writes the map as text, one function per line: `symbol<TAB>class.method<TAB>descriptor` plus
// flags, for --emit-map.
std::string symbolMapText(const SymbolMap &map);

} // namespace eco::jvm

#endif // ECO_JVM_JVMSYMBOLS_H
