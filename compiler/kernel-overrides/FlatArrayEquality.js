/*
kind kernel
requires Elm.Kernel.JsArray
requires Elm.Kernel.Utils
package elm/core 1.0.5
*/
// eco/system's FlatArray is a JsArray, a plain JavaScript array, in a JS build. elm/core's
// `_Utils_eqHelp` walks `for...in` over the first operand's keys only, so it finds `[1]` equal to
// `[1, 2]`. eco's native `==` compares two arrays' lengths first (Utils.cpp, `Tag_Array`); this makes
// elm/core's JavaScript `==` do the same, and leaves the element walk to the function it replaces,
// which may be another override's wrapper. It requires elm/core's JsArray kernel, which FlatArray's
// JsArray module is over (plans/retire-jsarray2.md), so every program with an Array gets it too:
// elm/core's own JsArrays sit inside an Array after its length and shape, which `==` compares first,
// so its results there do not change. `_Utils_eq` and `_Utils_eqHelp` call
// `_Utils_eqHelp` by name, so arrays nested in other values go through it too. `_Utils_eqHelp(x, y,
// depth, stack)` has this contract in every elm/core 1.0.x release.
var _KernelOverride_flatArrayStockEqHelp = _Utils_eqHelp;
_Utils_eqHelp = function(x, y, depth, stack)
{
	if (Array.isArray(x) && (!Array.isArray(y) || x.length !== y.length))
	{
		return false;
	}
	return _KernelOverride_flatArrayStockEqHelp(x, y, depth, stack);
};
