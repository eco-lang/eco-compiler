//===- JarWriter.h - Deterministic stored jar writer ------------------------===//
//
// A JVM can load a program from a jar, and this component writes jars whose bytes
// depend only on what is put in them. It also reads uncompressed jars back, so
// that the entries of one jar can be copied into another.
//
// A jar is a ZIP archive of named entries. One of them, `META-INF/MANIFEST.MF`,
// is the manifest: a text of `Name: value` attributes that say, among other
// things, which class to run. An entry is stored if the archive holds its bytes
// uncompressed. Only stored entries are written or read here.
//
// Three rules make the output reproducible. The manifest comes first and the
// other entries follow in the byte order of their names, whatever order they were
// added in. Every timestamp is the same fixed date. Nothing about the host is
// written: no permissions, extra fields or comments.
//
// In a ZIP archive a header precedes each entry's bytes, and a central directory
// at the end lists all entries again. The leading headers written here hold the
// size and CRC-32 checksum of the entry, not a promise that they follow the data,
// so a reader that takes the archive as a stream knows where a stored entry ends.
//
// ZIP64, the extension for large archives, is not supported. An archive has at
// most 65,535 entries, the manifest included, and about 4 GiB.
//
// The same entries can also be written as a directory tree, which a JVM accepts
// on its class path in place of a jar.
//
// Failures that this component detects are returned as an `Error`. It needs only
// the C++ standard library, so it has a CRC-32 of its own.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JARWRITER_H
#define ECO_JVM_JARWRITER_H

#include "ClassFile.h"

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eco::jvm {

/// Returns the CRC-32 that ZIP uses (the IEEE 802.3 polynomial, 0xEDB88320 in reflected form) of the `length` bytes at
/// `data`.
///
/// To checksum data in pieces, pass the result for the bytes before these as `crc`; 0 starts a new checksum. `data` may
/// be null if `length` is 0. The checksum of the ASCII text `123456789` is 0xCBF43926.
u32 crc32(const u8 *data, size_t length, u32 crc = 0);

/// A jar being put together: a manifest and a set of entries, which can be written as a jar or as a directory tree.
///
/// A new writer has no entries and a manifest that holds only its version. Entry paths are unique, do not begin with a
/// slash and have no `..` segment; `addEntry` refuses any other. Two writers given the same entries, in any order, and
/// the same attributes, first set in the same order, produce the same bytes. Writing changes nothing here, so one
/// writer can produce several outputs.
///
/// Every entry's bytes are kept in memory. A copy is independent of the original. A moved-from writer should only be
/// assigned to or destroyed.
class JarWriter {
public:
    /// Sets the attribute `name` in the manifest's main section, the part that describes the jar as a whole.
    ///
    /// Setting a name again replaces its value and keeps its place; attributes are written in the order first set. The
    /// attribute `Manifest-Version` is always written first, as 1.0, and a value given for it here is ignored without
    /// an error. Names are compared with regard to case, so `main-class` does not replace `Main-Class`.
    ///
    /// `name` must be a name that the manifest format allows, which is not empty, has no colon and is at most 70 bytes
    /// long. `name` and `value` must be valid UTF-8 without line breaks. None of this is checked.
    void setManifestAttribute(std::string_view name, std::string_view value);
    /// Sets the attribute `Main-Class`, the class that `java -jar` runs.
    ///
    /// `class_name` may be written with slashes (`eco/program/Main`) or with dots (`eco.program.Main`).
    void setMainClass(std::string_view class_name);
    /// Sets the attribute `Class-Path`, the other jars and directories to load classes from.
    ///
    /// `class_path` is a list of relative URLs separated by spaces, such as `eco-runtime.jar`.
    void setClassPath(std::string_view class_path);

    /// Adds an entry named `path` with the contents `data`.
    ///
    /// Fails, and adds nothing, in these cases:
    ///
    /// - `path` is empty, is longer than 65,535 bytes, contains a backslash, or has an empty, `.` or `..` segment. A
    ///   leading or trailing slash makes an empty segment, so directory entries are refused.
    /// - `path` is `META-INF/MANIFEST.MF`, which the writer produces itself.
    /// - An entry of that name exists already.
    /// - There are 65,534 entries already, which with the manifest is all an archive can hold.
    ///
    /// `path` must be UTF-8, which is not checked.
    Status addEntry(std::string_view path, std::vector<u8> data);
    /// Adds the class file `class_bytes` as the entry `<internal_name>.class`, and fails as `addEntry` does.
    ///
    /// `internal_name` is written with slashes, such as `eco/program/Main`.
    Status addClass(std::string_view internal_name, std::vector<u8> class_bytes);

    /// Returns the number of entries added, which leaves out the manifest.
    size_t entryCount() const { return entries.size(); }

    /// Returns the text of the manifest, as it is written to a jar or a directory.
    ///
    /// Lines end in CR LF. A line of more than 72 bytes is continued on lines that begin with a space, as the format
    /// requires, without cutting a UTF-8 character in two.
    std::string manifest() const;
    /// Returns the bytes of the jar, or an error if it would pass the limit of about 4 GiB.
    Result<std::vector<u8>> build() const;
    /// Writes the jar to the file `path`, as `writeFileAtomically` does.
    ///
    /// The jar is built in memory first, and if `build` fails nothing is written.
    Status writeFile(const std::string &path) const;
    /// Writes the manifest and every entry as files below the directory `dir`, which is created if it is missing.
    ///
    /// Each file is written as `writeFileAtomically` does, but the tree as a whole is not atomic: writing stops at the
    /// first failure, and the files already written stay. `dir` is not cleared first, so it may also hold files that
    /// are not entries of this jar. `dir` must not be empty, because an empty name stands for the root of the file
    /// system here.
    ///
    /// This fails if one entry's path is a parent directory in another's, such as `a` and `a/b`. `addEntry` accepts
    /// both, but `a` cannot be a file and a directory.
    Status writeToDirectory(const std::string &dir) const;

private:
    std::vector<std::pair<std::string, std::string>> manifest_attrs; ///< Name and value, in the order first set.
    std::map<std::string, std::vector<u8>> entries;                  ///< Contents by path, in the order of the jar.
};

/// The name and contents of one entry read from a jar.
struct JarEntry {
    std::string path;    ///< As stored in the jar, unchecked. The name of a directory ends in `/`.
    std::vector<u8> data;
};

/// Reads the jar at `path` and returns its entries in the order of its central directory, with the manifest and any
/// directory entries among them.
///
/// Every entry must be stored, as in the output of `JarWriter` or of `jar --create --no-compress`. The whole read
/// fails, with an error that names the file, if it cannot be opened, is found to be malformed, is split over several
/// disks or needs ZIP64, or if an entry is compressed, encrypted or does not match its CRC-32. A count of 65,535
/// entries is taken as a sign of ZIP64, so a jar that `JarWriter` filled to its limit is refused.
///
/// A failure of the system while the file is being read may be thrown by the standard library instead of returned.
/// Entry names are not checked: they may repeat, or point outside the jar.
Result<std::vector<JarEntry>> readStoredJar(const std::string &path);

/// Writes `bytes` to the file `path`, creating its parent directories and replacing a file that is already there.
///
/// The bytes go to the file `<path>.tmp`, which is then renamed, so a reader of `path` never sees a partly written
/// file. On failure the old file is untouched, but new directories and, after a failed write, the temporary file may
/// remain. A file that is already at `<path>.tmp` may be lost. The temporary name is always the same, so two writers of
/// one path must not run at the same time. The data is not flushed to the disk, so this gives no protection against a
/// crash of the system.
Status writeFileAtomically(const std::string &path, const std::vector<u8> &bytes);

} // namespace eco::jvm

#endif // ECO_JVM_JARWRITER_H
