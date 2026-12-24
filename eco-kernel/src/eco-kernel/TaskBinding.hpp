//===- TaskBinding.hpp - Eco-namespaced Task_Binding helpers --------------===//
//
// An Elm Task describes work to do later, and can be run many times or never. A kernel function that returns a Task
// must therefore do its IO when the Task runs, not when the function is called. This header gives the kernels in
// `Eco::Kernel` short names for doing so.
//
// The IO goes in a *body*, a C++ function that `makeBinding` wraps in a Task. The scheduler calls the body each time
// that Task runs, and the running Elm process continues with the Task the body returns. The mechanism, and the rules
// a body has to keep, belong to `platform/TaskBinding.hpp`. Two matter most here: the value a body is given is not
// rooted, and a C++ exception that leaves a body ends the program, so a body reports an expected failure by returning
// a failed Task.
//
// The `succeed*` and `fail*` functions build the Tasks a body usually returns: ones that are already finished, with
// a result or an error. Each does what the `taskSucceed*` or `taskFail*` function of `KernelHelpers.hpp` with the
// matching name does, but returns an `HPointer`, as a body must, and not a 64-bit word.
//
// Every function here allocates on the Elm heap, so each is a *GC point*: a call that may run a collection, which can
// move or free an object the caller has not rooted. The Task each one returns is not rooted either. Every function here
// is for the thread that runs Elm code. A *heap word* below is an `HPointer` that refers to an object, and an *embedded
// constant* is one that is a value by itself, such as Unit or True.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_KERNEL_TASK_BINDING_HPP
#define ECO_KERNEL_TASK_BINDING_HPP

#include "ExportHelpers.hpp"
#include "KernelHelpers.hpp"
#include "platform/TaskBinding.hpp"

namespace Eco::Kernel {

using ::Elm::HPointer;
using ::Elm::Platform::BindingBody;

/// Returns a new Task that calls `Body(captured)` each time it runs, and continues with the Task `Body` returns.
/// Making the Task does not call `Body`. A GC point.
///
/// `captured` must be a heap word or an embedded constant, such as `unit()` when there is nothing to pass. For a
/// single Int, Float or Char, use `Elm::Platform::makeBindingRaw`. The Task keeps `captured` reachable for as long as
/// the Task itself is, but the caller must root its own copy if that refers to a heap object that the caller uses
/// afterwards. `Body` receives an unrooted copy, so a body that allocates must first root it or take what it needs out
/// of it.
template <BindingBody Body>
inline HPointer makeBinding(HPointer captured) {
    return ::Elm::Platform::makeBinding<Body>(captured);
}

/// Returns a new Task that succeeds with `value`. A GC point.
///
/// `value` must be a heap word or an embedded constant, not the bits of an Int, Float or Char. The caller must root it
/// if it refers to a heap object that the caller uses afterwards.
inline HPointer succeed(HPointer value) {
    return Export::decode(taskSucceed(value));
}

/// Returns a new Task that succeeds with Unit. A GC point.
inline HPointer succeedUnit() {
    return Export::decode(taskSucceedUnit());
}

/// Returns a new Task that succeeds with an Elm String holding the UTF-8 text `s`. A GC point.
inline HPointer succeedString(const std::string& s) {
    return Export::decode(taskSucceedString(s));
}

/// Returns a new Task that succeeds with the Int `value`. A GC point.
inline HPointer succeedInt(int64_t value) {
    return Export::decode(taskSucceedInt(value));
}

/// Returns a new Task that succeeds with the Float `value`. A GC point.
inline HPointer succeedFloat(double value) {
    return Export::decode(taskSucceedFloat(value));
}

/// Returns a new Task that succeeds with the Bool `b`. A GC point.
inline HPointer succeedBool(bool b) {
    return Export::decode(taskSucceedBool(b));
}

/// Returns a new Task that succeeds with `Just` an Elm String holding the UTF-8 text at `value`, or with
/// `Nothing` when `value` is null. A GC point.
///
/// A non-null `value` must point to a NUL-terminated string; it is not kept.
inline HPointer succeedMaybeString(const char* value) {
    return Export::decode(taskSucceedMaybeString(value));
}

/// Returns a new Task that succeeds with a List of Elm Strings holding the UTF-8 texts in `items`, in order.
/// A GC point.
inline HPointer succeedStringList(const std::vector<std::string>& items) {
    return Export::decode(taskSucceedStringList(items));
}

/// Returns a new Task that fails with `error`. A GC point.
///
/// `error` must be a heap word or an embedded constant, not the bits of an Int, Float or Char. The caller must root it
/// if it refers to a heap object that the caller uses afterwards.
inline HPointer fail(HPointer error) {
    return Export::decode(taskFail(error));
}

/// Returns a new Task that fails with an Elm String holding the UTF-8 text `msg`. A GC point.
inline HPointer failString(const std::string& msg) {
    return Export::decode(taskFailString(msg));
}

/// Returns a new Task that fails with the IO error tuple `( tag, path, message )`. A GC point.
///
/// `tag` classifies the error, with the numbering `ioErrorTagFromErrno` lists, and is not checked. `path` and
/// `message` are UTF-8 text.
inline HPointer failIO(int tag, const std::string& path, const std::string& message) {
    return Export::decode(taskFailIO(tag, path, message));
}

/// Returns a new Task that fails with the IO error tuple `( tag, path, message )`, where `tag` is the one
/// `ioErrorTagFromErrno` gives the `errno` value `err`. A GC point.
///
/// `message` is used as it is: no description of `err` is added. `Eco::System::failErrno` builds an error of a
/// different shape.
inline HPointer failErrno(int err, const std::string& path, const std::string& message) {
    return Export::decode(taskFailErrno(err, path, message));
}

/// Returns a new Task that fails with the IO error tuple `( tag, path, message )`, where `tag` is the one
/// `ioErrorTagFromErrorCode` gives `ec`, and ": " and `ec.message()` are added to the end of `message`. A GC point.
inline HPointer failErrorCode(const std::error_code& ec, const std::string& path, const std::string& message) {
    return Export::decode(taskFailErrorCode(ec, path, message));
}

} // namespace Eco::Kernel

#endif // ECO_KERNEL_TASK_BINDING_HPP
