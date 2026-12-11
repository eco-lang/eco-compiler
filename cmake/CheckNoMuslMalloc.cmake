# Fails if a link pulled musl's allocator out of libc.a. Run after the static musl link of `eco`
# when it uses jemalloc (compiler/CMakeLists.txt; runtime/src/codegen/eco_jemalloc_musl.cpp):
# jemalloc and the shim define every allocator entry point ahead of libc.a, so no libc.a member
# should be extracted for one, and none of musl's allocator members should be extracted at all.
# Otherwise the process runs two allocators, and a block one allocates may reach the other's free.
#
#   cmake -DWHY_EXTRACT=<file written by lld's --why-extract> -P CheckNoMuslMalloc.cmake
#
# lld writes one line per extracted archive member: reference <TAB> archive(member) <TAB> symbol.

cmake_minimum_required(VERSION 3.24)

if(NOT WHY_EXTRACT OR NOT EXISTS "${WHY_EXTRACT}")
    message(FATAL_ERROR "CheckNoMuslMalloc: no --why-extract file at '${WHY_EXTRACT}'")
endif()

file(STRINGS "${WHY_EXTRACT}" _lines)
set(_alloc_syms
    malloc calloc realloc free aligned_alloc posix_memalign memalign valloc malloc_usable_size
    __libc_malloc __libc_calloc __libc_realloc __libc_free __libc_malloc_impl
    __malloc_donate __malloc_alloc_meta)
# mallocng's and the simple allocator's members, which define no public name the link should need.
set(_alloc_member_re "libc\\.a\\((lite_malloc|malloc|donate|libc_calloc|aligned_alloc|malloc_usable_size)\\.l?o\\)")

set(_bad "")
foreach(_line IN LISTS _lines)
    string(REPLACE "\t" ";" _f "${_line}")
    list(LENGTH _f _n)
    if(NOT _n EQUAL 3)
        continue()
    endif()
    list(GET _f 1 _member)
    list(GET _f 2 _sym)
    if(NOT _member MATCHES "libc\\.a\\(")
        continue()
    endif()
    if(_sym IN_LIST _alloc_syms OR _member MATCHES "${_alloc_member_re}")
        string(APPEND _bad "  ${_line}\n")
    endif()
endforeach()

if(_bad)
    message(FATAL_ERROR
        "musl's allocator was linked next to jemalloc (extracted for these references):\n${_bad}"
        "Define the missing entry point in runtime/src/codegen/eco_jemalloc_musl.cpp.")
endif()
message(STATUS "CheckNoMuslMalloc: no musl allocator member in ${WHY_EXTRACT}")
