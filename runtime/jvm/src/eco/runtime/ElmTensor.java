package eco.runtime;

import java.util.Arrays;

/**
 * A tensor: the JVM form of the native {@code ElmTensor} heap object ({@code Tag_Tensor}, HEAP_099,
 * runtime/src/allocator/Heap.hpp). An element type ({@link #dtype}, numbered as the native
 * {@code TensorDType}), a shape ({@link #dims}, 0 to {@link #MAX_RANK} dimensions, each {@code >= 0}) and
 * the elements, row-major, in one Java array ({@link #data}): {@code double[]} for F64, {@code float[]}
 * F32, {@code long[]} I64, {@code int[]} I32, {@code byte[]} U8 (read unsigned) and BOOL (0 or 1).
 *
 * <p>Immutable, as every Elm value: the factories take the arrays they are given (a kernel builds a fresh
 * array, then the tensor) and nothing writes them afterwards. Elm's {@code ==} compares two tensors by
 * dtype, dims and elements, each with {@code ==} ({@link #structEquals}: NaN is unequal to itself, -0
 * equals 0); the value hash is definition v7 ({@link ValueHash}); the untyped printer shows the Tensor
 * form ({@link #debugRender}) and the typed printer the MJS form for linear-algebra's four types
 * ({@link #render}, {@link #isMjsTypeName}).
 */
public final class ElmTensor implements StructuralValue, DebugRender {
    /** The element types, equal to the native {@code TensorDType} numbers. */
    public static final int F64 = 0, F32 = 1, I64 = 2, I32 = 3, U8 = 4, BOOL = 5;
    /** The highest rank ({@code kTensorMaxRank}). */
    public static final int MAX_RANK = 8;
    /**
     * The most elements any backend holds ({@code kTensorMaxElements}): {@code Integer.MAX_VALUE - 8}, the
     * JDK's largest safe array length (HotSpot refuses {@code Integer.MAX_VALUE} itself).
     */
    public static final long MAX_ELEMENTS = Integer.MAX_VALUE - 8;

    private static final String[] DTYPE_NAMES = {"F64", "F32", "I64", "I32", "U8", "Boolean"};

    /** The element type, one of {@link #F64} .. {@link #BOOL}. */
    public final int dtype;
    /** The shape; never written after construction. */
    public final long[] dims;
    /** The elements, row-major, in the array type of {@link #dtype}; never written after construction. */
    public final Object data;

    private ElmTensor(int dtype, long[] dims, Object data) {
        this.dtype = dtype;
        this.dims = dims;
        this.data = data;
    }

    /**
     * The element count of {@code dims} (1 for rank 0), checked against the limits: a rank above
     * {@link #MAX_RANK}, a negative dimension or more than {@link #MAX_ELEMENTS} elements throws, as the
     * native {@code allocTensorBlank} aborts (HEAP_099).
     */
    public static int checkedCount(long[] dims) {
        if (dims.length > MAX_RANK) {
            throw new IllegalArgumentException("tensor rank " + dims.length + " is invalid (HEAP_099)");
        }
        boolean empty = false;
        for (long d : dims) {
            if (d < 0) {
                throw new IllegalArgumentException("tensor dimension " + d + " is invalid (HEAP_099)");
            }
            if (d == 0) {
                empty = true;
            }
        }
        if (empty) {
            return 0;
        }
        long n = 1;
        for (long d : dims) {
            try {
                n = Math.multiplyExact(n, d);
            } catch (ArithmeticException overflow) {
                n = MAX_ELEMENTS + 1; // reported as the first count past the limit, as natively
            }
            if (n > MAX_ELEMENTS) {
                throw new IllegalArgumentException("tensor of " + n + " elements exceeds the limit (HEAP_099)");
            }
        }
        return (int) n;
    }

    private static ElmTensor make(int dtype, long[] dims, Object data, int length) {
        int n = checkedCount(dims);
        if (length != n) {
            throw new IllegalArgumentException(
                    "tensor data of " + length + " elements for dims " + Arrays.toString(dims) + " (HEAP_099)");
        }
        return new ElmTensor(dtype, dims, data);
    }

    public static ElmTensor ofF64(long[] dims, double[] data) {
        return make(F64, dims, data, data.length);
    }

    public static ElmTensor ofF32(long[] dims, float[] data) {
        return make(F32, dims, data, data.length);
    }

    public static ElmTensor ofI64(long[] dims, long[] data) {
        return make(I64, dims, data, data.length);
    }

    public static ElmTensor ofI32(long[] dims, int[] data) {
        return make(I32, dims, data, data.length);
    }

    public static ElmTensor ofU8(long[] dims, byte[] data) {
        return make(U8, dims, data, data.length);
    }

    /** A Bool tensor; every element must be 0 or 1. */
    public static ElmTensor ofBool(long[] dims, byte[] data) {
        for (byte b : data) {
            if (b != 0 && b != 1) {
                throw new IllegalArgumentException("Bool tensor element " + b + " (HEAP_099)");
            }
        }
        return make(BOOL, dims, data, data.length);
    }

    // The typed views of {@link #data}. A tensor's element array is its own storage, never an Elm value (the
    // Elm value is the ElmTensor), and these five are the only casts of it outside the Tensor kernel's
    // storage primitives (test/scripts/check-jvm-array-access.sh allow-lists exactly them). Each throws
    // ClassCastException when the dtype differs: a caller tests {@link #dtype} first.

    /** The elements of an F64 tensor. */
    public double[] f64() {
        return (double[]) data;
    }

    /** The elements of an F32 tensor. */
    public float[] f32() {
        return (float[]) data;
    }

    /** The elements of an I64 tensor. */
    public long[] i64() {
        return (long[]) data;
    }

    /** The elements of an I32 tensor. */
    public int[] i32() {
        return (int[]) data;
    }

    /** The elements of a U8 or BOOL tensor. */
    public byte[] u8() {
        return (byte[]) data;
    }

    /** The rank: the number of dimensions. */
    public int rank() {
        return dims.length;
    }

    /** The element count: the product of the dims (1 for rank 0). */
    public int count() {
        return switch (dtype) {
            case F64 -> f64().length;
            case F32 -> f32().length;
            case I64 -> i64().length;
            case I32 -> i32().length;
            default -> u8().length;
        };
    }

    /** The byte width of one element of {@code dtype}: 8, 4 or 1. */
    public static int elemWidth(int dtype) {
        return switch (dtype) {
            case F64, I64 -> 8;
            case F32, I32 -> 4;
            default -> 1;
        };
    }

    /**
     * Elm's {@code ==} (native {@code eqHelpGeneral}'s {@code Tag_Tensor} arm): equal when dtype and dims
     * agree and every element is {@code ==}, so NaN is unequal to itself and -0 equals 0. Different dtypes
     * are unequal even when the values agree.
     */
    @Override
    public boolean structEquals(Object other) {
        if (!(other instanceof ElmTensor t) || t.dtype != dtype || !Arrays.equals(t.dims, dims)) {
            return false;
        }
        switch (dtype) {
            case F64: {
                double[] a = f64(), b = t.f64();
                for (int i = 0; i < a.length; i++) {
                    if (!(a[i] == b[i])) {
                        return false;
                    }
                }
                return true;
            }
            case F32: {
                float[] a = f32(), b = t.f32();
                for (int i = 0; i < a.length; i++) {
                    if (!(a[i] == b[i])) {
                        return false;
                    }
                }
                return true;
            }
            case I64:
                return Arrays.equals(i64(), t.i64());
            case I32:
                return Arrays.equals(i32(), t.i32());
            default:
                return Arrays.equals(u8(), t.u8());
        }
    }

    /** The untyped printer's text: the Tensor form. */
    @Override
    public String debugRender() {
        return render(false);
    }

    /**
     * The text of the tensor as native {@code print_tensor} writes it. The MJS form ({@code mjsForm}, for
     * linear-algebra's Vec2/3/4 and Mat4) is what stock Elm prints for a Float64Array:
     * {@code { 0 = 1, 1 = 2 }}, {@code {}} when empty. The Tensor form is {@code <tensor F64 [2,2] [1,2,3,4]>}.
     * Floats print as Elm prints a Float, integers in decimal, U8 unsigned, Boolean elements as True and False; the dtype is the {@code Tensor.DType} constructor name.
     */
    public String render(boolean mjsForm) {
        StringBuilder out = new StringBuilder();
        int n = count();
        if (mjsForm) {
            if (n == 0) {
                return "{}";
            }
            out.append("{ ");
            for (int i = 0; i < n; i++) {
                if (i > 0) {
                    out.append(", ");
                }
                out.append(i).append(" = ");
                element(out, i);
            }
            return out.append(" }").toString();
        }
        out.append("<tensor ").append(dtype >= 0 && dtype < DTYPE_NAMES.length ? DTYPE_NAMES[dtype] : "?").append(" [");
        for (int d = 0; d < dims.length; d++) {
            if (d > 0) {
                out.append(',');
            }
            out.append(dims[d]);
        }
        out.append("] [");
        for (int i = 0; i < n; i++) {
            if (i > 0) {
                out.append(',');
            }
            element(out, i);
        }
        return out.append("]>").toString();
    }

    private void element(StringBuilder out, int i) {
        switch (dtype) {
            case F64 -> out.append(JsNumber.toString(f64()[i]));
            case F32 -> out.append(JsNumber.toString((double) f32()[i]));
            case I64 -> out.append(i64()[i]);
            case I32 -> out.append(i32()[i]);
            case U8 -> out.append(u8()[i] & 0xFF);
            default -> out.append(u8()[i] != 0 ? "True" : "False");
        }
    }

    /** Whether {@code name} is one of linear-algebra's four types, whose tensors print in the MJS form. */
    public static boolean isMjsTypeName(String name) {
        return "Math.Vector2.Vec2".equals(name) || "Math.Vector3.Vec3".equals(name)
                || "Math.Vector4.Vec4".equals(name) || "Math.Matrix4.Mat4".equals(name);
    }

    /**
     * The element bytes of definition v7 (value-hash.md), little-endian in storage order, with every F64 or
     * F32 element equal to -0 written as +0, starting at element {@code from}, at most {@code buf.length}
     * bytes (whole elements); returns the number of bytes written.
     */
    int hashBytes(byte[] buf, int from) {
        int w = elemWidth(dtype);
        int n = Math.min(count() - from, buf.length / w);
        int k = 0;
        for (int i = from; i < from + n; i++) {
            long bits;
            switch (dtype) {
                case F64 -> {
                    double d = f64()[i];
                    bits = d == 0.0 ? 0L : Double.doubleToRawLongBits(d);
                }
                case F32 -> {
                    float f = f32()[i];
                    bits = f == 0.0f ? 0L : Float.floatToRawIntBits(f) & 0xFFFFFFFFL;
                }
                case I64 -> bits = i64()[i];
                case I32 -> bits = i32()[i] & 0xFFFFFFFFL;
                default -> bits = u8()[i] & 0xFFL;
            }
            for (int b = 0; b < w; b++) {
                buf[k++] = (byte) (bits >>> (8 * b));
            }
        }
        return k;
    }
}
