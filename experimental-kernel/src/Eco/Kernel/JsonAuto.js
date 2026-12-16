/*

import Elm.Kernel.Json exposing (fail, wrap)

*/

// Json.Auto for the JavaScript backend: stubs (plans/json-value-native-representation.md step 5.3). The
// mapping needs the type the compiler knows at each use, which the JavaScript backend has no table of, so
// `decoder` always fails and `fromDynamic` gives one sentinel object for every value. The native kernel is
// src/eco-experimental/JsonAuto/JsonAutoExports.cpp.

function _JsonAuto_decoder(id) { return __Json_fail("Json.Auto is supported only in native builds"); }

function _JsonAuto_fromDynamic(d) { return __Json_wrap({ $eco: "Json.Auto.encode is supported only in native builds" }); }
