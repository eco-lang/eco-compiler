/*
kind kernel
requires Elm.Kernel.JsArray
package elm/core 1.0.5
*/
// Adds `unsafeInsert` and `removeIndex` to elm/core's JsArray kernel, which does not define them: eco/system's
// JsArray module calls them for SeqDict's and Kv's trie nodes (plans/retire-jsarray2.md). The native backend
// has them as Elm_Kernel_JsArray_unsafeInsert and Elm_Kernel_JsArray_removeIndex (JsArrayExports.cpp). Each
// returns a new array, built in one pass; `unsafeInsert` puts `val` at `idx`, `removeIndex` leaves `idx` out.
// Derived from lamdera/containers' JsArray2 kernel (BSD-3-Clause, Copyright (c) 2018, Robin Heggelund Hansen);
// the licence is in system-kernel-cpp/README.md.
var _JsArray_unsafeInsert = F3(function(idx, val, arr) {
    var length = arr.length;
    var result = new Array(length + 1);
    for (var i = 0; i < idx; i++) {
        result[i] = arr[i];
    }
    result[idx] = val;
    for (var i = idx; i < length; i++) {
        result[i + 1] = arr[i];
    }
    return result;
});

var _JsArray_removeIndex = F2(function(idx, arr) {
    var length = arr.length;
    var result = new Array(length - 1);
    for (var i = 0; i < idx; i++) {
        result[i] = arr[i];
    }
    for (var i = idx + 1; i < length; i++) {
        result[i - 1] = arr[i];
    }
    return result;
});
