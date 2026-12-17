# ----------------------------------------------------------------------------
# The one version string of eco and eco-run (plans/eco-run-jit-15-tooling-and-release.md, D9).
#
# Included once from the top-level CMakeLists.txt before any add_subdirectory(), so
# `eco --version` (compiler/CMakeLists.txt stamps it into Version_Build.elm) and
# `eco-run --version` (runtime/src/jit/EcoRun.cmake) print the same string.
#
# Sets:
#   ECO_VERSION_BASE         version.txt, stripped
#   ECO_VERSION_USER_FACING  ECO_VERSION_OVERRIDE when given; otherwise the base plus
#                            `-dev-<12-char commit hash>` (and `-dirty` when tracked files differ
#                            from HEAD) in a git checkout, or the bare base without one
#
# For tagged releases the release engineer passes `-DECO_VERSION_OVERRIDE=0.2.0` (or whatever the
# tag value is) and that is shipped verbatim.
# ----------------------------------------------------------------------------
include_guard(GLOBAL)

file(READ "${CMAKE_SOURCE_DIR}/version.txt" ECO_VERSION_BASE)
string(STRIP "${ECO_VERSION_BASE}" ECO_VERSION_BASE)

# The baseline must agree with version.txt, or plain compiles report a stale version.
file(READ "${CMAKE_SOURCE_DIR}/compiler/src-version/Compiler/Elm/Version_Build.elm"
     ECO_VERSION_BASELINE_SRC)
string(REGEX MATCH "userFacing =[ \n\r]+\"([^\"]*)\"" _eco_baseline_match "${ECO_VERSION_BASELINE_SRC}")
if(NOT CMAKE_MATCH_1 STREQUAL ECO_VERSION_BASE)
    message(FATAL_ERROR
        "compiler/src-version/Compiler/Elm/Version_Build.elm has userFacing \"${CMAKE_MATCH_1}\" "
        "but version.txt says \"${ECO_VERSION_BASE}\": update them together.")
endif()

if(ECO_VERSION_OVERRIDE)
    set(ECO_VERSION_USER_FACING "${ECO_VERSION_OVERRIDE}")
    message(STATUS "Eco version (override): ${ECO_VERSION_USER_FACING}")
else()
    execute_process(COMMAND git -C "${CMAKE_SOURCE_DIR}" rev-parse --short=12 HEAD
                    OUTPUT_VARIABLE ECO_GIT_HASH
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
    if(ECO_GIT_HASH)
        set(ECO_VERSION_USER_FACING "${ECO_VERSION_BASE}-dev-${ECO_GIT_HASH}")
        execute_process(COMMAND git -C "${CMAKE_SOURCE_DIR}" diff --quiet HEAD --
                        RESULT_VARIABLE ECO_GIT_DIRTY
                        ERROR_QUIET)
        if(ECO_GIT_DIRTY EQUAL 1)
            string(APPEND ECO_VERSION_USER_FACING "-dirty")
        endif()
    else()
        # Source tarball with no git history — ship the bare baseline so
        # the welcome banner still has a sensible value.
        set(ECO_VERSION_USER_FACING "${ECO_VERSION_BASE}")
    endif()
    message(STATUS "Eco version: ${ECO_VERSION_USER_FACING}")
endif()

set_property(DIRECTORY ${CMAKE_SOURCE_DIR} APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/version.txt"
    "${CMAKE_SOURCE_DIR}/compiler/src-version/Compiler/Elm/Version_Build.elm")
