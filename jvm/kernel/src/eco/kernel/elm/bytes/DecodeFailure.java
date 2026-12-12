package eco.kernel.elm.bytes;

/**
 * The non-local exit of a failed decode ({@code Elm::BytesDecodeFailure},
 * elm-kernel-cpp/src/KernelExports.h:43-46): a failing read or {@code Bytes.Decode.fail} throws it
 * from wherever it sits under the decoder combinators, and only {@code Bytes.decode} catches it,
 * turning the whole decode into Nothing (BytesExports.cpp:453-468). One shared instance with no
 * stack trace and no suppression, so a failure costs no more than a jump. Unlike native, nothing
 * needs restoring on the way out: the JVM has no kernel root stack or scratch stack to rewind.
 */
public final class DecodeFailure extends RuntimeException {
    private static final long serialVersionUID = 1L;

    /** The one instance every failing read throws. */
    public static final DecodeFailure INSTANCE = new DecodeFailure();

    private DecodeFailure() {
        super("Bytes decode failure", null, false, false);
    }
}
