//===- KernelHelpers.hpp - Shared helpers for Eco kernel C++ functions -----===//
//
// The kernels of the `eco/kernel` package do a few things again and again: read a String or a List of Strings, return
// a finished Task, and report a failure. This header has a short form for each. Kernels of `eco/system` use `toString`
// and `listToStringVector` too. Elm values go in and out mostly as the 64-bit words that `ExportHelpers.hpp` describes;
// `TaskBinding.hpp` has forms of most of the Task builders that return an `HPointer` instead.
//
// A Task made here is already finished: it holds the value it succeeds or fails with, and running it does nothing
// else. So a kernel that calls one of these after doing its IO has done the IO when it was called, not when its Task
// was run. The usual way to make work wait until the Task runs is to put it in the body of a binding (`makeBinding`, in
// `TaskBinding.hpp`). The body usually returns a finished Task.
//
// `taskFailIO`, `taskFailErrno` and `taskFailErrorCode` report a failure as an *IO error tuple*, the Elm value
// `( tag, path, message )`; `taskFailString` reports one as a plain String. The tag is an Int that classifies the
// failure, the path is that of the file concerned, if any, and the message is text for a person. It is a tuple and not
// a record so that it does not depend on the order in which the compiler lays out a record's fields. The Elm module
// `Eco.IO.Error` turns the tuple into its `IOError` type.
//
// A value is *boxed* here if it is a heap word or an embedded constant, and *raw* if it is the bits of an Int, a Float
// or a Char. A *GC point* is a call that may run a collection, which can move or free objects;
// `allocator/HeapHelpers.hpp` states the rules. The builders root what they hold themselves, but only their own copies:
// after a GC point, a caller's own `HPointer` or word may be stale unless the caller rooted it. The words returned are
// not rooted. The functions that touch the Elm heap are for the eco thread, the one that runs Elm code.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_KERNEL_HELPERS_H
#define ECO_KERNEL_HELPERS_H

#include "ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/StringOps.hpp"
#include "platform/Scheduler.hpp"
#include <cerrno>
#include <string>
#include <system_error>
#include <vector>

namespace Eco::Kernel {

using namespace Elm;
using namespace Elm::alloc;

/// Returns the text of the Elm String whose word is `val`, encoded as UTF-8. Never collects.
///
/// `val` must be a String. A lone surrogate in it becomes three bytes that are not valid UTF-8, as
/// `StringOps::toStdString` describes.
inline std::string toString(uint64_t val) {
    HPointer h = Export::decode(val);
    // `""` is an embedded constant, with no object to resolve.
    if (Elm::alloc::isEmptyString(h)) {
        return "";
    }
    void* ptr = Allocator::resolveFast(h);
    return StringOps::toStdString(ptr);
}

/// Returns the word of an Elm String holding the UTF-8 text `s`. A GC point unless `s` is empty.
///
/// Malformed UTF-8 is not reported. `allocStringFromUTF8` says what becomes of it, here and in the other functions
/// below that make a String.
inline uint64_t fromString(const std::string& s) {
    HPointer h = allocStringFromUTF8(s);
    return Export::encode(h);
}

/// Returns the word of a new Task that succeeds with `value`, which must be boxed. A GC point.
inline uint64_t taskSucceed(HPointer value) {
    HPointer task = Elm::Platform::Scheduler::instance().taskSucceed(value);
    return Export::encode(task);
}

/// Returns the word of a new Task that succeeds with the value whose word is `encodedValue`, which must be boxed. A GC
/// point.
inline uint64_t taskSucceedEncoded(uint64_t encodedValue) {
    return taskSucceed(Export::decode(encodedValue));
}

/// Returns the word of a new Task that succeeds with Unit. A GC point.
inline uint64_t taskSucceedUnit() {
    return taskSucceed(unit());
}

/// Returns the word of a new Task that fails with `error`, which must be boxed. A GC point.
inline uint64_t taskFail(HPointer error) {
    HPointer task = Elm::Platform::Scheduler::instance().taskFail(error);
    return Export::encode(task);
}

/// Returns the word of a new Task that fails with an Elm String holding the UTF-8 text `msg`. A GC point.
inline uint64_t taskFailString(const std::string& msg) {
    HPointer str = allocStringFromUTF8(msg);
    Elm::StackRootGuard guard(&str);
    return taskFail(str);
}

/// Returns the tag of an IO error tuple for the `errno` value `err`.
///
/// The tags, with the `IOError` constructor that each stands for, are:
///
/// - 1 `FileNotFound`: `ENOENT`
/// - 2 `PermissionDenied`: `EACCES`, `EPERM`
/// - 3 `NotADirectory`: `ENOTDIR`
/// - 4 `IsADirectory`: `EISDIR`
/// - 5 `AlreadyExists`: `EEXIST`
/// - 6 `NoSpaceLeft`: `ENOSPC`
/// - 7 `TooManyOpenFiles`: `EMFILE`, `ENFILE`
/// - 8 `BrokenPipe`: `EPIPE`
/// - 9 `BadFileDescriptor`: `EBADF`
/// - 0 `OtherIOError`: any other value
///
/// The numbers are agreed by hand with the Elm module `Eco.IO.Error`, where `decodeIOError` reads them and
/// `tagFromCode` gives them for error names, and with `ioErrorTag` in the JVM kernels' `Errno.java`. A
/// change here must be made there too, and in `ioErrorTagFromErrorCode` below.
inline int ioErrorTagFromErrno(int err) {
    switch (err) {
        case ENOENT: return 1;
        case EACCES:
        case EPERM:  return 2;
        case ENOTDIR: return 3;
        case EISDIR:  return 4;
        case EEXIST:  return 5;
        case ENOSPC:  return 6;
        case EMFILE:
        case ENFILE: return 7;
        case EPIPE:  return 8;
        case EBADF:  return 9;
        default:     return 0;
    }
}

/// Returns the word of a new Task that fails with the IO error tuple `( tag, path, message )`. A GC point.
///
/// `tag` should be one that `ioErrorTagFromErrno` lists, which is not checked; `Eco.IO.Error` reads any other as
/// `OtherIOError`. `path` and `message` are UTF-8, and `path` is empty if no file is concerned.
inline uint64_t taskFailIO(int tag, const std::string& path, const std::string& message) {
    HPointer pathStr = allocStringFromUTF8(path);
    Elm::StackRootGuard g1(&pathStr);
    HPointer msgStr = allocStringFromUTF8(message);
    Elm::StackRootGuard g2(&msgStr);
    HPointer tup = tuple3(unboxedInt(tag), boxed(pathStr), boxed(msgStr), 0x1);
    Elm::StackRootGuard g3(&tup);
    return taskFail(tup);
}

/// Returns the word of a new Task that fails with the IO error tuple for the `errno` value `err`, with `path` and
/// `message` as `taskFailIO` takes them. A GC point.
///
/// `message` is used as it is: unlike `taskFailErrorCode`, this adds no description of the error.
inline uint64_t taskFailErrno(int err, const std::string& path, const std::string& message) {
    return taskFailIO(ioErrorTagFromErrno(err), path, message);
}

/// Returns the tag of an IO error tuple for `ec`, one of those `ioErrorTagFromErrno` lists.
///
/// `ec` is compared with `std::errc` conditions, and its number is not read as an `errno` value. On Windows a code in
/// the system category holds a Win32 error number, which would mean something else as an `errno` value. How such a
/// code maps to a condition is up to the C++ library. A code that matches none of the conditions, one for success
/// included, gives 0.
inline int ioErrorTagFromErrorCode(const std::error_code& ec) {
    using std::errc;
    if (ec == errc::no_such_file_or_directory) return 1;
    if (ec == errc::permission_denied || ec == errc::operation_not_permitted) return 2;
    if (ec == errc::not_a_directory) return 3;
    if (ec == errc::is_a_directory) return 4;
    if (ec == errc::file_exists) return 5;
    if (ec == errc::no_space_on_device) return 6;
    if (ec == errc::too_many_files_open || ec == errc::too_many_files_open_in_system) return 7;
    if (ec == errc::broken_pipe) return 8;
    if (ec == errc::bad_file_descriptor) return 9;
    return 0;
}

/// Returns the word of a new Task that fails with the IO error tuple for `ec`, with `path` as `taskFailIO` takes it. A
/// GC point.
///
/// The tuple's message is `message`, then `": "`, then `ec.message()`. This suits the failures that `std::filesystem`
/// reports; `taskFailErrno` is for an `errno` value.
inline uint64_t taskFailErrorCode(const std::error_code& ec, const std::string& path,
                                  const std::string& message) {
    return taskFailIO(ioErrorTagFromErrorCode(ec), path, message + ": " + ec.message());
}

/// Returns the word of a new Task that succeeds with the Bool `b`. A GC point.
inline uint64_t taskSucceedBool(bool b) {
    return taskSucceed(b ? elmTrue() : elmFalse());
}

/// Returns the word of a new Task that succeeds with the Int `value`, held raw in the Task. A GC point.
inline uint64_t taskSucceedInt(int64_t value) {
    HPointer task = Elm::Platform::Scheduler::instance().taskSucceedKind(
        Elm::alloc::unboxedInt(value), 1);
    return Export::encode(task);
}

/// Returns the word of a new Task that succeeds with the Float `value`, held raw in the Task. A GC point.
inline uint64_t taskSucceedFloat(double value) {
    HPointer task = Elm::Platform::Scheduler::instance().taskSucceedKind(
        Elm::alloc::unboxedFloat(value), 2);
    return Export::encode(task);
}

/// Returns the word of a new Task that succeeds with an Elm String holding the UTF-8 text `s`. A GC point.
inline uint64_t taskSucceedString(const std::string& s) {
    HPointer str = allocStringFromUTF8(s);
    Elm::StackRootGuard guard(&str);
    return taskSucceed(str);
}

/// Returns the word of a new Task that succeeds with `Just` the UTF-8 text at `value`, or with `Nothing` if `value` is
/// null. A GC point.
///
/// A `value` that is not null must be NUL-terminated. It is not kept.
inline uint64_t taskSucceedMaybeString(const char* value) {
    if (value) {
        HPointer str = allocStringFromUTF8(std::string(value));
        Elm::StackRootGuard guard(&str);
        HPointer wrapped = just(boxed(str), true);
        return taskSucceed(wrapped);
    } else {
        return taskSucceed(nothing());
    }
}

/// Returns the word of a new Task that succeeds with the List of the UTF-8 texts in `items`, in order. A GC point.
inline uint64_t taskSucceedStringList(const std::vector<std::string>& items) {
    std::vector<HPointer> ptrs(items.size(), listNil());
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    // One range covers the whole buffer, so `ptrs` must not be resized while it is pushed. The mask is all ones
    // because no other mask makes slots past the 64th roots. The slots still to be filled hold a constant, which the
    // collector skips.
    rs.pushStackRootRange(ptrs.data(), ptrs.size(), ~0ULL);

    for (size_t i = 0; i < items.size(); ++i) {
        ptrs[i] = allocStringFromUTF8(items[i]);
    }

    rs.restoreStackRangePoint(saved);
    return taskSucceed(listFromPointers(ptrs));
}

/// Calls `visitor(element, isBoxed)` for each element of the Elm List whose word is `encodedList`, first to last.
///
/// `element` is an `Unboxable`. `isBoxed` is false if it holds a raw Int, Float or Char, without saying which. The
/// walk is a `ListCursor`, which does not survive a GC point, so `visitor` must not contain one. The walk itself never
/// collects.
template<typename F>
inline void forEachListElement(uint64_t encodedList, F&& visitor) {
    for (Elm::alloc::ListCursor c(Export::decode(encodedList)); !c.done();
         c.next()) {
        visitor(c.current(), c.currentKind() == 0);
    }
}

/// Returns the texts of the Elm List of Strings whose word is `encodedList`, in order, each as `toString` gives it.
/// Never collects.
///
/// The elements must be Strings, which is not checked.
inline std::vector<std::string> listToStringVector(uint64_t encodedList) {
    std::vector<std::string> result;
    forEachListElement(encodedList, [&](Unboxable head, bool /*is_boxed*/) {
        result.push_back(toString(Export::encode(head.p)));
    });
    return result;
}

} // namespace Eco::Kernel

#endif // ECO_KERNEL_HELPERS_H
