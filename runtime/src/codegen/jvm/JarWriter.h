//===- JarWriter.h - Deterministic stored jar writer ------------------------===//
//
// Writes a jar: a ZIP archive with STORED (uncompressed) entries and a
// META-INF/MANIFEST.MF first. Output is reproducible: entries are sorted by
// name, every timestamp is the fixed DOS time 1980-01-01 00:00:00, and no
// host-dependent field (permissions, extra fields, comments) is written. So
// the same classes always give the same bytes.
//
// Local headers carry the CRC-32 and sizes (no data descriptors), which
// java.util.zip.ZipInputStream needs for STORED entries. No ZIP64: more than
// 65,535 entries or an archive over 4 GiB is an error.
//
// The CRC is a std-only table implementation (crc32 below) so the library
// needs nothing from LLVM; it computes the same function as llvm::crc32.
//
// The same entries can also be written as a directory tree
// (writeToDirectory), for `java -cp <dir>`.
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

// CRC-32 of the ZIP/IEEE 802.3 polynomial (reflected 0xEDB88320), continuing from `crc` (0 to
// start). crc32("123456789") == 0xCBF43926.
u32 crc32(const u8 *data, size_t length, u32 crc = 0);

/**
 * Collects jar entries and writes them deterministically.
 */
class JarWriter {
public:
    // Sets a main-section manifest attribute (Manifest-Version is always written first, as 1.0).
    // Setting the same name again replaces the value. Attributes are written in the order first
    // set. Long lines are wrapped at 72 bytes as the manifest format requires.
    void setManifestAttribute(std::string_view name, std::string_view value);
    // Sets Main-Class. Accepts an internal name ("eco/program/Main") or a binary name.
    void setMainClass(std::string_view class_name);
    // Sets Class-Path (space-separated relative URLs, e.g. "eco-runtime.jar").
    void setClassPath(std::string_view class_path);

    // Adds an entry. Errors on a duplicate, an invalid path (empty, absolute, containing "..",
    // a backslash or an empty segment) or META-INF/MANIFEST.MF (written by the writer).
    Status addEntry(std::string_view path, std::vector<u8> data);
    // Adds a class file under "<internal_name>.class".
    Status addClass(std::string_view internal_name, std::vector<u8> class_bytes);

    // Number of entries added (the manifest excluded).
    size_t entryCount() const { return entries.size(); }

    // The manifest text that build() writes.
    std::string manifest() const;
    // The jar's bytes.
    Result<std::vector<u8>> build() const;
    // Writes the jar to `path` (through a temporary file renamed into place).
    Status writeFile(const std::string &path) const;
    // Writes every entry, manifest included, under directory `dir` (created if missing).
    Status writeToDirectory(const std::string &dir) const;

private:
    std::vector<std::pair<std::string, std::string>> manifest_attrs; // Main-section attributes.
    std::map<std::string, std::vector<u8>> entries;                  // Path -> contents, sorted.
};

/**
 * One entry of a jar read by readStoredJar.
 */
struct JarEntry {
    std::string path;    // Entry name as stored (directories end in '/').
    std::vector<u8> data; // Uncompressed contents.
};

// Reads every entry of the jar (ZIP) at `path`, in central-directory order. Only STORED entries
// are supported (JarWriter's output, or `jar --create --no-compress`): a compressed entry, a
// ZIP64 or multi-disk archive, an encrypted entry or a CRC-32 mismatch is an error naming the
// file. Used to bundle eco-runtime.jar into a program jar (E10).
Result<std::vector<JarEntry>> readStoredJar(const std::string &path);

// Writes `bytes` to `path` through a temporary file renamed into place, creating parent
// directories.
Status writeFileAtomically(const std::string &path, const std::vector<u8> &bytes);

} // namespace eco::jvm

#endif // ECO_JVM_JARWRITER_H
