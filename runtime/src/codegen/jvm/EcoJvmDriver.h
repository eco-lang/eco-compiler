//===- EcoJvmDriver.h - eco MLIR file -> runnable jar -----------------------===//
//
// The compiler's front end writes a program as MLIR, and a JVM runs class files.
// This component is the whole way from the one to the other for one program: it
// reads an MLIR file and writes a jar. It is a library, so that a command-line tool
// and a program that compiles in its own process can make the same jar.
//
// The work has four steps:
//
//   1. The input is loaded and verified. It is in the `eco` dialect, or already
//      in the `jvm` dialect, whose top-level `jvm.class` ops are Java classes.
//   2. An `eco` program is rewritten a little, and then converted to `jvm`
//      classes by the pass `convert-eco-to-jvm` (JvmConversion.h).
//   3. Each class is taken through `jvm-peephole`, which removes needless boxing,
//      and `jvm-stackify`, which turns methods from SSA form into code for the
//      JVM's operand stack. It is then verified and encoded as a class file.
//      Classes are independent here, so several are processed at once.
//   4. The class files are written as a jar (JarWriter.h). The program needs the
//      runtime jar, which holds the Java runtime and the kernels, the Java methods
//      that implement Elm's kernel functions. Its entries can be copied in, which
//      is called bundling, so that `java -jar` runs the result with no other jar.
//
// The work can also stop early and print the module as MLIR.
//
// Besides its version, the jar's manifest names the main class and, if one is
// given, a class path. It grants no native access, because the Java kernels call
// no native code.
//
// A jar's bytes depend on the job, on the files the job names and on some `ECO_*`
// environment variables that switch parts of the conversion on or off, such as
// `ECO_HASH_INLINE`. They do not depend on the number of threads.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOJVMDRIVER_H
#define ECO_JVM_ECOJVMDRIVER_H

#include <string>
#include <vector>

namespace eco::jvm {

/// One lowering to carry out: the input, the outputs wanted and the options.
struct JarJob {
    /// The MLIR file: one module as text or bytecode, or a program bundle (EcoProgramModule.h), which holds several
    /// modules in one file. `-` is standard input.
    std::string input;
    /// Where the output that `emit` selects goes. May be empty if `classes_dir` is given or `emit` selects MLIR.
    std::string output;
    /// A directory to write the jar's entries to as well, or empty. Not used if `emit` selects MLIR.
    std::string classes_dir;
    /// The class that `java -jar` runs, written with dots or slashes. For an `eco` input, the main class is generated
    /// under this name. If the input is in the `jvm` dialect and its module has the attribute `jvm.main_class`, that
    /// is used instead.
    std::string main_class = "eco/program/Main";
    /// A file for the symbol map, which gives the Java method for each function, kernel functions included, and lists
    /// the closure classes, or empty. It is an error to ask for one if the input is in the `jvm` dialect. Not used if
    /// `emit` is `eco-mlir`.
    std::string emit_map;
    std::string class_path;                    ///< The manifest's `Class-Path`, or empty for none.
    /// An uncompressed runtime jar whose entries, except its manifest and directories, are copied into the output, or
    /// empty. An entry with the name of one of the program's classes is an error. If `emit` selects MLIR, nothing is
    /// copied, but the file may still be read for `kernel_twins`.
    std::string bundle_runtime;
    /// Where to find the kernel twin table, which lists the variants of kernel methods that take or return an Int,
    /// Float or Char as a raw value instead of a boxed one. `jvm-peephole` calls these variants where it can.
    ///
    /// A name that ends in `.jar` is a jar that holds the table as `META-INF/eco/kernel-twins.tsv`. If the jar has no
    /// such entry, no twins are used. Any other name is the table itself, a text file in the form that
    /// `KernelTwinTable::parse` (dialect/JvmPeephole.h) reads. Empty stands for the file `bundle_runtime`, whose name
    /// is judged in the same way, or for no twins if that is empty too. `none` means no twins.
    std::string kernel_twins;
    /// Whether to fill `JarJobReport::stats`. Has no effect if `emit` selects MLIR.
    bool method_stats = false;
    /// Whether to collect MLIR's diagnostics instead of leaving them to MLIR's default handler. Those collected,
    /// warnings among them, are added to `JarJobReport::errors` as a location and a message, without their severity
    /// or notes, if loading, a rewrite, the conversion or the processing of a class fails, and are otherwise dropped.
    bool capture_diagnostics = false;
    /// What to produce. Any value other than these is an error:
    ///
    /// - `jar`: `output` is the jar.
    /// - `classes`: `output` is a directory for what would be the jar's entries, the manifest included.
    /// - `eco-mlir`: the `eco` module as the conversion would get it, after the rewrites that precede it.
    /// - `jvm-mlir`: the module after the conversion and `jvm-peephole`, in SSA form.
    /// - `jvm-stack-mlir`: the module after `jvm-stackify` too, in stack form.
    ///
    /// The last three are MLIR text. For them `output` is a file, and `-` or empty means standard output. An input in
    /// the `jvm` dialect skips the rewrites and the conversion, and its methods that are in stack form already stay as
    /// they are.
    std::string emit = "jar";
    /// Overrides `ConvertOptions::literal_split_bytes` (EcoToJvmModule.h) if it is not 0. It lets a test have literals
    /// split in a small program.
    size_t literal_split_bytes = 0;
    /// The value for `ConvertOptions::arm_budget` (EcoToJvmModule.h): the estimated size, in bytes of bytecode, above
    /// which some or all of a method's list templates, which are list operations expanded into loops, are moved to
    /// helper methods if that brings the method down to this size. 0 turns this off. The default is the size above
    /// which HotSpot, by its default settings, does not compile a method.
    unsigned arm_budget = 8000;
};

/// What a lowering has to say to the user, as messages without the name of a tool in front.
struct JarJobReport {
    std::vector<std::string> warnings; ///< Findings of the conversion that do not stop it.
    std::vector<std::string> errors;   ///< Why the lowering failed.
    /// If `JarJob::method_stats` is set and all classes were produced: how many classes and methods there are, how the
    /// conversion treated closures and equality, the time taken, and the largest methods.
    std::vector<std::string> stats;
};

/// Carries out `job`, and returns whether it succeeded.
///
/// `report` should be empty. Errors and statistics are added to what it holds, warnings in it may be replaced, and an
/// error left in it from before can make a successful lowering count as failed.
///
/// A failure that is returned leaves at least one message in `report.errors`. Some failures are not returned. A
/// failed write of `jvm-mlir` or `jvm-stack-mlir` to a file ends the process. A failed write of MLIR to standard
/// output is not noticed here, and one of `eco-mlir` to a file may not be. A system error while a jar is being read
/// may be thrown. Outputs are written in the order symbol map, `classes_dir`, `output`, so those before the one that
/// failed remain, and a directory may be left with some of its files. A jar already at `output` is replaced only by a
/// complete one. MLIR is different: it is written straight to `output`, and the symbol map after it.
bool lowerFileToJar(const JarJob &job, JarJobReport &report);

} // namespace eco::jvm

#endif // ECO_JVM_ECOJVMDRIVER_H
