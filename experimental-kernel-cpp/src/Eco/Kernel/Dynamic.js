/*

import Elm.Kernel.Debug exposing (toString)
import Elm.Kernel.List exposing (Nil)
import Dynamic.Internal as Internal exposing (Witness)

*/

// Dynamic for the JavaScript backend: stubs (plans/dynamic.md). Dynamic needs the type the compiler knows at
// each use, which the JavaScript backend has no table of, so here no type is known: `isSupported` is false,
// so `Dynamic.to` returns `Err NotSupported`; every type is opaque, so `inspect` gives `SOpaque` and
// `describe` `TOpaque`; and a Dynamic is its value in an object without a `$` field, so elm/core's `==`
// compares the values, ignoring types. The native kernel is src/eco-experimental/Dynamic/DynamicExports.cpp.

var _Dynamic_isSupported = false;

function _Dynamic_from(v) { return { $dyn: v }; }

// Built with the constructor, never as a `{ $: ... }` literal: the field names differ between dev and prod.
function _Dynamic_witnessFor(u) { return __Internal_Witness(0); }

function _Dynamic_typeIdOf(d) { return 0; }

function _Dynamic_unsafeValue(d) { return d.$dyn; }

function _Dynamic_children(d) { return __List_Nil; }

var _Dynamic_childAt = F2(function(i, d) { return d; });

var _Dynamic_fieldIndex = F2(function(name, d) { return -1; });

function _Dynamic_ctorNameOf(d) { return ''; }

function _Dynamic_toString(d) { return __Debug_toString(d.$dyn); }

// 14 is the Opaque kind code (Dynamic.Internal.kOpaque).
function _Dynamic_typeKind(id) { return 14; }

function _Dynamic_typeName(id) { return '<unknown>'; }

function _Dynamic_typeArgs(id) { return __List_Nil; }

function _Dynamic_fieldNames(id) { return __List_Nil; }

function _Dynamic_fieldTypes(id) { return __List_Nil; }

function _Dynamic_ctorNames(id) { return __List_Nil; }

var _Dynamic_ctorArgs = F2(function(id, ctor) { return __List_Nil; });

function _Dynamic_functionArgs(id) { return __List_Nil; }
