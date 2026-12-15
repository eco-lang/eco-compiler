package r2;

import eco.runtime.shape.CustomJO;

/**
 * Splits one bytes-frame encode (the unfused JVM path of bench.jar) into its three phases and times each
 * with System.nanoTime around it, per frame:
 *   map    = List.map encodeTriangle scene  (4 encoder nodes + 4 cons cells + a Seq per triangle, and the
 *            per-triangle getWidths over its 4 nodes, and the outer list via ListBuilder)
 *   widths = getWidths 0 mapped             (the outer Encode.sequence's width, in Elm)
 *   write  = Bytes.encode (Seq w mapped)    (kernel: size from the root, new byte[], Encoder.write walk)
 *   fused  = r2.Fused.encodeFrame scene     (the fused stand-in, for comparison)
 * Usage: r2.Decomp frames rounds
 */
public final class Decomp {
    private Decomp() {}

    public static void main(String[] args) {
        int frames = Integer.parseInt(args[0]);
        int rounds = Integer.parseInt(args[1]);
        Object scene = eco.program.P6.BytesFrame_scene_$_3523();
        Object fn = eco.program.fn.BytesFrame_encodeTriangle_$_3553.INSTANCE;
        long sink = 0;
        for (int r = 0; r < rounds; r++) {
            long tMap = 0, tW = 0, tWrite = 0, tFused = 0;
            for (int f = 0; f < frames; f++) {
                long t0 = System.nanoTime();
                Object mapped = eco.program.P6.List_map_$_3554(fn, scene);
                long t1 = System.nanoTime();
                long w = eco.program.P4.Bytes_Encode_getWidths_$_2556(0L, mapped);
                long t2 = System.nanoTime();
                Object bytes = eco.kernel.elm.Bytes.encode(new CustomJO(8, w, mapped));
                long t3 = System.nanoTime();
                Object fused = Fused.encodeFrame(scene);
                long t4 = System.nanoTime();
                sink += eco.kernel.elm.Bytes.width(bytes) + eco.kernel.elm.Bytes.width(fused);
                tMap += t1 - t0;
                tW += t2 - t1;
                tWrite += t3 - t2;
                tFused += t4 - t3;
            }
            System.out.printf("round %d: per frame (us) map %.1f  widths %.1f  write %.1f  | unfused total %.1f | fused %.1f%n",
                    r, tMap / 1e3 / frames, tW / 1e3 / frames, tWrite / 1e3 / frames,
                    (tMap + tW + tWrite) / 1e3 / frames, tFused / 1e3 / frames);
        }
        System.out.println("sink " + sink);
    }
}
