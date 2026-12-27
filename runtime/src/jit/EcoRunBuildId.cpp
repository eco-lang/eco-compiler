//===- EcoRunBuildId.cpp - The identity of the running eco-run binary -----===//

#include "EcoRunBuildId.h"

#include "../platform/BuildIdNote.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#if defined(__linux__)
#include <link.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/stat.h>
#endif

namespace eco::run {

namespace {

/// Returns the line of `sharedLibraryIds` for a library that has no build ID.
///
/// The size and time are those of the file at `path` now, which need not be the
/// file that was loaded. `path` must not be null.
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

/// Builds the list that `sharedLibraryIds` returns.
std::vector<std::string> computeSharedLibraryIds() {
    // What the callback of the walk over the loaded objects keeps between calls.
    struct State {
        bool first = true;   // True until the main program, which comes first, has been skipped.
        uintptr_t vdso = 0;  // The address of the vDSO, or 0 if the kernel gave none.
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
            // The vDSO is recognised by its program headers, which are taken to lie in its first 4096 bytes.
            if (s.vdso && ph >= s.vdso && ph < s.vdso + 4096)
                return 0;
            const char *name = info->dlpi_name ? info->dlpi_name : "";
            const std::string id = platform::noteBuildId(info);
            s.lines.push_back(id.empty() ? noBuildIdLine(name) : std::string(name) + ":" + id);
            return 0;
        },
        &state);
    std::sort(state.lines.begin(), state.lines.end());
    return state.lines;
}

#elif defined(__APPLE__)

/// Builds the list that `sharedLibraryIds` returns, from every image but image 0.
std::vector<std::string> computeSharedLibraryIds() {
    std::vector<std::string> lines;
    const uint32_t n = _dyld_image_count();
    for (uint32_t i = 1; i < n; ++i) {
        const char *name = _dyld_get_image_name(i);
        if (!name)
            name = "";
        const std::string id = platform::imageUuid(_dyld_get_image_header(i));
        lines.push_back(id.empty() ? noBuildIdLine(name) : std::string(name) + ":" + id);
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

#else

/// Returns an empty list: this platform is not supported.
std::vector<std::string> computeSharedLibraryIds() { return {}; }

#endif

} // namespace

const std::string &buildId() {
    static const std::string id = platform::mainProgramBuildId();
    return id;
}

const std::vector<std::string> &sharedLibraryIds() {
    static const std::vector<std::string> ids = computeSharedLibraryIds();
    return ids;
}

} // namespace eco::run
