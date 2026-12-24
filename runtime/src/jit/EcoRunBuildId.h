//===- EcoRunBuildId.h - The identity of the running eco-run binary -------===//
//
// An object file that `eco-run` compiled in one run can be reused in a later one
// only if the code that made it, and the code it will run with, are the same.
// This component names that code, so that a cache of such object files can tell.
//
// That code is in the executable and in any shared libraries it loads. So there
// are two names: `buildId` for the executable and `sharedLibraryIds` for the
// libraries.
//
// Both rest on the build ID, a string of bytes that the linker stores in an
// executable or a library to identify it. ELF files hold it in a note of type
// `NT_GNU_BUILD_ID`, and Mach-O files in an `LC_UUID` load command. This
// component assumes that files with different code have different IDs. Nothing
// here checks that.
//
// A file may have no build ID. For the executable the result is then empty, and
// a caller cannot tell it from another build that has none. For a library,
// `sharedLibraryIds` says what takes the place of the ID.
//
// Only Linux and macOS are supported. Elsewhere both results are empty. This
// header uses no LLVM types.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUN_BUILD_ID_H
#define ECO_RUN_BUILD_ID_H

#include <string>
#include <vector>

namespace eco::run {

/// Returns the build ID of the running executable in lowercase hexadecimal, or
/// an empty string if it has none or the platform is not supported.
///
/// The value is computed by the first call, and any thread may call this. The
/// reference stays valid until static objects are destroyed at exit.
const std::string &buildId();

/// Returns one line for each shared library loaded when this is first called,
/// in sorted order. Libraries loaded later are never added.
///
/// A line is `<path>:<build ID>`, with the ID in lowercase hexadecimal. For a
/// library without a build ID it is `<path>:none:<size>:<mtime>`, where the size
/// is in bytes and the modification time in nanoseconds since the epoch, or
/// `<path>:none` if the file cannot be examined. The path is the one the dynamic
/// loader reports. The size and time are those of the file at that path when this
/// is first called, which need not be the file that was loaded.
///
/// On Linux the vDSO, the library that the kernel maps into each process, is left
/// out. The result is empty if no other library is loaded, as in a static
/// executable, or if the platform is not supported.
///
/// Any thread may call this. The reference stays valid until static objects are
/// destroyed at exit.
const std::vector<std::string> &sharedLibraryIds();

} // namespace eco::run

#endif // ECO_RUN_BUILD_ID_H
