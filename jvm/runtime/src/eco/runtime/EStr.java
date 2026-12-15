package eco.runtime;

import java.nio.charset.StandardCharsets;
import java.util.Objects;

/**
 * A flat Elm String (phase-5 decision H1): a run of {@code len >= 1} UTF-16 code units held either
 * in a {@code byte[]} whose every byte is below 0x80 (the "byte form", one byte per unit: native's
 * UTF-8 leaf/view, HEAP_032) or in a {@code char[]} (the "char form": native's UTF-16 leaf, large
 * String and slice), starting at {@code off}. Exactly one of {@link #a}/{@link #w} is non-null.
 *
 * <p>The empty String is never an {@code EStr}: it is {@link Empty#INSTANCE} (H2, HEAP_010). The
 * form is not canonical (an all-ASCII run may be in the char form), so equality, ordering and
 * hashing ignore it (H3; RA §1.5). Instances are immutable once published, except {@link #hash},
 * a racy-benign cache of the raw CRC32C state (0 = not computed; HEAP_088), and {@link #view}, the
 * search cache of {@link EStrView}.
 *
 * <p>A shared slice keeps the whole array alive, as native slices pin their base (RA §4). Build
 * values through {@link EStrs}; kernels read them through the accessors here, which never dispatch
 * on form virtually: the byte path is inline and the char path a second branch.
 *
 * <p>{@code CharSequence} with content {@code equals}/{@code hashCode} (H7): an {@code EStr} equals
 * an {@code EStr} or {@link ERope} with the same units, and its {@code hashCode} is the finished
 * value hash ({@link EStrs#hash}). {@link #toString} converts to Java text (one copy): do not call
 * it in loops.
 */
public final class EStr implements CharSequence {
    /** The units, every byte below 0x80; or null when {@link #w} holds them. */
    final byte[] a;
    /** The UTF-16 units; or null when {@link #a} holds them. */
    final char[] w;
    /** Index of the first unit in the array. */
    final int off;
    /** Number of units, at least 1. */
    final int len;
    /** The raw CRC32C state of the units ({@link EStrs#hashRaw}), or 0 when not yet computed. */
    int hash;
    /**
     * The search view ({@link EStrView}): null, {@link EStrView#SEEN} after a first search, or a
     * {@code java.lang.String} copy of the units, never an Elm value (JVM_STR_010). Written once or
     * twice, racy-benign as {@link #hash}. Free in space: with compact object headers (the JDK 27
     * default) an {@code EStr} is 32 bytes with or without it.
     */
    String view;

    EStr(byte[] a, int off, int len) {
        this.a = a;
        this.w = null;
        this.off = off;
        this.len = len;
    }

    EStr(char[] w, int off, int len) {
        this.a = null;
        this.w = w;
        this.off = off;
        this.len = len;
    }

    /** The length in UTF-16 units (at least 1). */
    @Override
    public int length() {
        return len;
    }

    /**
     * The unit at {@code i} (0-based), unchecked against the run (the array access is still
     * checked): callers keep {@code 0 <= i < length()}. A byte-form unit is its byte.
     */
    public int unitAt(int i) {
        byte[] b = a;
        if (b != null) {
            return b[off + i];
        }
        return w[off + i];
    }

    /** {@code CharSequence.charAt}: the unit at {@code i}, checked against the run. */
    @Override
    public char charAt(int i) {
        return (char) unitAt(Objects.checkIndex(i, len));
    }

    /** Whether the units are held as bytes (all below 0x80). The char form may also be all ASCII. */
    public boolean isByteForm() {
        return a != null;
    }

    /** The byte-form array (read only, never write), or null in the char form. */
    public byte[] asciiArray() {
        return a;
    }

    /** The char-form array (read only, never write), or null in the byte form. */
    public char[] wideArray() {
        return w;
    }

    /** Index of unit 0 in {@link #asciiArray()} / {@link #wideArray()}. */
    public int offset() {
        return off;
    }

    /**
     * The Char (code point) starting at unit {@code i} (StringOps.hpp:449-506 {@code codePointAt}):
     * a high surrogate followed by a low one is one code point; any other unit, a lone surrogate
     * included, is a Char of its own value.
     */
    public int codePointAt(int i) {
        int u = unitAt(i);
        if (u < 0xD800) {
            return u;
        }
        return pairAt(i, u);
    }

    /** The code point at {@code i} whose first unit {@code u} is at least 0xD800. */
    int pairAt(int i, int u) {
        if (u <= 0xDBFF && i + 1 < len) {
            int v = w[off + i + 1];
            if (v >= 0xDC00 && v <= 0xDFFF) {
                return ((u - 0xD800) << 10) + (v - 0xDC00) + 0x10000;
            }
        }
        return u;
    }

    /**
     * The Char ending just before unit {@code i} ({@code 0 < i <= length()}), decoding backwards as
     * native {@code prevCodePoint} does: a low surrogate pairs only with a preceding high one, so a
     * backward walk yields the forward sequence reversed.
     */
    public int codePointBefore(int i) {
        int u = unitAt(i - 1);
        if (u < 0xDC00 || u > 0xDFFF || i < 2) {
            return u;
        }
        int h = w[off + i - 2];
        if (h >= 0xD800 && h <= 0xDBFF) {
            return ((h - 0xD800) << 10) + (u - 0xDC00) + 0x10000;
        }
        return u;
    }

    /**
     * {@code CharSequence.subSequence}: the units {@code [start, end)}, an {@code EStr} (by
     * {@link EStrs#sub}, so the slice rules apply), or the Java {@code ""} when empty (no empty
     * {@code EStr} exists).
     */
    @Override
    public CharSequence subSequence(int start, int end) {
        Objects.checkFromToIndex(start, end, len);
        if (start == end) {
            return "";
        }
        return (EStr) EStrs.sub(this, start, end);
    }

    /** {@code CharSequence.isEmpty}: always false. */
    @Override
    public boolean isEmpty() {
        return false;
    }

    /** The Java text of the units (a copy; lone surrogates kept as units). */
    @Override
    public String toString() {
        if (a != null) {
            return new String(a, off, len, StandardCharsets.ISO_8859_1);
        }
        return new String(w, off, len);
    }

    /** Content equality with an {@code EStr} or {@link ERope} ({@link EStrs#equal}). */
    @Override
    public boolean equals(Object o) {
        return (o instanceof EStr || o instanceof ERope) && EStrs.equal(this, o);
    }

    /** The finished value hash ({@link EStrs#hash}), equal for every form of the same units. */
    @Override
    public int hashCode() {
        return EStrs.hash(this);
    }
}
