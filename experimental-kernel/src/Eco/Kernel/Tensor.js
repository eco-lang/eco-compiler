/*

import Elm.Kernel.List exposing (Nil, fromArray, toArray)
import Maybe exposing (Just, Nothing)

*/

// Tensor for the JavaScript backend (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md). The
// native kernel is src/eco-experimental/Tensor/TensorExports.cpp, the JVM one
// jvm/src/eco/kernel/experimental/Tensor.java; all three compute the same bits (Design 3: the conversion
// table, each element type's arithmetic, and the row-major, left-to-right order of reductions and matmul).
//
// A tensor is `{ $: 'Tensor_elm_builtin', a: dtype, b: rank, c: shape, d: data }` (Design 6): the dtype code
// (F64 0, F32 1, I64 2, I32 3, U8 4, Boolean 5), the rank, the shape as a JS array of numbers, and the
// elements, row-major, in a typed array of exactly the element count: Float64Array, Float32Array,
// BigInt64Array (stores wrap modulo 2^64 as natively; an element reaches Elm as Number(x), exact up to
// 2^53 as every Elm Int on JS), Int32Array, Uint8Array (U8 and Boolean). Data arrays are never written after
// the tensor is made, so `Tensor.Math` shares linear-algebra's Float64Array without copying.
//
// elm/core's `==` needs no override: `_Utils_eqHelp` walks the keys in insertion order, `$`, dtype, rank,
// shape, data, and stops at the first difference, so two shapes it compares have one length and two data
// arrays one count; numbers and BigInts compare with `===` (NaN unequal, -0 equal to 0). `_Tensor_make` must
// therefore always build the object literal with exactly this key order. compiler/kernel-overrides/
// TensorDebug.js prints a tensor in `Debug.toString`.
//
// Validation lives in Tensor.elm; the arguments here are already checked. The crashes the API decides throw
// an Error with the messages of Design 2.

function _Tensor_make(dtype, shape, data)
{
	return { $: 'Tensor_elm_builtin', a: dtype, b: shape.length, c: shape, d: data };
}

var _Tensor_names = ['F64', 'F32', 'I64', 'I32', 'U8', 'Boolean'];

function _Tensor_count(shape)
{
	var n = 1;
	for (var i = 0; i < shape.length; i++) n *= shape[i];
	return n;
}

function _Tensor_alloc(dtype, n)
{
	switch (dtype)
	{
		case 0: return new Float64Array(n);
		case 1: return new Float32Array(n);
		case 2: return new BigInt64Array(n);
		case 3: return new Int32Array(n);
		default: return new Uint8Array(n);
	}
}

function _Tensor_shapeText(shape)
{
	return '[' + shape.join(',') + ']';
}

function _Tensor_crash(msg)
{
	throw new Error(msg);
}

// ---- The conversion table (Design 3)

// A Float into an I64 element: NaN 0, truncated, clamped to [-2^63, 2^63 - 1].
function _Tensor_i64FromFloat(x)
{
	if (x !== x) return BigInt(0);
	if (x >= 9223372036854775808) return BigInt('9223372036854775807');
	if (x < -9223372036854775808) return BigInt('-9223372036854775808');
	return BigInt(Math.trunc(x));
}

// The Float `x` as stored into an element of `dtype` (the typed array does ToInt32 and ToUint8 itself).
function _Tensor_store(dtype, data, i, x)
{
	switch (dtype)
	{
		case 2: data[i] = _Tensor_i64FromFloat(x); break;
		case 5: data[i] = (x === 0 || x !== x) ? 0 : 1; break;
		default: data[i] = x; break;
	}
}

// The Int `x` (a JS number) as stored: I64 exact, I32 and U8 wrap, floats round, Boolean 1 unless 0.
function _Tensor_storeInt(dtype, data, i, x)
{
	switch (dtype)
	{
		case 2: data[i] = BigInt(x); break;
		case 5: data[i] = x === 0 ? 0 : 1; break;
		default: data[i] = x; break;
	}
}

// Element `i` read as a Float.
function _Tensor_read(dtype, data, i)
{
	return dtype === 2 ? Number(data[i]) : data[i];
}

// Element `i` read as an Int, as by `cast I64`.
function _Tensor_readInt(dtype, data, i)
{
	return dtype === 2 ? Number(data[i]) : Number(_Tensor_i64FromFloat(data[i]));
}

// ---- Element arithmetic

// `x op y` in the arithmetic of `dtype` (not Boolean), as the value to store: F64 and F32 in double (the
// Float32Array store rounds), I64 on BigInts (the store wraps), I32 and U8 on numbers (the store wraps;
// Math.imul for an exact I32 product). Integer division truncates, x / 0 is 0.
function _Tensor_arith(op, dtype, x, y)
{
	if (dtype === 2)
	{
		switch (op)
		{
			case 0: return x + y;
			case 1: return x - y;
			case 2: return x * y;
			default: return y === BigInt(0) ? BigInt(0) : x / y;
		}
	}
	if (dtype <= 1)
	{
		switch (op)
		{
			case 0: return x + y;
			case 1: return x - y;
			case 2: return x * y;
			default: return x / y;
		}
	}
	switch (op)
	{
		case 0: return x + y;
		case 1: return x - y;
		case 2: return dtype === 3 ? Math.imul(x, y) : x * y;
		default: return y === 0 ? 0 : Math.trunc(x / y);
	}
}

var _Tensor_opNames = ['add', 'sub', 'mul', 'div'];

function _Tensor_checkArith(name, a, b)
{
	if (a.a !== b.a)
	{
		_Tensor_crash('Tensor.' + name + ': dtypes ' + _Tensor_names[a.a] + ' and ' + _Tensor_names[b.a] + ' differ');
	}
	if (a.a === 5)
	{
		_Tensor_crash('Tensor.' + name + ': Boolean tensors have no arithmetic');
	}
}

function _Tensor_checkSize(name, shape)
{
	var n = _Tensor_count(shape);
	if (n > 2147483639)
	{
		_Tensor_crash('Tensor.' + name + ': the result would have ' + n + ' elements, more than 2147483639');
	}
}

function _Tensor_binary(op, a, b)
{
	var name = _Tensor_opNames[op];
	_Tensor_checkArith(name, a, b);
	var sa = a.c, sb = b.c;
	var r = Math.max(sa.length, sb.length);
	var so = new Array(r);
	for (var k = 0; k < r; k++)
	{
		var da = k < sa.length ? sa[sa.length - 1 - k] : 1;
		var db = k < sb.length ? sb[sb.length - 1 - k] : 1;
		var d;
		if (da === db) d = da;
		else if (da === 1) d = db;
		else if (db === 1) d = da;
		else _Tensor_crash('Tensor.' + name + ': shapes ' + _Tensor_shapeText(sa) + ' and ' + _Tensor_shapeText(sb) + ' do not broadcast');
		so[r - 1 - k] = d;
	}
	_Tensor_checkSize(name, so);
	var n = _Tensor_count(so);
	var dt = a.a;
	var out = _Tensor_alloc(dt, n);
	var stA = _Tensor_strides(sa, so), stB = _Tensor_strides(sb, so);
	var idx = new Array(r).fill(0);
	var ia = 0, ib = 0;
	for (var i = 0; i < n; i++)
	{
		out[i] = _Tensor_arith(op, dt, a.d[ia], b.d[ib]);
		for (var k = r - 1; k >= 0; k--)
		{
			if (++idx[k] < so[k])
			{
				ia += stA[k];
				ib += stB[k];
				break;
			}
			ia -= stA[k] * (so[k] - 1);
			ib -= stB[k] * (so[k] - 1);
			idx[k] = 0;
		}
	}
	return _Tensor_make(dt, so, out);
}

// The strides of an operand of shape `s` broadcast to `so` (0 where `s` has 1 or no dimension).
function _Tensor_strides(s, so)
{
	var st = new Array(so.length);
	var stride = 1;
	for (var k = 0; k < so.length; k++)
	{
		var o = so.length - 1 - k;
		if (k < s.length)
		{
			var d = s[s.length - 1 - k];
			st[o] = (d === 1 && so[o] !== 1) ? 0 : stride;
			stride *= d;
		}
		else
		{
			st[o] = 0;
		}
	}
	return st;
}

// ---- Construction

var _Tensor_fromList = F3(function(dtype, shapeList, xs)
{
	var shape = __List_toArray(shapeList);
	var arr = __List_toArray(xs);
	var data = _Tensor_alloc(dtype, arr.length);
	for (var i = 0; i < arr.length; i++) _Tensor_store(dtype, data, i, arr[i]);
	return _Tensor_make(dtype, shape, data);
});

var _Tensor_fromIntList = F3(function(dtype, shapeList, xs)
{
	var shape = __List_toArray(shapeList);
	var arr = __List_toArray(xs);
	var data = _Tensor_alloc(dtype, arr.length);
	for (var i = 0; i < arr.length; i++) _Tensor_storeInt(dtype, data, i, arr[i]);
	return _Tensor_make(dtype, shape, data);
});

var _Tensor_fill = F3(function(dtype, shapeList, x)
{
	var shape = __List_toArray(shapeList);
	var n = _Tensor_count(shape);
	var data = _Tensor_alloc(dtype, n);
	for (var i = 0; i < n; i++) _Tensor_store(dtype, data, i, x);
	return _Tensor_make(dtype, shape, data);
});

var _Tensor_range = F3(function(start, step, count)
{
	var data = new Float64Array(count);
	for (var i = 0; i < count; i++) data[i] = start + i * step;
	return _Tensor_make(0, [count], data);
});

// ---- Inspection

function _Tensor_shape(t) { return __List_fromArray(t.c.slice()); }

function _Tensor_dtype(t) { return t.a; }

function _Tensor_size(t) { return t.d.length; }

var _Tensor_getFlat = F2(function(i, t) { return _Tensor_read(t.a, t.d, i); });

function _Tensor_toList(t)
{
	var n = t.d.length;
	var arr = new Array(n);
	for (var i = 0; i < n; i++) arr[i] = _Tensor_read(t.a, t.d, i);
	return __List_fromArray(arr);
}

function _Tensor_toIntList(t)
{
	var n = t.d.length;
	var arr = new Array(n);
	for (var i = 0; i < n; i++) arr[i] = _Tensor_readInt(t.a, t.d, i);
	return __List_fromArray(arr);
}

// ---- Element-wise

var _Tensor_add = F2(function(a, b) { return _Tensor_binary(0, a, b); });
var _Tensor_sub = F2(function(a, b) { return _Tensor_binary(1, a, b); });
var _Tensor_mul = F2(function(a, b) { return _Tensor_binary(2, a, b); });
var _Tensor_div = F2(function(a, b) { return _Tensor_binary(3, a, b); });

var _Tensor_map = F2(function(f, t)
{
	var n = t.d.length;
	var data = _Tensor_alloc(t.a, n);
	for (var i = 0; i < n; i++) _Tensor_store(t.a, data, i, f(_Tensor_read(t.a, t.d, i)));
	return _Tensor_make(t.a, t.c.slice(), data);
});

var _Tensor_cast = F2(function(to, t)
{
	var n = t.d.length;
	var data = _Tensor_alloc(to, n);
	for (var i = 0; i < n; i++)
	{
		if (t.a === 2)
		{
			// From I64: the exact integer, as natively's writeFromI64.
			var v = t.d[i];
			switch (to)
			{
				case 2: data[i] = v; break;
				case 3: data[i] = Number(BigInt.asIntN(32, v)); break;
				case 4: data[i] = Number(BigInt.asUintN(8, v)); break;
				case 5: data[i] = v === BigInt(0) ? 0 : 1; break;
				default: data[i] = Number(v); break;
			}
		}
		else
		{
			_Tensor_store(to, data, i, t.d[i]);
		}
	}
	return _Tensor_make(to, t.c.slice(), data);
});

// ---- Shapes

var _Tensor_reshape = F2(function(shapeList, t)
{
	return _Tensor_make(t.a, __List_toArray(shapeList), t.d.slice());
});

function _Tensor_transpose(t)
{
	var s = t.c, r = s.length, n = t.d.length;
	var rs = s.slice().reverse();
	var data = _Tensor_alloc(t.a, n);
	if (r <= 1)
	{
		data.set(t.d);
		return _Tensor_make(t.a, rs, data);
	}
	// dstStride[r-1-d] is the destination stride of source dimension d.
	var dstStride = new Array(r);
	var st = 1;
	for (var k = 0; k < r; k++)
	{
		dstStride[r - 1 - k] = st;
		st *= s[k];
	}
	var idx = new Array(r).fill(0);
	var off = 0;
	for (var i = 0; i < n; i++)
	{
		data[off] = t.d[i];
		for (var d = r - 1; d >= 0; d--)
		{
			var sd = dstStride[r - 1 - d];
			if (++idx[d] < s[d])
			{
				off += sd;
				break;
			}
			off -= sd * (s[d] - 1);
			idx[d] = 0;
		}
	}
	return _Tensor_make(t.a, rs, data);
}

var _Tensor_slice = F3(function(startsList, endsList, t)
{
	var s = t.c, r = s.length;
	var st = __List_toArray(startsList), en = __List_toArray(endsList);
	var start = new Array(r), end = new Array(r), rs = new Array(r);
	for (var d = 0; d < r; d++)
	{
		start[d] = d < st.length ? st[d] : 0;
		end[d] = d < en.length ? en[d] : s[d];
		rs[d] = end[d] - start[d];
	}
	var n = _Tensor_count(rs);
	var data = _Tensor_alloc(t.a, n);
	if (n === 0) return _Tensor_make(t.a, rs, data);
	if (r === 0)
	{
		data[0] = t.d[0];
		return _Tensor_make(t.a, rs, data);
	}
	var srcStride = new Array(r);
	var sst = 1;
	for (var d = r - 1; d >= 0; d--)
	{
		srcStride[d] = sst;
		sst *= s[d];
	}
	var run = rs[r - 1], rows = n / run;
	var idx = new Array(r).fill(0);
	var o = 0;
	for (var row = 0; row < rows; row++)
	{
		var off = 0;
		for (var d = 0; d < r; d++) off += (start[d] + idx[d]) * srcStride[d];
		for (var j = 0; j < run; j++) data[o++] = t.d[off + j];
		for (var d = r - 2; d >= 0; d--)
		{
			if (++idx[d] < rs[d]) break;
			idx[d] = 0;
		}
	}
	return _Tensor_make(t.a, rs, data);
});

var _Tensor_concat = F2(function(axis, list)
{
	var ts = __List_toArray(list);
	var first = ts[0];
	var rs = first.c.slice();
	var total = 0;
	for (var k = 0; k < ts.length; k++) total += ts[k].c[axis];
	rs[axis] = total;
	var outer = 1, inner = 1;
	for (var d = 0; d < axis; d++) outer *= rs[d];
	for (var d = axis + 1; d < rs.length; d++) inner *= rs[d];
	var data = _Tensor_alloc(first.a, _Tensor_count(rs));
	var row = total * inner;
	var offset = 0;
	for (var k = 0; k < ts.length; k++)
	{
		var block = ts[k].c[axis] * inner;
		for (var o = 0; o < outer; o++)
		{
			for (var j = 0; j < block; j++) data[o * row + offset + j] = ts[k].d[o * block + j];
		}
		offset += block;
	}
	return _Tensor_make(first.a, rs, data);
});

// ---- Reductions (row-major, left to right, from the first element)

function _Tensor_sumOf(t)
{
	var n = t.d.length;
	if (n === 0) return 0;
	var acc = _Tensor_read(t.a, t.d, 0);
	for (var i = 1; i < n; i++) acc = acc + _Tensor_read(t.a, t.d, i);
	return acc;
}

function _Tensor_sum(t)
{
	if (t.a === 5) _Tensor_crash('Tensor.sum: Boolean tensors have no arithmetic');
	return _Tensor_sumOf(t);
}

function _Tensor_mean(t)
{
	if (t.a === 5) _Tensor_crash('Tensor.mean: Boolean tensors have no arithmetic');
	return _Tensor_sumOf(t) / t.d.length;
}

function _Tensor_argmax(t)
{
	var n = t.d.length;
	var best = 0;
	var bv = _Tensor_read(t.a, t.d, 0);
	if (bv !== bv) return 0;
	for (var i = 1; i < n; i++)
	{
		var v = _Tensor_read(t.a, t.d, i);
		if (v !== v) return i;
		if (v > bv)
		{
			bv = v;
			best = i;
		}
	}
	return best;
}

function _Tensor_max(t) { return _Tensor_read(t.a, t.d, _Tensor_argmax(t)); }

// ---- Linear algebra

// The element type's arithmetic as stored: one element of a scratch array of `dtype` does the rounding
// (F32) or the wrapping (I64, I32, U8) after each operation, as natively.
function _Tensor_cell(dtype) { return _Tensor_alloc(dtype, 1); }

var _Tensor_matmul = F2(function(a, b)
{
	_Tensor_checkArith('matmul', a, b);
	var sa = a.c, sb = b.c;
	if (sa.length !== 2 || sb.length !== 2 || sa[1] !== sb[0])
	{
		_Tensor_crash('Tensor.matmul: shapes ' + _Tensor_shapeText(sa) + ' and ' + _Tensor_shapeText(sb) + ' do not match');
	}
	var m = sa[0], k = sa[1], n = sb[1], dt = a.a;
	_Tensor_checkSize('matmul', [m, n]);
	var out = _Tensor_alloc(dt, m * n);
	var cell = _Tensor_cell(dt), prod = _Tensor_cell(dt);
	for (var i = 0; i < m; i++)
	{
		for (var j = 0; j < n; j++)
		{
			if (k === 0)
			{
				_Tensor_storeInt(dt, out, i * n + j, 0);
				continue;
			}
			cell[0] = _Tensor_arith(2, dt, a.d[i * k], b.d[j]);
			for (var p = 1; p < k; p++)
			{
				prod[0] = _Tensor_arith(2, dt, a.d[i * k + p], b.d[p * n + j]);
				cell[0] = _Tensor_arith(0, dt, cell[0], prod[0]);
			}
			out[i * n + j] = cell[0];
		}
	}
	return _Tensor_make(dt, [m, n], out);
});

var _Tensor_dot = F2(function(a, b)
{
	_Tensor_checkArith('dot', a, b);
	var sa = a.c, sb = b.c;
	if (sa.length !== 1 || sb.length !== 1 || sa[0] !== sb[0])
	{
		_Tensor_crash('Tensor.dot: shapes ' + _Tensor_shapeText(sa) + ' and ' + _Tensor_shapeText(sb) + ' do not match');
	}
	var n = sa[0], dt = a.a;
	if (n === 0) return 0;
	var cell = _Tensor_cell(dt), prod = _Tensor_cell(dt);
	cell[0] = _Tensor_arith(2, dt, a.d[0], b.d[0]);
	for (var p = 1; p < n; p++)
	{
		prod[0] = _Tensor_arith(2, dt, a.d[p], b.d[p]);
		cell[0] = _Tensor_arith(0, dt, cell[0], prod[0]);
	}
	return _Tensor_read(dt, cell, 0);
});

var _Tensor_outer = F2(function(a, b)
{
	_Tensor_checkArith('outer', a, b);
	var sa = a.c, sb = b.c;
	if (sa.length !== 1 || sb.length !== 1)
	{
		_Tensor_crash('Tensor.outer: shapes ' + _Tensor_shapeText(sa) + ' and ' + _Tensor_shapeText(sb) + ' are not both rank 1');
	}
	var m = sa[0], n = sb[0], dt = a.a;
	_Tensor_checkSize('outer', [m, n]);
	var out = _Tensor_alloc(dt, m * n);
	for (var i = 0; i < m; i++)
	{
		for (var j = 0; j < n; j++) out[i * n + j] = _Tensor_arith(2, dt, a.d[i], b.d[j]);
	}
	return _Tensor_make(dt, [m, n], out);
});

// Gauss-Jordan with partial pivoting in double (TensorOps.hpp's inverseGaussJordan, step for step).
function _Tensor_inverse(t)
{
	var n = t.c[0], w = 2 * n;
	var work = new Float64Array(n * w);
	for (var r = 0; r < n; r++)
	{
		for (var j = 0; j < w; j++) work[r * w + j] = j < n ? t.d[r * n + j] : (j - n === r ? 1 : 0);
	}
	for (var c = 0; c < n; c++)
	{
		var p = c;
		var best = Math.abs(work[c * w + c]);
		for (var r = c + 1; r < n; r++)
		{
			var v = Math.abs(work[r * w + c]);
			if (v > best)
			{
				best = v;
				p = r;
			}
		}
		if (work[p * w + c] === 0) return __Maybe_Nothing;
		if (p !== c)
		{
			for (var j = 0; j < w; j++)
			{
				var tmp = work[c * w + j];
				work[c * w + j] = work[p * w + j];
				work[p * w + j] = tmp;
			}
		}
		var pv = work[c * w + c];
		for (var j = 0; j < w; j++) work[c * w + j] = work[c * w + j] / pv;
		for (var r = 0; r < n; r++)
		{
			if (r === c) continue;
			var f = work[r * w + c];
			for (var j = 0; j < w; j++) work[r * w + j] = work[r * w + j] - f * work[c * w + j];
		}
	}
	var data = _Tensor_alloc(t.a, n * n);
	for (var r = 0; r < n; r++)
	{
		for (var j = 0; j < n; j++) data[r * n + j] = work[r * w + n + j];
	}
	return __Maybe_Just(_Tensor_make(t.a, [n, n], data));
}

// ---- Bytes (little-endian: the typed array's bytes on a little-endian host, as every eco host is)

function _Tensor_toBytes(t)
{
	var src = new Uint8Array(t.d.buffer, t.d.byteOffset, t.d.byteLength);
	var buf = new ArrayBuffer(src.length);
	new Uint8Array(buf).set(src);
	return new DataView(buf);
}

var _Tensor_fromBytes = F3(function(dtype, shapeList, bytes)
{
	var shape = __List_toArray(shapeList);
	var data = _Tensor_alloc(dtype, _Tensor_count(shape));
	var dst = new Uint8Array(data.buffer);
	dst.set(new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength));
	if (dtype === 5)
	{
		for (var i = 0; i < dst.length; i++) dst[i] = dst[i] !== 0 ? 1 : 0;
	}
	return _Tensor_make(dtype, shape, data);
});

// ---- Tensor.Math: linear-algebra's Float64Arrays, shared (never written after creation)

function _Tensor_fromVec2(v) { return _Tensor_make(0, [2], v); }
function _Tensor_fromVec3(v) { return _Tensor_make(0, [3], v); }
function _Tensor_fromVec4(v) { return _Tensor_make(0, [4], v); }
function _Tensor_fromMat4(m) { return _Tensor_make(0, [4, 4], m); }
function _Tensor_toVec2(t) { return t.d; }
function _Tensor_toVec3(t) { return t.d; }
function _Tensor_toVec4(t) { return t.d; }
function _Tensor_toMat4(t) { return t.d; }
