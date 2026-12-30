// The linker can store a build ID in an executable or a library: a string of bytes that identifies its contents. This
// component reads that ID from a file that the process has loaded, from memory and without opening the file.
//
// ELF files hold the ID in a note of type `NT_GNU_BUILD_ID`, and Mach-O files in an `LC_UUID` load command. A file may
// have none. `mainProgramBuildId` reads the ID of the running executable on every platform. `noteBuildId` (Linux) and
// `imageUuid` (macOS) read that of any loaded file, given what the dynamic loader says about it.
//
// Everything is `inline`, because two libraries that do not link each other use this header: the driver of `eco-run`
// (`EcoRunBuildId.cpp`) and the Hash kernel of `eco/kernel` (`Hash.cpp`).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(__linux__)
#include <cstring>
#include <elf.h>
#include <link.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

namespace eco::platform {

/// Returns the `n` bytes at `p` as `2 * n` lowercase hexadecimal digits.
inline std::string toHex(const unsigned char *p, size_t n) {
    static const char hx[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t k = 0; k < n; ++k) {
        s += hx[p[k] >> 4];
        s += hx[p[k] & 15];
    }
    return s;
}

#if defined(__linux__)

/// Returns the build ID of the loaded object `info` in lowercase hexadecimal, or
/// an empty string if it has none. The notes are read from the object's mapped
/// segments, not from its file. `info` must not be null.
inline std::string noteBuildId(const dl_phdr_info *info) {
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE)
            continue;
        const char *p = reinterpret_cast<const char *>(info->dlpi_addr + ph.p_vaddr);
        const char *end = p + ph.p_memsz;
        while (p + sizeof(ElfW(Nhdr)) <= end) {
            auto *n = reinterpret_cast<const ElfW(Nhdr) *>(p);
            const char *name = p + sizeof(ElfW(Nhdr));
            const char *desc = name + ((n->n_namesz + 3) & ~3u);
            if (desc > end || desc + n->n_descsz > end)
                break;
            if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0)
                return toHex(reinterpret_cast<const unsigned char *>(desc), n->n_descsz);
            p = desc + ((n->n_descsz + 3) & ~3u);
        }
    }
    return "";
}

#elif defined(__APPLE__)

/// Returns the `LC_UUID` of the loaded Mach-O image with header `h` in lowercase
/// hexadecimal, or an empty string if it has none, is not a 64-bit image, or `h`
/// is null.
inline std::string imageUuid(const mach_header *h) {
    if (!h || h->magic != MH_MAGIC_64)
        return "";
    auto *hdr = reinterpret_cast<const mach_header_64 *>(h);
    const char *p = reinterpret_cast<const char *>(hdr) + sizeof(mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; ++i) {
        auto *lc = reinterpret_cast<const load_command *>(p);
        if (lc->cmd == LC_UUID) {
            auto *u = reinterpret_cast<const uuid_command *>(lc);
            return toHex(u->uuid, sizeof u->uuid);
        }
        p += lc->cmdsize;
    }
    return "";
}

#endif

/// Returns the build ID of the running executable in lowercase hexadecimal, or an empty string if it has none or the
/// platform is neither Linux nor macOS. On macOS image 0 is taken to be the main program. The ID is read again by each
/// call.
inline std::string mainProgramBuildId() {
#if defined(__linux__)
    std::string id;
    dl_iterate_phdr(
        [](dl_phdr_info *info, size_t, void *data) {
            *static_cast<std::string *>(data) = noteBuildId(info);
            return 1;   // Stops the walk: the first object is the main program.
        },
        &id);
    return id;
#elif defined(__APPLE__)
    return imageUuid(_dyld_get_image_header(0));
#else
    return "";
#endif
}

} // namespace eco::platform
