//===- EcoRunBuildId.cpp - The identity of the running eco-run binary -----===//

#include "EcoRunBuildId.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <elf.h>
#include <link.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <sys/stat.h>
#endif

namespace eco::run {

namespace {

[[maybe_unused]] std::string toHex(const unsigned char *p, size_t n) {
    static const char hx[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t k = 0; k < n; ++k) {
        s += hx[p[k] >> 4];
        s += hx[p[k] & 15];
    }
    return s;
}

[[maybe_unused]] std::string noBuildIdLine(const char *path) {
#if defined(__linux__) || defined(__APPLE__)
    struct stat st;
    if (::stat(path, &st) != 0)
        return std::string(path) + ":none";
#if defined(__APPLE__)
    const int64_t mtimeNs = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    const int64_t mtimeNs = (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    return std::string(path) + ":none:" + std::to_string((long long)st.st_size) + ":" +
           std::to_string((long long)mtimeNs);
#else
    return std::string(path) + ":none";
#endif
}

#if defined(__linux__)

// The hex of the NT_GNU_BUILD_ID note among `info`'s PT_NOTE segments, or "".
std::string noteBuildId(const dl_phdr_info *info) {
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

std::string computeBuildId() {
    std::string id;
    dl_iterate_phdr(
        [](dl_phdr_info *info, size_t, void *data) {
            *static_cast<std::string *>(data) = noteBuildId(info);
            return 1;   // the first object is the main program
        },
        &id);
    return id;
}

std::vector<std::string> computeSharedLibraryIds() {
    struct State {
        bool first = true;
        uintptr_t vdso = 0;
        std::vector<std::string> lines;
    } state;
    state.vdso = (uintptr_t)getauxval(AT_SYSINFO_EHDR);
    dl_iterate_phdr(
        [](dl_phdr_info *info, size_t, void *data) {
            State &s = *static_cast<State *>(data);
            if (s.first) {
                s.first = false;
                return 0;
            }
            const uintptr_t ph = (uintptr_t)info->dlpi_phdr;
            if (s.vdso && ph >= s.vdso && ph < s.vdso + 4096)
                return 0;
            const char *name = info->dlpi_name ? info->dlpi_name : "";
            const std::string id = noteBuildId(info);
            s.lines.push_back(id.empty() ? noBuildIdLine(name) : std::string(name) + ":" + id);
            return 0;
        },
        &state);
    std::sort(state.lines.begin(), state.lines.end());
    return state.lines;
}

#elif defined(__APPLE__)

// The LC_UUID of the Mach-O image whose header is `h`, as hex, or "".
std::string imageUuid(const mach_header *h) {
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

std::string computeBuildId() { return imageUuid(_dyld_get_image_header(0)); }

std::vector<std::string> computeSharedLibraryIds() {
    std::vector<std::string> lines;
    const uint32_t n = _dyld_image_count();
    for (uint32_t i = 1; i < n; ++i) {
        const char *name = _dyld_get_image_name(i);
        if (!name)
            name = "";
        const std::string id = imageUuid(_dyld_get_image_header(i));
        lines.push_back(id.empty() ? noBuildIdLine(name) : std::string(name) + ":" + id);
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

#else

std::string computeBuildId() { return ""; }
std::vector<std::string> computeSharedLibraryIds() { return {}; }

#endif

} // namespace

const std::string &buildId() {
    static const std::string id = computeBuildId();
    return id;
}

const std::vector<std::string> &sharedLibraryIds() {
    static const std::vector<std::string> ids = computeSharedLibraryIds();
    return ids;
}

} // namespace eco::run
