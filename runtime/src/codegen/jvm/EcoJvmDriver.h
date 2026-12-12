//===- EcoJvmDriver.h - eco MLIR file -> runnable jar -----------------------===//
//
// The whole JVM lowering of one MLIR file, shared by the `eco-jvmc` tool and
// the in-process driver behind `eco_jvm_lower_to_jar` (EcoNativeAPI.h,
// plans/jvm-phase2-08-driver.md): parse the module (bytecode or text) with the
// eco, func, arith and scf dialects, verify it, lower it (JvmLowering.h) and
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
    bool method_stats = false;                 // Report class count and the largest methods in `stats`.
    bool capture_diagnostics = false;          // Parse/verify diagnostics go to `errors` instead of stderr.
};

/**
 * What a lowering reported. Messages carry no tool prefix.
 */
struct JarJobReport {
    std::vector<std::string> warnings; // Non-fatal findings of the lowering.
    std::vector<std::string> errors;   // Why it failed (empty on success).
    std::vector<std::string> stats;    // The --method-stats lines.
};

// Runs `job`. Returns true on success; on failure `report.errors` holds at least one message and
// no output file has been written or replaced (a jar is written through a temporary file).
bool lowerFileToJar(const JarJob &job, JarJobReport &report);

} // namespace eco::jvm

#endif // ECO_JVM_ECOJVMDRIVER_H
