package r2;

import eco.kernel.elm.bytes.ElmBytes;
import eco.program.shapes.RecordJD3;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.ListOps;
import eco.runtime.Rt;
import eco.runtime.shape.ConsO;
import eco.runtime.shape.CustomO;

/**
 * Hand-written stand-ins for what eco-jvmc would generate from the fused encoders that the compiler emits
 * under the JVM profile with {@code bytesFusion.enabled = true} (see /tmp/jvm6/R2/jvmf.mlir,
 * BytesFrame_encodeFrame and BytesFrame_encodeFramePrefixed). Op by op:
 *
 * <pre>
 *   scf.while + eco.get_tag == 0xFFFD     -> Rt.getTag(l) != 65533   (LITERAL)  or  l != Empty.INSTANCE (TUNED)
 *   eco.project.list_tail                 -> ((Cons) l).tail
 *   eco.project.list_head                 -> ((ConsO) l).head
 *   eco.project.custom (layout [0])       -> ((CustomO) h).f0
 *   eco.project.record (layout [1,2,2,2]) -> ((RecordJD3) r).fN
 *   eco.span.alloc (bytes)                -> byte[] a = new byte[n]; Object buf = ElmBytes.wrap(a); int cur = 0
 *   eco.span.write_scalar u32/f32 (le)    -> cur = SpanBytes.putU32LE(a, cur, v) / putF32LE
 *   eco.span.finish                       -> nothing
 * </pre>
 */
public final class Fused {
    private Fused() {}

    /** 0 = literal lowering (Rt.getTag), 1 = tuned (Empty compare), 2 = tuned + byte shifts instead of VarHandle. */
    public static int MODE = Integer.getInteger("r2.mode", 1);

    public static Object encodeFrame(Object triangles) {
        return switch (MODE) {
            case 0 -> frameLiteral(triangles);
            case 2 -> frameShifts(triangles);
            default -> frameTuned(triangles);
        };
    }

    public static Object encodeFramePrefixed(Object triangles) {
        return switch (MODE) {
            case 0 -> prefixedLiteral(triangles);
            case 2 -> prefixedShifts(triangles);
            default -> prefixedTuned(triangles);
        };
    }

    // ---- frame ------------------------------------------------------------------------------------

    static Object frameLiteral(Object triangles) {
        int n = 0;
        Object l = triangles;
        while (Rt.getTag(l) != 65533) {
            l = ((Cons) l).tail;
            n++;
        }
        byte[] a = new byte[n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = 0;
        l = triangles;
        while (!(Rt.getTag(l) == 65533)) {
            Object h = ((ConsO) l).head;
            Object t = ((Cons) l).tail;
            cur = SpanBytes.putU32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f0);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f1);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f2);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f3);
            l = t;
        }
        return buf;
    }

    static Object frameTuned(Object triangles) {
        int n = 0;
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            n++;
        }
        byte[] a = new byte[n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = 0;
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            RecordJD3 r = (RecordJD3) ((CustomO) ((ConsO) l).head).f0;
            cur = SpanBytes.putU32LE(a, cur, r.f0);
            cur = SpanBytes.putF32LE(a, cur, r.f1);
            cur = SpanBytes.putF32LE(a, cur, r.f2);
            cur = SpanBytes.putF32LE(a, cur, r.f3);
        }
        return buf;
    }

    static Object frameShifts(Object triangles) {
        int n = 0;
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            n++;
        }
        byte[] a = new byte[n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = 0;
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            RecordJD3 r = (RecordJD3) ((CustomO) ((ConsO) l).head).f0;
            cur = SpanBytes.shiftU32LE(a, cur, (int) r.f0);
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f1));
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f2));
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f3));
        }
        return buf;
    }

    // ---- prefixed (List.length is called twice in the fused MLIR, natively and on the JVM) -------------

    static Object prefixedLiteral(Object triangles) {
        long count = ListOps.length(triangles);
        int n = (int) ListOps.length(triangles);
        byte[] a = new byte[4 + n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = SpanBytes.putU32LE(a, 0, count);
        Object l = triangles;
        while (!(Rt.getTag(l) == 65533)) {
            Object h = ((ConsO) l).head;
            Object t = ((Cons) l).tail;
            cur = SpanBytes.putU32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f0);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f1);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f2);
            cur = SpanBytes.putF32LE(a, cur, ((RecordJD3) ((CustomO) h).f0).f3);
            l = t;
        }
        return buf;
    }

    static Object prefixedTuned(Object triangles) {
        long count = ListOps.length(triangles);
        int n = (int) ListOps.length(triangles);
        byte[] a = new byte[4 + n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = SpanBytes.putU32LE(a, 0, count);
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            RecordJD3 r = (RecordJD3) ((CustomO) ((ConsO) l).head).f0;
            cur = SpanBytes.putU32LE(a, cur, r.f0);
            cur = SpanBytes.putF32LE(a, cur, r.f1);
            cur = SpanBytes.putF32LE(a, cur, r.f2);
            cur = SpanBytes.putF32LE(a, cur, r.f3);
        }
        return buf;
    }

    static Object prefixedShifts(Object triangles) {
        long count = ListOps.length(triangles);
        int n = (int) ListOps.length(triangles);
        byte[] a = new byte[4 + n * 16];
        Object buf = ElmBytes.wrap(a);
        int cur = SpanBytes.shiftU32LE(a, 0, (int) count);
        for (Object l = triangles; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            RecordJD3 r = (RecordJD3) ((CustomO) ((ConsO) l).head).f0;
            cur = SpanBytes.shiftU32LE(a, cur, (int) r.f0);
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f1));
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f2));
            cur = SpanBytes.shiftU32LE(a, cur, Float.floatToRawIntBits((float) r.f3));
        }
        return buf;
    }
}
