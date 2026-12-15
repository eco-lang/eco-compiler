//===- EcoJvmDriver.h - eco MLIR file -> runnable jar -----------------------===//
//
// The whole JVM lowering of one MLIR file, shared by the `eco-jvmc` tool and
// the in-process driver behind `eco_jvm_lower_to_jar` (EcoNativeAPI.h,
// plans/jvm-phase2-08-driver.md): parse the module (bytecode or text) with the
// eco, func, arith, scf and jvm dialects, verify it, run the pipeline
// (convert-eco-to-jvm, JvmConversion.h, for eco input; then per class
// jvm-peephole, jvm-stackify, verification and the emitter, in parallel) and
// write a deterministic jar (JarWriter.h), optionally with the entries of
// eco-runtime.jar copied in so that `java -jar` runs it alone (E10).
//
// The jar's manifest carries Main-Class, then Class-Path when one is given,
// then `Enable-Native-Access: ALL-UNNAMED`, so `java -jar` lets the kernels
// that call libc through the FFM API (eco.kernel.io.Posix) do so without a
// restricted-method warning. Same input, same bytes (JVM_CGEN_007).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOJVMDRIVER_H
#define ECO_JVM_ECOJVMDRIVER_H

#include <string>
#include <vector>

namespace eco::jvm {

/**
 * One lowering: the input file and every output asked for.
 */
struct JarJob {
    std::string input;                         // MLIR file, bytecode or text.
    std::string output;                        // Jar to write, or empty.
    std::string classes_dir;                   // Also write the jar's entries under this directory, or empty.
    std::string main_class = "eco/program/Main"; // Binary or internal name.
    std::string emit_map;                      // Write the symbol map here, or empty.
    std::string class_path;                    // Class-Path manifest attribute, or empty.
    std::string bundle_runtime;                // Stored eco-runtime.jar whose entries are copied in, or empty.
    // The kernel twin table (design_docs/jvm-backend/kernel-twins.md): a TSV file, or a runtime jar
    // holding it as META-INF/eco/kernel-twins.tsv (a jar without it: no twins). Empty: the bundled
    // runtime's table when it has one, else no twins. "none": no twins.
    std::string kernel_twins;
    bool method_stats = false;                 // Report class count and the largest methods in `stats`.
    bool capture_diagnostics = false;          // Parse/verify diagnostics go to `errors` instead of stderr.
    // What to produce: "jar" (the default; -o is the jar), "classes" (-o is a directory of class
    // files), "jvm-mlir" (the module after the conversion and jvm-peephole, SSA form) or
    // "jvm-stack-mlir" (after jvm-stackify, stack form); for these two -o is a file, "-" or empty
    // for stdout.
    std::string emit = "jar";
    // The literal-initialiser split threshold in bytes (0: ConvertOptions' default); for tests.
    size_t literal_split_bytes = 0;
    // The template-outlining budget in bytecode bytes (JVM_CGEN_014; 0: off): a function whose method would be
    // over it with its list templates inline gets them as helper methods. The default is HotSpot's
    // HugeMethodLimit.
    unsigned arm_budget = 8000;
};

/**
 * What a lowering reported. Messages carry no tool prefix.
 */
struct JarJobReport {
    std::vector<std::string> warnings; // Non-fatal findings of the lowering.
    std::vector<std::string> errors;   // Why it failed (empty on success).
    std::vector<std::string> stats;    // The --method-stats lines.
};

// Runs `job`. The input is an eco-dialect module (func.func & co.) or a jvm-dialect module
// (top-level jvm.class ops, methods in SSA or stack form), which skips the conversion. Returns true
// on success; on failure `report.errors` holds at least one message and no output file has been
// written or replaced (a jar is written through a temporary file).
bool lowerFileToJar(const JarJob &job, JarJobReport &report);

} // namespace eco::jvm

#endif // ECO_JVM_ECOJVMDRIVER_H
