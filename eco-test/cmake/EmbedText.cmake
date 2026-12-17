# Writes a C++ header that holds a text file as a string constant, so that eco-test needs no file of its
# own at run time (its templates). Run as a script:
#
#   cmake -DINPUT=<file> -DOUTPUT=<header> -DNAME=<constant> -P EmbedText.cmake
#
# The constant is `inline constexpr const char <NAME>[]` in namespace Elm::EcoTest, written as a raw
# string literal; the input must not contain the delimiter `)ECO_TEST_EMBED"`.
file(READ "${INPUT}" _text)
string(FIND "${_text}" ")ECO_TEST_EMBED\"" _clash)
if(NOT _clash EQUAL -1)
    message(FATAL_ERROR "${INPUT} contains the raw string delimiter )ECO_TEST_EMBED\"")
endif()
set(_header "// Generated from ${INPUT} by eco-test/cmake/EmbedText.cmake. Do not edit.\n#pragma once\n\nnamespace Elm::EcoTest {\ninline constexpr const char ${NAME}[] = R\"ECO_TEST_EMBED(${_text})ECO_TEST_EMBED\";\n} // namespace Elm::EcoTest\n")
if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" _old)
    if(_old STREQUAL _header)
        return()
    endif()
endif()
file(WRITE "${OUTPUT}" "${_header}")
