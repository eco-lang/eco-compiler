// Compiles and runs a small tensor graph on Modular MAX, and hands back the result as plain bytes.
//
// MAX is an engine that compiles and runs tensor graphs. Its library is found and opened at run time by
// `eco::max::load`. This component is the part of the bridge from eco's `Tensor` to MAX that talks to MAX. It knows
// nothing of the eco heap: tensors come in as views of memory (`InputView`) and go out as a vector of bytes
// (`RunResult`), so it can also be used in a program without the eco runtime.
//
// `run` takes a graph as an op list, the text form described in MoGraph.hpp, and does all the steps. `runText` starts
// from the finished MLIR text, for code that wants to give MAX a graph of its own or to observe what MAX does with
// memory.
//
// Two facts about MAX shape the rest. The first is that MAX borrows its inputs, and is assumed to be free to write into
// borrowed memory, for example by putting an output there. So MAX is given copies of the inputs, unless a caller of
// `runText` asks otherwise. The copies are made before the graph is compiled, and once they are made the caller's
// elements are not read again. The output is copied out as well, because the memory it lives in may be freed with MAX's
// own objects at the end of the run.
//
// The second is that compiling a graph is expected to take far longer than running it. So models that are ready to run
// are kept until the process exits, in the process cache, which is keyed by the graph's MLIR text. The text that
// `writeMo` makes holds the dtype and the MAX shape of every node, which is its shape with [1] in place of rank 0, so
// graphs that differ in those do not share a model. Setting the environment variable `ECO_TENSOR_MAX_NO_PROCESS_CACHE`
// to anything but an empty text or `0` turns the cache off: a run then neither uses a model from it nor adds one, and
// the models already in it stay there. The variable is read again on each run that reaches MAX.
//
// The calls of `run` and `runText` in a process must not overlap. The cache is not guarded by a lock. The call that
// sets MAX up also changes environment variables, as `eco::max::load` describes, so no other thread may be reading or
// changing the environment during it.
#pragma once

#include "MoGraph.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace eco::tensormax {

/// A view of one input tensor: its dtype and logical shape, as MoGraph.hpp defines them, and where its elements are.
///
/// The view does not own the elements. They must stay valid until the call that is given the view returns.
struct InputView {
    InputInfo info;
    /// The elements, in row-major order and the machine's byte order, as many as `info.shape` calls for. May be null if
    /// there are none, unless `runText` is told to borrow the inputs.
    const void *data;
};

/// How a run ended.
///
/// `Unavailable` means that MAX is not configured, could not be loaded, or gave no runtime context on the host CPU.
/// `Refused` means that the op list is malformed or its graph is not supported; only `run` gives it. `Failed` is any
/// other failure that is reported, such as an error from MAX or a graph file that could not be written.
enum class RunStatus { Ok, Unavailable, Refused, Failed };

/// How long the steps of one run took, in milliseconds of elapsed time.
///
/// A step that was not reached has the time 0, and so has `writeVerify` if the run ended because writing the graph file
/// was seen to fail. All are 0 if `run` caught an exception.
struct RunTimes {
    bool cached = false;    ///< Whether the model came from the process cache. `writeVerify` and `compile` are then 0.
    double writeVerify = 0; ///< Writing the graph file and checking it with `eco::max::verifyModule`.
    double compile = 0;     ///< Compiling and initialising the model, also if that failed.
    double copyIn = 0;      ///< Copying the inputs.
    double execute = 0;     ///< Running the model.
    double copyOut = 0;     ///< Copying the output that MAX returned.
};

/// The outcome of a run: the output tensor if it succeeded, and otherwise the reason why not.
struct RunResult {
    RunStatus status = RunStatus::Failed;
    std::string message;        ///< Why the run did not succeed. Empty for `Ok`.
    uint8_t dtype = F32;        ///< The output's dtype. Without meaning for `Refused`.
    Shape shape;                ///< The output's logical shape. Without meaning for `Refused`.
    std::vector<uint8_t> bytes; ///< The output's elements, as in `InputView::data`. Empty unless the status is `Ok`.
    RunTimes times;
};

/// Returns the MAX package to use, as the `root` of `run`: the value of the environment variable
/// `ECO_MAX_PACKAGE_ROOT`, or `fallbackRoot` if the variable is unset or empty.
///
/// `fallbackRoot` may be null or empty. The result is then an empty path if the variable gives none, and MAX cannot
/// be set up with that. The path is not checked.
std::filesystem::path packageRoot(const char *fallbackRoot);

/// Runs the graph that the op list `ops` describes on `inputs`, and returns its output or the reason for failure.
///
/// `input <k>` in the op list names `inputs[k]`. The graph is checked by the rules of `infer`, before MAX is needed, so
/// a graph that breaks them is `Refused` whether or not MAX is available. The call blocks while MAX is set up, if this
/// call does that, while MAX compiles the graph, unless the model is taken from the process cache, and while MAX runs
/// it.
///
/// `root` is the `modular` directory of an installed `max` wheel, and `expectedVersion` the version it must have, as in
/// `eco::max::LoadOptions`. MAX is set up by the first call of `run` or `runText` in the process that gets that far.
/// Later calls use that MAX, or report the same failure, and ignore their own `root` and `expectedVersion`. If an
/// exception interrupts the setting up, the next call tries again. An empty `root` makes setting up fail. With any
/// other, setting up uses the result of the first attempt that `eco::max::load` completed in this process, if there is
/// one already, and then ignores `root` and `expectedVersion`.
///
/// The last step is a call of `runText`, and a `std::exception` that leaves `runText` is reported as `Failed`. One
/// thrown before that step, such as `std::bad_alloc`, leaves this function.
RunResult run(const std::string &ops, const std::vector<InputView> &inputs, const std::filesystem::path &root,
              const std::string &expectedVersion);

/// Runs the graph in the MLIR text `moText` on `args`, and returns its output or the reason for failure.
///
/// The graph must name its arguments and its result as `writeMo` does: `args[j]` is passed as `input<j>`, and the
/// result is taken from `output0`. `outDtype` and `outShape` must be the dtype and logical shape of that result. They
/// decide how many bytes are read from MAX's output, and are not compared with the tensor that MAX returns.
///
/// `root` and `expectedVersion` are used as in `run`. Exceptions leave this function, such as the
/// `std::filesystem::filesystem_error` thrown if the system has no directory for temporary files.
///
/// If `borrowDirect` is true, MAX is given the `data` pointers of `args` themselves and not copies, so that the effects
/// of borrowing can be observed. The memory must then be writable, although `data` points to const, because MAX may
/// write into it. Its alignment is whatever the caller gave it, whereas the copies are aligned to 64 bytes.
///
/// If `outPointer` is not null and MAX returns an output, `*outPointer` is set to where MAX kept the elements. That
/// memory may have been released when the call returns, so the pointer may be compared with other addresses but not
/// read through. Otherwise `*outPointer` is left unchanged.
///
/// Before MAX compiles a graph, the graph is written to a file for MAX to read, in a directory named after the process
/// id, under the system's directory for temporary files. The file is deleted once MAX has compiled it or failed to, or
/// once the check before that has rejected it. The directory is deleted with it if nothing else is in it. Either can be
/// left behind if the graph cannot be written in full, an exception is thrown, or deleting fails, which is not
/// reported.
RunResult runText(const std::string &moText, const std::vector<InputView> &args, uint8_t outDtype,
                  const Shape &outShape, const std::filesystem::path &root, const std::string &expectedVersion,
                  bool borrowDirect = false, const void **outPointer = nullptr);

} // namespace eco::tensormax
