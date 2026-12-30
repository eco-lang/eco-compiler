// Checks a module before eco hands it to Modular MAX, to catch faults on which MAX may crash the process.
//
// MAX, an engine that compiles and runs tensor graphs, reads a graph from a file of MLIR. Its compile call,
// `M_compileModelSync`, is assumed to crash on a file that it cannot parse, instead of returning an error. A fault
// that eco finds first can be reported as an ordinary message.
//
// eco reads the file with its own copy of MLIR, which does not know the dialects that MAX's graphs are written in,
// such as `mo`. That decides what `verifyModule` can check: how the file is written, and the outline of the graph.
// Text in the custom syntax of those dialects, such as `mo.graph @g(...)`, is refused, because eco's MLIR cannot parse
// it. An op inside the graph that MAX does not know goes unnoticed, and so does an attribute of the wrong type, apart
// from the few that `verifyModule` lists. A module that passes may therefore still be one that MAX rejects, and whoever
// writes a module must keep to what MAX accepts.
#pragma once

#include <filesystem>
#include <string>

namespace eco::max {

/// Returns an empty string if the module in `file` passes the checks below, and otherwise a message that names the
/// file and says what is wrong.
///
///   - `file` can be read, and holds MLIR that eco's MLIR can parse and that passes MLIR's verifier. It may be
///     bytecode, or text with the ops of MAX's dialects in generic form, as in `"mo.graph"() ...`.
///   - The module's only top-level op is one `mo.graph`, which has a string `sym_name` and one region, not empty.
///   - The graph's `argument_names` is an array of strings, one for each argument of the body, and its `result_names`
///     is an array of strings. These are the names by which tensors are passed to and from MAX. The number of result
///     names is not compared with the number of results.
///   - In bytecode, no op unknown to eco's MLIR has a non-empty dictionary as its MLIR properties. Properties are data
///     that MLIR stores apart from an op's plain attributes, and that generic form writes between `<` and `>`. MAX is
///     assumed to crash on bytecode with such a dictionary, so the values must be written as plain attributes instead.
///     Properties that are not a dictionary are not noticed. In text, properties are accepted.
///
/// A bundle, the file of bytecode fragments that `eco::loadProgramModule` merges, is checked as bytecode. That it
/// passes does not mean that MAX can read a bundle. Nor does it for a file with no module op, which can pass because
/// the parser puts its ops in a new module.
std::string verifyModule(const std::filesystem::path &file);

} // namespace eco::max
