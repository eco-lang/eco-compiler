package eco.kernel.system.io.stream;

import eco.kernel.system.io.Errno;

/**
 * The stream failure-reason format (system-kernel/src/eco-system/Core/Core.hpp:117-160, Core.cpp
 * {@code failureReason}, {@code errnoFailureReason}, {@code isMarkedReason}): a reason the kernel makes is
 * marked by its first character, U+0001 for a failed resource ({@code origin U+001F code U+001F message}) and
 * U+0002 for an ended stream; {@code Stream.Internal.decodeReason} reads it.
 */
public final class Reasons {
    private Reasons() {}

    /** The ended marker. */
    public static final String ENDED = "\u0002";
    /** {@code kWritableClosed} (Core.hpp:147): {@code Stream.Closed} for a write or close. */
    public static final String WRITABLE_CLOSED = ENDED + "WritableStream is closed";
    /** {@code kTerminated} (Stream.cpp:61): writes behind a Custom transform that closed its stream. */
    public static final String TERMINATED = ENDED + "TransformStream has been terminated";

    /** {@code failureReason}. */
    public static String failure(String origin, String code, String message) {
        return "\u0001" + origin + "\u001f" + code + "\u001f" + message;
    }

    /** {@code errnoFailureReason}: code {@code errnoName(err)}, message {@code "NAME: strerror"}. */
    public static String errnoFailure(String origin, int err) {
        String code = Errno.name(err);
        return failure(origin, code, code + ": " + Errno.strerror(err));
    }

    /** {@code isMarkedReason}. */
    public static boolean isMarked(String reason) {
        return !reason.isEmpty() && (reason.charAt(0) == '\u0001' || reason.charAt(0) == '\u0002');
    }

    /** The errno name of {@code err} ({@code errnoName}, ErrnoNames.cpp). */
    public static String errnoName(int err) {
        return Errno.name(err);
    }

    /** The errno a Java IO failure stands for (EIO when nothing more specific is known). */
    public static int errnoOf(Throwable t) {
        return Errno.errnoOf(t);
    }
}
