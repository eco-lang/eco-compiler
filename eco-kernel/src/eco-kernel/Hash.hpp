//===- Hash.hpp - Hashes of Strings and of bytes, and the build's identity ===//
//
// Hashing a String in Elm means folding a function over its characters, which is a lot of work for a hash that a table
// needs at every lookup. This component does it in a C++ loop. It has two hashes of a String that give an Int, and a
// 128-bit content hash of a run of bytes, for naming or checking contents, which it can also take of a file. It also
// gives a string that identifies the running executable's build.
//
// The two String hashes run over the String's UTF-16 code units and differ in width.
//
// The *narrow* hash is in [0, 2^26) for every seed, so that two of them can be packed into one Int as `a * 2^26 + b`
// and stay below 2^52, where a native Int and a JS double are both exact. It is
//
//     h_0     = seed mod 2^26
//     h_{i+1} = (h_i * 33 + c_i + 7) mod 2^26
//
// over the code units c_i, with `mod` as Elm's `modBy`, whose result is never negative here.
//
// The *wide* hash uses all 64 bits of an Int, which makes collisions less likely. It is for choosing a bucket in a
// table, where any Int will do.
//
// Eco programs that run on JavaScript or the JVM do not call this code but a twin of it (`Eco/Kernel/Hash.js`,
// `eco.kernel.eco.Hash`), kept in step by hand. The narrow hash and the hash of bytes are the same on all three, for
// a seed that a JS number holds exactly. The wide hash is not: each of the three computes it differently, so a wide
// hash must not be stored for, or compared with, another host. The string that identifies the build is always
// empty in the twins.
//
// Nothing here allocates on the Elm heap, so on the thread that runs Elm code a call starts no collection, and the
// addresses passed in stay valid throughout it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_HASH_HPP
#define ECO_HASH_HPP

#include <cstdint>
#include <string>

namespace Eco {
namespace Kernel {
namespace Hash {

/// Returns the narrow hash of `str` from `seed`: the formula in the file comment, applied to each UTF-16 code unit of
/// `str` in order. The result is in [0, 2^26) for every `seed`, negative ones included.
///
/// `str` is the resolved address of an Elm String of any form, or null for the empty String, which hashes to
/// `seed mod 2^26`. It is only read, and only during the call.
int64_t stringWithSeed(void* str, int64_t seed);

/// Returns the wide hash of `str` from `seed`. The 64 bits are reinterpreted as a signed Int, so it may be negative.
///
/// It takes the step of 64-bit FNV-1a, an XOR and then a multiplication by the FNV prime, once for each UTF-16 code
/// unit of `str`. It is not standard FNV-1a, which steps over bytes and starts from 14695981039346656037: the state
/// here starts as 1469598103934665603 XOR `seed`.
///
/// `str` is as for `stringWithSeed`; null hashes to the starting state.
int64_t string64(void* str, int64_t seed);

/// Writes the 128-bit content hash of the `len` bytes at `data` to `out`, as 32 lowercase hex digits with no
/// terminating null character.
///
/// The hash is MurmurHash3_x86_128 with seed 0. Its four 32-bit lanes are written in order, h1 to h4, each as 8 digits
/// with the most significant first. It needs only 32-bit arithmetic, which is what lets JavaScript compute the same
/// digits. It is not a cryptographic hash. `data` may be null when `len` is 0.
void bytes128Hex(const uint8_t* data, uint64_t len, char out[32]);

/// Returns the `bytes128Hex` digits of the contents of the file at `path`, or the empty string if it cannot be read.
///
/// On Linux and macOS only a regular file is hashed, and it is mapped into memory, not copied. It must not be made
/// shorter during the call: reading a mapped page past the end of the file ends the process.
std::string fileHashHex(const std::string& path);

/// Returns a string that identifies the build of the running executable: its build ID in lowercase hex digits if the
/// linker stored one (`platform/BuildIdNote.hpp`), and otherwise `fileHashHex` of its file. It is the empty string if
/// there is no build ID and the file cannot be found or read. The two kinds may differ in length: a build ID is most
/// often 40 digits, and a hash is 32.
///
/// A change in the C++ runtime can change the executable without changing any Elm source, and a hash of the sources
/// would miss it. Both kinds see it, because the linker computes the build ID from its output. Neither covers the
/// shared libraries that the executable loads, and a tool that patches the executable after linking keeps the build ID.
/// When a JIT host runs an Elm program, the executable is the host.
///
/// The result is computed once. Reading a build ID does not open the file. Once a call has returned, later calls return
/// the same string, whatever has happened to the file since. The function may be called from any thread, and a call
/// made while another is computing the result waits for it. The reference is valid until the process's static objects
/// are destroyed at exit.
const std::string& executableHashHex();

} // namespace Hash
} // namespace Kernel
} // namespace Eco

#endif // ECO_HASH_HPP
