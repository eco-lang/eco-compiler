# A private, symbol-localised copy of LLVM libunwind for the GC stack walk of JIT hosts (HEAP_101,
# plans/eco-run-jit-08-jit-frame-walk.md). Its dynamic-FDE cache never sees the JIT's FDEs (they are
# registered with the public copy), so host-frame steps never run libunwind's linear FDE scan.
# Linux x86-64 only. Provides the INTERFACE target eco::private_unwind (empty elsewhere): link it into
# every executable that hosts the JIT, never into a library that such an executable whole-archives.
# StackUnwind.cpp finds the copy through weak references to its four renamed entry points.
if(TARGET eco_private_unwind)
    return()
endif()
add_library(eco_private_unwind INTERFACE)
add_library(eco::private_unwind ALIAS eco_private_unwind)
if(ECO_GLIBC_OUTPUT_RUNTIME)
    return()   # Stage D builds only archives for native outputs: no JIT host, no private copy
endif()
if(NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"))
    return()   # macOS: the system unwinder (the plan's step 11); Windows: unchanged (M31 U2)
endif()
# The archive: the very file eco::llvm_libunwind links when it is a .a (ECO_STATIC: static glibc,
# static musl), else the libunwind.a beside the .so it links (dev). Same build as the public copy,
# so unw_context_t and unw_cursor_t agree.
if(LLVM_LIBUNWIND_LIBRARY MATCHES "\\.a$")
    set(ECO_PRIVATE_UNWIND_ARCHIVE "${LLVM_LIBUNWIND_LIBRARY}")
else()
    set(ECO_PRIVATE_UNWIND_ARCHIVE "${LLVM_LIBUNWIND_LIBRARY_DIR}/libunwind.a")
endif()
get_filename_component(_eco_unw_prefix "${LLVM_LIBUNWIND_LIBRARY_DIR}" DIRECTORY)   # .../lib or .../lib/<triple>
find_program(ECO_PRIVATE_UNWIND_LLD NAMES ld.lld
    HINTS "${LLVM_INSTALL_PREFIX}/bin" "${_eco_unw_prefix}/../bin" "${_eco_unw_prefix}/bin")
find_program(ECO_PRIVATE_UNWIND_OBJCOPY NAMES llvm-objcopy
    HINTS "${LLVM_INSTALL_PREFIX}/bin" "${_eco_unw_prefix}/../bin" "${_eco_unw_prefix}/bin")
if(NOT EXISTS "${ECO_PRIVATE_UNWIND_ARCHIVE}" OR NOT ECO_PRIVATE_UNWIND_LLD OR NOT ECO_PRIVATE_UNWIND_OBJCOPY)
    message(FATAL_ERROR
        "HEAP_101: the JIT hosts need a private copy of LLVM libunwind, built from "
        "'${ECO_PRIVATE_UNWIND_ARCHIVE}' with ld.lld and llvm-objcopy "
        "(found: '${ECO_PRIVATE_UNWIND_LLD}', '${ECO_PRIVATE_UNWIND_OBJCOPY}'). Install the LLVM "
        "toolchain that provides libunwind.so (it builds libunwind.a with LLVM_ENABLE_RUNTIMES=libunwind; "
        "Debian: libunwind-<v>-dev, lld-<v>, llvm-<v>; Alpine: llvm-libunwind-static, lld, llvm), or "
        "set LLVM_INSTALL_PREFIX.")
endif()
message(STATUS "EcoPrivateUnwind: ${ECO_PRIVATE_UNWIND_ARCHIVE} (public: ${LLVM_LIBUNWIND_LIBRARY})")
set(ECO_PRIVATE_UNWIND_OBJECT "${CMAKE_BINARY_DIR}/runtime/eco_private_unwind.o")
# --remove-section=.group: `ld.lld -r` keeps libunwind's COMDAT groups, among them the static data of
# DwarfFDECache<LocalAddressSpace> (_buffer, _bufferUsed, _bufferEnd, _initialBuffer, _lock). A linker
# keeps one copy of each group signature, so in a link that also pulls the public libunwind.a
# (ECO_STATIC: static glibc, static musl) the private copy's cache could be merged with the public one,
# which holds the JIT's FDEs. With the groups removed their sections are ordinary sections of this
# object, and their symbols are made local below like every other: the copy's state is its own.
set(_eco_unw_flags --remove-section=.group)
foreach(f init_local step get_reg set_reg)
    # --keep-global-symbol takes the ORIGINAL name: llvm-objcopy applies it before the rename.
    list(APPEND _eco_unw_flags --redefine-sym "__unw_${f}=ecopu_${f}" --keep-global-symbol "__unw_${f}")
endforeach()
add_custom_command(
    OUTPUT "${ECO_PRIVATE_UNWIND_OBJECT}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/runtime"
    COMMAND "${ECO_PRIVATE_UNWIND_LLD}" -r --whole-archive "${ECO_PRIVATE_UNWIND_ARCHIVE}"
            -o "${CMAKE_BINARY_DIR}/runtime/eco_unw_all.o"
    COMMAND "${ECO_PRIVATE_UNWIND_OBJCOPY}" ${_eco_unw_flags}
            "${CMAKE_BINARY_DIR}/runtime/eco_unw_all.o" "${ECO_PRIVATE_UNWIND_OBJECT}"
    DEPENDS "${ECO_PRIVATE_UNWIND_ARCHIVE}"
    COMMENT "Building the private libunwind copy for the GC stack walk (HEAP_101)"
    VERBATIM)
add_custom_target(EcoPrivateUnwindObject DEPENDS "${ECO_PRIVATE_UNWIND_OBJECT}")
set_source_files_properties("${ECO_PRIVATE_UNWIND_OBJECT}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
target_sources(eco_private_unwind INTERFACE "${ECO_PRIVATE_UNWIND_OBJECT}")
add_dependencies(eco_private_unwind EcoPrivateUnwindObject)

# The copy exports exactly its four renamed entry points, has no COMDAT group, and links beside the
# static public archive (the static-glibc and musl link shape) without clashes. Run by `check`.
add_custom_target(check-private-unwind
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-private-unwind.sh
            ${ECO_PRIVATE_UNWIND_OBJECT} ${ECO_PRIVATE_UNWIND_ARCHIVE} ${CMAKE_C_COMPILER}
    DEPENDS EcoPrivateUnwindObject
    COMMENT "Checking the private libunwind copy (HEAP_101)"
    VERBATIM)
