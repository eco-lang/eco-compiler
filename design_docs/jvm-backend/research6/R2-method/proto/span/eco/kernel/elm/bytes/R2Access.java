package eco.kernel.elm.bytes;

/** Scratch accessor (R2 prototype): the array behind an ElmBytes the fused encoder is filling. */
public final class R2Access {
    private R2Access() {}

    public static byte[] array(Object b) {
        return ((ElmBytes) b).array();
    }

    public static int encodeUtf8(Object s, byte[] buf, int at) {
        return Utf8.encodeInto(s, buf, at);
    }

    public static long utf8Width(Object s) {
        return Utf8.width(s);
    }
}
