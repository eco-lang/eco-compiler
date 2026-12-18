# Copies SOURCE (compiler/tests) to DEST (build-eco-tests/tests), minus the ;-list EXCLUDE of paths relative
# to SOURCE. Copies, not links: elm's module crawl would see linked modules twice. Run by eco-elm-tests.
cmake_minimum_required(VERSION 3.21)  # script mode: sets policies (CMP0057 IN_LIST); 3.21 for file(COPY_FILE)
file(REMOVE_RECURSE "${DEST}")
file(GLOB_RECURSE _files RELATIVE "${SOURCE}" "${SOURCE}/*")
foreach(f ${_files})
    if(NOT f IN_LIST EXCLUDE)
        get_filename_component(_dir "${DEST}/${f}" DIRECTORY)
        file(MAKE_DIRECTORY "${_dir}")
        file(COPY_FILE "${SOURCE}/${f}" "${DEST}/${f}")
    endif()
endforeach()
