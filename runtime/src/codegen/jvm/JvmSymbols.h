//===- JvmSymbols.h - Symbol map of the JVM lowering ------------------------===//
//
// A method and the calls to it must agree on its class, its name and its
// descriptor, the text that gives its parameter and result types. This
// component decides those three once, for every function of a module, before
// any function body is lowered. For a function that becomes a method of the
// program, the lowering takes both the method's definition and the target of a
// direct call from the resulting `SymbolMap`, so the two cannot disagree.
//
// The methods and classes that the lowering makes for closures and for outlined
// list templates are not in the map. The code that makes them names them.
//
// A function of the module is one of two kinds:
//
//   * A kernel function is one marked `is_kernel`. Its code is written in Java.
//     A table of binding rules derives its class and method from its symbol:
//     `Elm_Kernel_List_map2` is `eco/kernel/elm/List.map2`. Its descriptor comes
//     from its MLIR type. Nothing here checks that the Java method exists.
//   * Any other function must have a body, and becomes a static method of a
//     program class: `P0`, `P1` and so on, after a package prefix. The constant
//     pool of a class, which holds the names and constants its code uses, must
//     have fewer than 65,535 slots. The functions are therefore dealt out in
//     module order, and a new class begins when an estimate says that the pool
//     is full enough, or when the class has a set number of functions. If a
//     pool overflows all the same, writing the class fails; nothing divides the
//     functions again.
//
// Two sorts of function need more than a name:
//
//   * A wide function has parameters that take more than 255 slots, the most a
//     JVM method may have. A long or a double takes two. Its method takes one
//     `Object[]` instead, holding every argument as an object. A kernel function
//     may not be wide.
//   * A CAF (constant applicative form) is a function without parameters whose
//     value is kept once it has been computed, in a static field of its class. An
//     object field is null until then. A long, double or int has no spare value
//     to mean "not yet", so a boolean field beside it, the flag, says whether it
//     is set. A function that is not a kernel function is a CAF if it is marked
//     `eco.caf_memo` or has a slot.
//
// The slot of a CAF is an `eco.global` named `__eco_caf$` and the function's
// symbol, or `__eco_cafs$` and the symbol if the value is a long, double or
// int. It gets no field of its own. Any other `eco.global` is a plain global,
// and becomes a static `Object` field, null at first, of one further class,
// `G`.
//
// The method of a function in a program class is named by the function's MLIR
// symbol, with `~` and the characters that the JVM forbids each written as `~`
// and two hexadecimal digits. Those digits are never lower-case letters. A name
// made by adding `~` and a lower-case word to a method's name, such as `~caf`,
// is therefore not the name of another function's method.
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

/// Where one MLIR function lives on the JVM, with the parts of its signature that its callers need.
///
/// `op` refers to a function of the MLIR module, and must not be used once that function has been erased. `type`
/// belongs to the MLIR context.
///
/// The lowering of list templates also makes such records for its helper methods, outside any `SymbolMap`. In those
/// `name` is not an MLIR symbol, `op` is the function the helper was taken from, and `type` is null. The comments on
/// the members describe the records in a `SymbolMap`.
struct FuncSym {
    std::string name;               ///< The MLIR symbol.
    bool kernel = false;            ///< Whether the function is marked `is_kernel`.
    std::string owner;              ///< Internal name of the class that has the method, such as `eco/program/P0`.
    std::string method;
    std::string desc;               ///< The method's descriptor. That of a wide function takes one `Object[]`.
    std::vector<SsaKind> params;    ///< One for each MLIR parameter, in a wide function too.
    std::vector<SsaKind> results;   ///< Empty, or the kind of the one result.
    mlir::FunctionType type;        ///< The MLIR signature.
    bool wide = false;              ///< Whether the arguments are passed as one `Object[]`.
    bool caf = false;               ///< Whether the function's value is kept after the first call.
    std::string caf_field;          ///< The static field of `owner` that keeps a CAF's value. Empty if not a CAF.
    bool caf_scalar = false;        ///< Whether `caf_field` is a long, double or int rather than an `Object`.
    std::string caf_flag;           ///< The static boolean field that is the flag of a scalar CAF, or empty.
    mlir::func::FuncOp op;
    size_t size_estimate = 0;       ///< The number of MLIR operations, the function included. 0 for a kernel function.
};

/// The JVM names of a module's functions, of the program classes that hold those that are not kernel functions, and of
/// the fields of its plain globals, which are those that are not slots of CAFs.
///
/// `buildSymbolMap` makes one. Classes are given by internal name, such as `eco/program/P0`. The members refer to each
/// other by symbol and by position in `funcs`, and nothing enforces that they stay consistent if one is changed alone.
struct SymbolMap {
    std::vector<FuncSym> funcs;                       ///< In module order.
    std::unordered_map<std::string, size_t> index;    ///< From an MLIR symbol to its position in `funcs`.
    std::vector<std::string> classes;                 ///< The program classes, in the order they were filled.
    std::map<std::string, std::vector<size_t>> members; ///< From a program class to positions in `funcs`.
    std::map<std::string, std::string> globals;       ///< From a plain global's symbol to its field's name.
    std::vector<std::string> global_order;            ///< The keys of `globals`, in module order.
    std::string globals_class;                        ///< The class for `globals`, set even if there are none.

    /// Returns the entry of the function with MLIR symbol `name`, or a null pointer if there is none. The pointer is
    /// valid until `funcs` is changed or destroyed.
    const FuncSym *lookup(llvm::StringRef name) const;
};

/// How the program's functions are divided into classes, and where those classes are put.
///
/// A new class is begun before a budget would be exceeded. A function that exceeds one alone gets a class all the same.
struct PartitionOptions {
    /// Put before a class name as it is, so it must end in `/`. The class for the globals and some other generated
    /// classes have this package as well.
    std::string package = "eco/program/";
    size_t pool_budget = 40000;           ///< Constant-pool slots for each class, by the partition's estimate.
    size_t method_budget = 2000;          ///< MLIR functions for each class. Helper methods added later do not count.
};

/// Returns `symbol` escaped so that the JVM accepts it as a method name. For a function in a program class, this is the
/// name of its method. The method of a kernel function is found by `bindKernel`.
///
/// Each of the characters `.`, `;`, `[`, `/`, `<`, `>` and `~` becomes `~` and two upper-case hexadecimal digits, and
/// an empty symbol becomes `~empty`. Different symbols give different names. The length is not limited.
std::string sanitizeMethodName(llvm::StringRef symbol);

/// One row of the table that gives a kernel function its Java class and method.
///
/// A row applies to symbols that start with `prefix`. It is of one of two forms:
///
///   * If `fixed_class` is empty, the rest of the symbol is split at its first `_` into a module and a function. The
///     class is `package` followed by the module, and the method is named after the function. If `modules` is not
///     empty, the row matches only the modules in it.
///   * Otherwise the class is `fixed_class`, and the method is `method_prefix` followed by the rest of the symbol.
///     `package` and `modules` are not used.
struct KernelBindingRule {
    std::string prefix;
    std::string package; ///< A prefix for the class name, ending in `/`.
    std::string fixed_class;
    std::string method_prefix;
    std::vector<std::string> modules; ///< Empty to match every module.
};

/// Returns the kernel binding table. The first row that matches a symbol decides, so the order matters. The reference
/// stays valid until the process exits.
const std::vector<KernelBindingRule> &kernelBindingRules();

/// Returns whether Java source cannot declare a method called `name` because the language reserves the word: a keyword,
/// `_`, `true`, `false` or `null`. Words that are keywords only in some places, such as `record`, are not reserved.
bool isJavaReservedWord(llvm::StringRef name);

/// Finds the Java method that implements the kernel function `symbol`. Writes the internal name of its class to `owner`
/// and its name to `method`, and returns an empty string.
///
/// If the table has no row for the symbol, or the symbol lacks the function name or the module name that its row needs,
/// returns a message and leaves `owner` and `method` as they were.
///
/// The method's name is escaped as `sanitizeMethodName` does. A name that Java reserves gets
/// `_` appended, so that Java source can define it: `Eco_Kernel_MVar_new` is `MVar.new_`.
std::string bindKernel(llvm::StringRef symbol, std::string &owner, std::string &method);

/// Replaces the contents of `map` with the symbol map of `module`.
///
/// Appends a message to `errors` for each problem found and goes on, so that one call can report several. `map` must be
/// used only if none was added. The problems are:
///
///   * two functions with one symbol, or a function that has neither a body nor the `is_kernel` mark;
///   * a signature with a type that `ssaKind` does not support, or with more than one result;
///   * a kernel function that is wide or that `bindKernel` refuses;
///   * a CAF with parameters, without a result, or with a result of kind `SsaKind::I1`;
///   * a CAF slot that has an initializer, or whose function is missing or is a kernel function;
///   * a CAF whose slot has the prefix for the other sort of result, though one with both slots may not be reported;
///   * a global without a name;
///   * a closure created from something that is not a function of the module.
///
/// An initializer on a plain global is ignored.
void buildSymbolMap(mlir::ModuleOp module, const PartitionOptions &opts, SymbolMap &map,
                    std::vector<std::string> &errors);

/// Returns the functions of `map` as text for people and scripts to read, one line for each in module order.
///
/// The parts of a line are separated by tabs: the MLIR symbol, the class's internal name and the method joined by `.`,
/// and the descriptor. Then come `kernel`, `wide`, `caf=<field>` and `cafset=<flag field>`, each only where it applies.
/// Nothing is quoted or escaped beyond what the method name already is. Globals are not listed.
std::string symbolMapText(const SymbolMap &map);

} // namespace eco::jvm

#endif // ECO_JVM_JVMSYMBOLS_H
