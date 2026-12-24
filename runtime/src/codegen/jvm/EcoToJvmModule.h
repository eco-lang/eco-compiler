//===- EcoToJvmModule.h - eco module -> jvm.class ops ------------------------===//
//
// A program reaches the JVM back end as one MLIR module in the `eco` dialect, and
// leaves it as a set of Java classes. This component does the part of that
// conversion that concerns the module as a whole: it decides which classes there
// are and in what order they are made, and has each one made. The classes are
// `jvm.class` ops with methods in SSA form, made through a `ModuleBuilder`
// (JvmSsaBuilder.h). Later steps turn them into bytecode.
//
// The code of a function may name the classes of other functions, closures,
// layouts and equality methods, and the code of a closure class names the class
// of the closure's function, so the code for one class may name another that does
// not exist yet. The conversion therefore begins with decisions about the whole
// module: the layouts that get a class (EcoToJvmShapes.h), the types that get an
// equality method (EcoToJvmEquality.h), the class, name and descriptor of every
// function (JvmSymbols.h), and the closure classes with the form of each place
// that uses a closure (EcoToJvmClosures.h). Then it makes the classes, in this
// order:
//
//   1. The program classes `P0`, `P1` and so on. They hold the module's functions,
//      except kernel functions, whose code is written in Java, as static methods
//      (EcoToJvmFunction.h). They also hold the fields that keep the values of
//      constants once they are computed.
//   2. The closure classes, `Fn` first.
//   3. The shape classes, one for each planned layout, in the order of their keys,
//      then the slotted classes, whose names end in `$H`, one for each constructor
//      layout with objects that keep their own hash.
//   4. `Eq`, with the equality methods, if there are any.
//   5. `G`, with a field for each global variable that is not the slot of such a
//      constant, if there are any.
//   6. The main class.
//
// This is the order in which classes are created. It is the same each time the
// same module is converted with the same settings. A jar does not keep it.
//
// The main class is where the program starts. Its static initialiser registers
// the shape classes and then the type table, which describes the program's
// types, with the Java runtime. Code of the runtime that builds or prints Elm
// values uses them, so they must be there before any Elm code runs. Its
// `main(String[])` passes a handle to the method of the MLIR function `@main`
// to `eco.runtime.EcoMain.run`, which runs the program.
//
// One property of the JVM shapes how functions are converted. HotSpot, by its
// default settings, never compiles a method of more than 8,000 bytes of
// bytecode, but goes on interpreting it. A list template, an op such as
// `eco.list.map` that walks a list and calls a function on each element, often
// becomes a loop in the method, and a few of them can take a method past that
// size. Such a function is converted again with templates outlined, which means
// moved into helper methods of the same class. The result is kept if it brings
// the method within the limit, which is `ConvertOptions::arm_budget`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMMODULE_H
#define ECO_JVM_ECOTOJVMMODULE_H

#include "ClassFile.h"
#include "JvmSsaBuilder.h"
#include "JvmSymbols.h"

#include "mlir/IR/BuiltinOps.h"

#include <string>
#include <utility>
#include <vector>

namespace eco::jvm {

/// The settings of one conversion.
struct ConvertOptions {
    std::string main_class = "eco/program/Main"; ///< Internal name of the class with `main(String[])`.
    PartitionOptions partition;                  ///< How functions are divided into classes, and their package.
    /// The estimated size, in bytes of bytecode, above which the code that sets a class's String literals is divided
    /// among several methods. `emitClassLiterals` (EcoToJvmFunction.h) describes the division. The default leaves room
    /// below 65,535 bytes, the most a JVM method may have.
    size_t literal_split_bytes = 60000;
    /// The estimated size, in bytes of bytecode, above which a method with list templates expanded in it is converted
    /// again with templates outlined. Outlined templates are kept if they bring the method itself, without its
    /// helpers, down to this size. Otherwise, unless there has been an error, the method is converted once more with
    /// its templates expanded in it. 0 turns outlining off. So does setting the environment variable
    /// `ECO_JVM_LIST_CHUNK_ARMS` to `0`. The default is HotSpot's limit for the methods it compiles.
    unsigned arm_budget = 8000;
};

/// What the conversion reports about a program besides its classes, as text.
struct ConvertedProgram {
    std::string symbol_map;            ///< What `symbolMapText` gives, then a line for each closure class.
    std::string closure_stats;         ///< One line of counts about closures and typed equality.
    std::vector<std::string> warnings; ///< One for each name of a function attribute that is not known.
};

/// Converts the `eco` module `module` into classes, which it creates through `builder` in the order given at the top of
/// this file. Returns whether it succeeded.
///
/// At its top level `module` may hold only functions, `eco.global` ops and at most one `eco.type_table`. Types must
/// be named by their index in that table, not by type descriptors or type keys (EcoTypeKeys.h). The table must have
/// no bare constructors of tagged unions, which is not checked. `@main` must have a body, no parameters and at most
/// one result. `module` is not changed here, though `builder` may add its classes to it.
///
/// The contents of `out` are replaced. After a failure its two strings may be empty. A failure adds at least one
/// message to `errors`, which names the function, op or class concerned where that is known. Messages already there
/// stay. A stage that finds errors normally ends the conversion, so later stages may have more to report. Classes made
/// before the failure are not taken back, and `builder` may already have handed them on, incomplete ones among them.
///
/// If the environment variable `ECO_JVM_OUTLINE_DEBUG` is set, even to nothing, when a function with list templates
/// expanded in it is first found to be over `ConvertOptions::arm_budget`, the sizes measured for such functions are
/// written to stderr.
bool convertModule(mlir::ModuleOp module, const ConvertOptions &opts, ModuleBuilder &builder, ConvertedProgram &out,
                   std::vector<std::string> &errors);

/// Writes `type_table`, an `eco.type_table` op, to `out` as the text that the Java method
/// `eco.runtime.TypeTable.register` reads. A null `type_table` stands for a table without entries.
///
/// The first line is `ecotypetable 1`. Then comes a section for each of the attributes `types`, `fields`, `ctors`,
/// `func_args`, `strings` and `type_meta` that the op has, in this order. A section is a line with the attribute's
/// name and the number of its elements, separated by a space, and a line for each element. The line of an element of
/// `strings` is the string, with a backslash, a line feed and a carriage return written as `\\`, `\n` and `\r`. The
/// line of any other element is one integer, or integers separated by spaces, or empty for an empty array. The
/// integers must be signless and at most 64 bits wide, which is not checked, and are written as signed numbers. Other
/// attributes are ignored.
///
/// `out` is replaced. Returns whether it succeeded. It fails if an attribute does not have the expected form, and then
/// sets `err` to a message that names the attribute. `out` then holds the text up to the error. After success `err` is
/// unchanged.
bool typeTablePayload(mlir::Operation *type_table, std::string &out, std::string &err);

} // namespace eco::jvm

#endif // ECO_JVM_ECOTOJVMMODULE_H
