# The memory functions and malloc of a static musl host binary that lowers MLIR (eco, eco-run;
# plans/eco-run-jit-07-host-binary.md, master ruling M17). eco's own allocator replaces musl's
# malloc (plans/bundle-runtime-performance.md, B): MLIR/LLVM lowering allocates heavily. jemalloc
# by default (top-level ECO_MUSL_ECO_ALLOCATOR; benchmarks/lowering-mem-loop.md, M1): its whole
# archive plus eco_jemalloc_musl.cpp (its options, and musl's internal __libc_* allocator names).
# Or mimalloc's object. Either comes before libc.a on the link line, so its definitions win.
# LLVM libc's memory functions replace musl's the same way (D).
#
# With jemalloc, lld records why it extracted each archive member, and the link fails if one of
# musl's allocator members was among them (cmake/CheckNoMuslMalloc.cmake). Does nothing outside
# ECO_STATIC_MUSL: glibc builds keep glibc's malloc, macOS the system's.
include_guard(GLOBAL)
function(eco_link_musl_memfuncs_and_allocator target)
    if(NOT ECO_STATIC_MUSL)
        return()
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:eco-memfuncs-obj>)
    if(TARGET eco_jemalloc)
        target_sources(${target} PRIVATE
            ${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_jemalloc_musl.cpp)
        target_link_libraries(${target} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,eco_jemalloc>")
        set(_why ${CMAKE_CURRENT_BINARY_DIR}/${target}.why-extract.txt)
        target_link_options(${target} PRIVATE "LINKER:--why-extract=${_why}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DWHY_EXTRACT=${_why}
                    -P ${CMAKE_SOURCE_DIR}/cmake/CheckNoMuslMalloc.cmake
            VERBATIM)
    else()
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:mimalloc-obj>)
    endif()
endfunction()
