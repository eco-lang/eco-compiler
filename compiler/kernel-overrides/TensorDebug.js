/*
kind kernel
requires Elm.Kernel.Debug
requires Eco.Kernel.Tensor
package elm/core 1.0.5
*/
// eco/experimental's Tensor is, in a JavaScript build, the object { $: 'Tensor_elm_builtin', a: dtype, b: rank,
// c: shape, d: data } (experimental-kernel/src/Eco/Kernel/Tensor.js). eco's native and JVM Debug.toString
// print a tensor in the Tensor form, `<tensor F64 [2,2] [1,2,3,4]>` (RuntimeExports.cpp print_tensor,
// ElmTensor.render; plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, Design 7); this makes
// elm/core's development-build printer do the same: the element type's constructor name, the shape and the
// elements row-major as Elm prints a list, each Float as JS prints a number (an F32 element widened first),
// an I64 element's BigInt in decimal, a Boolean element True or False. elm/core's printer calls
// `_Debug_toAnsiString` by name, so a tensor nested in other values comes through here too. Override bodies
// share one scope, so the saved function has its own name; with HashedDebug.js (applied first, by file
// name) the two wrappers chain, and a Hashed holding a tensor prints through both. Production builds print
// '<internals>' for every value, so only `_Debug_toAnsiString` needs changing. `_Debug_toAnsiString(ansi,
// value)` has this contract in every elm/core 1.0.x release.
var _KernelOverride_tensorStockToAnsiString = _Debug_toAnsiString;
_Debug_toAnsiString = function(ansi, value)
{
	if (typeof value === 'object' && value !== null && value.$ === 'Tensor_elm_builtin')
	{
		var names = ['F64', 'F32', 'I64', 'I32', 'U8', 'Boolean'];
		var elems = [];
		for (var i = 0; i < value.d.length; i++)
		{
			var x = value.d[i];
			elems.push(value.a === 5 ? (x ? 'True' : 'False') : '' + x);
		}
		return '<tensor ' + names[value.a] + ' [' + value.c.join(',') + '] [' + elems.join(',') + ']>';
	}
	return _KernelOverride_tensorStockToAnsiString(ansi, value);
};
