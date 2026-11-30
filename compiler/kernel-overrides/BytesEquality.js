/*
kind kernel
requires Elm.Kernel.Bytes
requires Elm.Kernel.Utils
package elm/core 1.0.5
*/
// elm/bytes represents Bytes as a DataView, which has no enumerable properties, so elm/core's
// `_Utils_eqHelp` (a `for...in` over the fields) finds any two Bytes equal. eco's native `==` compares
// Bytes by content (as eco/system's FNV.js hashes them); this makes elm/core's JavaScript `==` do the
// same. Each DataView is read through its own offset, since Bytes.Decode.bytes gives a window on a
// larger buffer. Everything else goes to the function this one replaces, which may be another
// override's wrapper (SeqDictEquality.js), so its name is this file's own. `_Utils_eq` and
// `_Utils_eqHelp` call `_Utils_eqHelp` by name, so Bytes nested in other values go through it too.
// `_Utils_eqHelp(x, y, depth, stack)` has this contract in every elm/core 1.0.x release.
var _KernelOverride_bytesStockEqHelp = _Utils_eqHelp;
_Utils_eqHelp = function(x, y, depth, stack)
{
	if (x instanceof DataView)
	{
		var n = x.byteLength;
		if (!(y instanceof DataView) || y.byteLength !== n)
		{
			return false;
		}
		for (var i = 0; i < n; i++)
		{
			if (x.getUint8(i) !== y.getUint8(i))
			{
				return false;
			}
		}
		return true;
	}
	return _KernelOverride_bytesStockEqHelp(x, y, depth, stack);
};
