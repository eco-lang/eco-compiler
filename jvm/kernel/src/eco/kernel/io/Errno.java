package eco.kernel.io;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.platform.Task;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.IOException;
import java.net.BindException;
import java.net.ConnectException;
import java.net.NoRouteToHostException;
import java.net.PortUnreachableException;
import java.net.SocketTimeoutException;
import java.nio.channels.AsynchronousCloseException;
import java.nio.channels.ClosedChannelException;
import java.nio.file.AccessDeniedException;
import java.nio.file.DirectoryNotEmptyException;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.FileSystemException;
import java.nio.file.FileSystemLoopException;
import java.nio.file.NoSuchFileException;
import java.nio.file.NotDirectoryException;
import java.nio.file.NotLinkException;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * The one mapping from Java failures to the error values the native eco kernels give the Elm side, for
 * every eco/system and eco/kernel kernel on the JVM (FileSystem, Stream, Socket, ChildProcess, HttpServer,
 * WebSocket, MVar).
 *
 * <p>Natively a failure is an {@code errno}, and the kernels turn it into one of four Elm shapes
 * (system-kernel-cpp/src/eco-system/Core/Core.hpp:9-16, eco-kernel-cpp/src/eco-kernel/KernelHelpers.hpp:8-11):
 * <ul>
 *   <li><b>FErr</b> {@code ( String code, String message )}: {@link #failFErr}, {@link #failErrno}
 *       (message = {@code strerror}, Core.cpp {@code failErrno}) and, for files, {@link #nodeMessage}
 *       (node's style, FileSystem.cpp:127-139: {@code "ENOENT: no such file or directory, open '/x'"});
 *   <li><b>SErr</b> {@code ( Int kind, String reason )}: {@link #failSErr}; a stream's reason is often a
 *       marked reason ({@link #failureReason}, {@link #errnoFailureReason}, {@link #socketFailureReason},
 *       {@link #websocketFailureReason}, Core.cpp:126-209);
 *   <li><b>RunErr</b> {@code ( Int kind, String code, ( Int exitCode, Bytes stdout, Bytes stderr ) )}:
 *       {@link #failRun};
 *   <li><b>the eco/kernel IO error tuple</b> {@code ( Int tag, String path, String message )}:
 *       {@link #ioErrorTuple}, tags by {@link #ioErrorTag} (KernelHelpers.hpp:121-157, IO_ERR_002).
 * </ul>
 *
 * <p>Errno numbers, names and texts are those of Linux with glibc 2.36, the native test build
 * (names from {@code strerrorname_np}, with 95 named {@code ENOTSUP} as ErrnoNames.cpp:3-8 does; unknown
 * values are {@code UNKNOWN} / {@code "Unknown error N"}). A static-musl native binary has musl's texts;
 * the JVM always has these (E8).
 *
 * <p>A Java exception has no errno: {@link #of(Throwable)} reconstructs it from the exception type
 * and, for {@link FileSystemException} and socket exceptions, from the reason text, which the JDK takes
 * from {@code strerror} (UnixException.translateToIOException). Every function here is pure and may be
 * called from any thread, except the Task builders, which build Elm values (eco thread).
 */
public final class Errno {
    private Errno() {}

    public static final int EPERM = 1, ENOENT = 2, ESRCH = 3, EINTR = 4, EIO = 5, ENXIO = 6, EBADF = 9,
            ECHILD = 10, EAGAIN = 11, ENOMEM = 12, EACCES = 13, EBUSY = 16, EEXIST = 17, EXDEV = 18,
            ENODEV = 19, ENOTDIR = 20, EISDIR = 21, EINVAL = 22, ENFILE = 23, EMFILE = 24, ENOTTY = 25,
            EFBIG = 27, ENOSPC = 28, ESPIPE = 29, EROFS = 30, EMLINK = 31, EPIPE = 32, ENAMETOOLONG = 36,
            ENOSYS = 38, ENOTEMPTY = 39, ELOOP = 40, ENOTSOCK = 88, EMSGSIZE = 90, ENOTSUP = 95,
            EAFNOSUPPORT = 97, EADDRINUSE = 98, EADDRNOTAVAIL = 99, ENETDOWN = 100, ENETUNREACH = 101,
            ECONNABORTED = 103, ECONNRESET = 104, EISCONN = 106, ENOTCONN = 107, ETIMEDOUT = 110,
            ECONNREFUSED = 111, EHOSTUNREACH = 113, EALREADY = 114, EINPROGRESS = 115, ECANCELED = 125;

    /** {errno, strerrorname_np, strerror} for Linux/glibc 2.36. */
    private static final Object[][] TABLE = {
        {1, "EPERM", "Operation not permitted"},
        {2, "ENOENT", "No such file or directory"},
        {3, "ESRCH", "No such process"},
        {4, "EINTR", "Interrupted system call"},
        {5, "EIO", "Input/output error"},
        {6, "ENXIO", "No such device or address"},
        {7, "E2BIG", "Argument list too long"},
        {8, "ENOEXEC", "Exec format error"},
        {9, "EBADF", "Bad file descriptor"},
        {10, "ECHILD", "No child processes"},
        {11, "EAGAIN", "Resource temporarily unavailable"},
        {12, "ENOMEM", "Cannot allocate memory"},
        {13, "EACCES", "Permission denied"},
        {14, "EFAULT", "Bad address"},
        {15, "ENOTBLK", "Block device required"},
        {16, "EBUSY", "Device or resource busy"},
        {17, "EEXIST", "File exists"},
        {18, "EXDEV", "Invalid cross-device link"},
        {19, "ENODEV", "No such device"},
        {20, "ENOTDIR", "Not a directory"},
        {21, "EISDIR", "Is a directory"},
        {22, "EINVAL", "Invalid argument"},
        {23, "ENFILE", "Too many open files in system"},
        {24, "EMFILE", "Too many open files"},
        {25, "ENOTTY", "Inappropriate ioctl for device"},
        {26, "ETXTBSY", "Text file busy"},
        {27, "EFBIG", "File too large"},
        {28, "ENOSPC", "No space left on device"},
        {29, "ESPIPE", "Illegal seek"},
        {30, "EROFS", "Read-only file system"},
        {31, "EMLINK", "Too many links"},
        {32, "EPIPE", "Broken pipe"},
        {33, "EDOM", "Numerical argument out of domain"},
        {34, "ERANGE", "Numerical result out of range"},
        {35, "EDEADLK", "Resource deadlock avoided"},
        {36, "ENAMETOOLONG", "File name too long"},
        {37, "ENOLCK", "No locks available"},
        {38, "ENOSYS", "Function not implemented"},
        {39, "ENOTEMPTY", "Directory not empty"},
        {40, "ELOOP", "Too many levels of symbolic links"},
        {42, "ENOMSG", "No message of desired type"},
        {43, "EIDRM", "Identifier removed"},
        {44, "ECHRNG", "Channel number out of range"},
        {45, "EL2NSYNC", "Level 2 not synchronized"},
        {46, "EL3HLT", "Level 3 halted"},
        {47, "EL3RST", "Level 3 reset"},
        {48, "ELNRNG", "Link number out of range"},
        {49, "EUNATCH", "Protocol driver not attached"},
        {50, "ENOCSI", "No CSI structure available"},
        {51, "EL2HLT", "Level 2 halted"},
        {52, "EBADE", "Invalid exchange"},
        {53, "EBADR", "Invalid request descriptor"},
        {54, "EXFULL", "Exchange full"},
        {55, "ENOANO", "No anode"},
        {56, "EBADRQC", "Invalid request code"},
        {57, "EBADSLT", "Invalid slot"},
        {59, "EBFONT", "Bad font file format"},
        {60, "ENOSTR", "Device not a stream"},
        {61, "ENODATA", "No data available"},
        {62, "ETIME", "Timer expired"},
        {63, "ENOSR", "Out of streams resources"},
        {64, "ENONET", "Machine is not on the network"},
        {65, "ENOPKG", "Package not installed"},
        {66, "EREMOTE", "Object is remote"},
        {67, "ENOLINK", "Link has been severed"},
        {68, "EADV", "Advertise error"},
        {69, "ESRMNT", "Srmount error"},
        {70, "ECOMM", "Communication error on send"},
        {71, "EPROTO", "Protocol error"},
        {72, "EMULTIHOP", "Multihop attempted"},
        {73, "EDOTDOT", "RFS specific error"},
        {74, "EBADMSG", "Bad message"},
        {75, "EOVERFLOW", "Value too large for defined data type"},
        {76, "ENOTUNIQ", "Name not unique on network"},
        {77, "EBADFD", "File descriptor in bad state"},
        {78, "EREMCHG", "Remote address changed"},
        {79, "ELIBACC", "Can not access a needed shared library"},
        {80, "ELIBBAD", "Accessing a corrupted shared library"},
        {81, "ELIBSCN", ".lib section in a.out corrupted"},
        {82, "ELIBMAX", "Attempting to link in too many shared libraries"},
        {83, "ELIBEXEC", "Cannot exec a shared library directly"},
        {84, "EILSEQ", "Invalid or incomplete multibyte or wide character"},
        {85, "ERESTART", "Interrupted system call should be restarted"},
        {86, "ESTRPIPE", "Streams pipe error"},
        {87, "EUSERS", "Too many users"},
        {88, "ENOTSOCK", "Socket operation on non-socket"},
        {89, "EDESTADDRREQ", "Destination address required"},
        {90, "EMSGSIZE", "Message too long"},
        {91, "EPROTOTYPE", "Protocol wrong type for socket"},
        {92, "ENOPROTOOPT", "Protocol not available"},
        {93, "EPROTONOSUPPORT", "Protocol not supported"},
        {94, "ESOCKTNOSUPPORT", "Socket type not supported"},
        {95, "ENOTSUP", "Operation not supported"},
        {96, "EPFNOSUPPORT", "Protocol family not supported"},
        {97, "EAFNOSUPPORT", "Address family not supported by protocol"},
        {98, "EADDRINUSE", "Address already in use"},
        {99, "EADDRNOTAVAIL", "Cannot assign requested address"},
        {100, "ENETDOWN", "Network is down"},
        {101, "ENETUNREACH", "Network is unreachable"},
        {102, "ENETRESET", "Network dropped connection on reset"},
        {103, "ECONNABORTED", "Software caused connection abort"},
        {104, "ECONNRESET", "Connection reset by peer"},
        {105, "ENOBUFS", "No buffer space available"},
        {106, "EISCONN", "Transport endpoint is already connected"},
        {107, "ENOTCONN", "Transport endpoint is not connected"},
        {108, "ESHUTDOWN", "Cannot send after transport endpoint shutdown"},
        {109, "ETOOMANYREFS", "Too many references: cannot splice"},
        {110, "ETIMEDOUT", "Connection timed out"},
        {111, "ECONNREFUSED", "Connection refused"},
        {112, "EHOSTDOWN", "Host is down"},
        {113, "EHOSTUNREACH", "No route to host"},
        {114, "EALREADY", "Operation already in progress"},
        {115, "EINPROGRESS", "Operation now in progress"},
        {116, "ESTALE", "Stale file handle"},
        {117, "EUCLEAN", "Structure needs cleaning"},
        {118, "ENOTNAM", "Not a XENIX named type file"},
        {119, "ENAVAIL", "No XENIX semaphores available"},
        {120, "EISNAM", "Is a named type file"},
        {121, "EREMOTEIO", "Remote I/O error"},
        {122, "EDQUOT", "Disk quota exceeded"},
        {123, "ENOMEDIUM", "No medium found"},
        {124, "EMEDIUMTYPE", "Wrong medium type"},
        {125, "ECANCELED", "Operation canceled"},
        {126, "ENOKEY", "Required key not available"},
        {127, "EKEYEXPIRED", "Key has expired"},
        {128, "EKEYREVOKED", "Key has been revoked"},
        {129, "EKEYREJECTED", "Key was rejected by service"},
        {130, "EOWNERDEAD", "Owner died"},
        {131, "ENOTRECOVERABLE", "State not recoverable"},
        {132, "ERFKILL", "Operation not possible due to RF-kill"},
        {133, "EHWPOISON", "Memory page has hardware error"},
    };

    private static final Map<Integer, String> NAMES = new HashMap<>();
    private static final Map<Integer, String> TEXTS = new HashMap<>();
    private static final Map<String, Integer> BY_NAME = new HashMap<>();
    private static final Map<String, Integer> BY_TEXT = new HashMap<>();

    static {
        for (Object[] row : TABLE) {
            int code = (Integer) row[0];
            NAMES.put(code, (String) row[1]);
            TEXTS.put(code, (String) row[2]);
            BY_NAME.putIfAbsent((String) row[1], code);
            BY_TEXT.putIfAbsent(((String) row[2]).toLowerCase(Locale.ROOT), code);
        }
        BY_NAME.put("EWOULDBLOCK", EAGAIN);
        BY_NAME.put("EOPNOTSUPP", ENOTSUP);
        BY_NAME.put("EDEADLOCK", 35);
    }

    /** {@code errnoName} (ErrnoNames.cpp): the symbolic name of {@code err}, or {@code "UNKNOWN"}. */
    public static String name(int err) {
        String n = NAMES.get(err);
        return n != null ? n : "UNKNOWN";
    }

    /** glibc's {@code strerror(err)}: e.g. {@code "No such file or directory"}; {@code "Unknown error N"}. */
    public static String strerror(int err) {
        if (err == 0) {
            return "Success";
        }
        String t = TEXTS.get(err);
        return t != null ? t : "Unknown error " + err;
    }

    /** The errno named {@code name} ({@code "ENOENT"}), or 0 when unknown. */
    public static int fromName(String name) {
        Integer v = BY_NAME.get(name);
        return v != null ? v : 0;
    }

    /** The errno whose {@code strerror} text is {@code text} (case-insensitive), or 0. */
    public static int fromStrerror(String text) {
        if (text == null) {
            return 0;
        }
        Integer v = BY_TEXT.get(text.trim().toLowerCase(Locale.ROOT));
        return v != null ? v : 0;
    }

    // =============================================================================================
    // Java exceptions
    // =============================================================================================

    /**
     * The errno a Java failure stands for: by exception type, then by its reason/message text (the
     * JDK's texts are glibc's {@code strerror}), else {@code fallback}.
     */
    public static int errnoOf(Throwable t, int fallback) {
        if (t == null) {
            return fallback;
        }
        if (t instanceof NoSuchFileException) {
            return ENOENT;
        }
        if (t instanceof AccessDeniedException) {
            return EACCES;
        }
        if (t instanceof FileAlreadyExistsException) {
            return EEXIST;
        }
        if (t instanceof DirectoryNotEmptyException) {
            return ENOTEMPTY;
        }
        if (t instanceof NotDirectoryException) {
            return ENOTDIR;
        }
        if (t instanceof NotLinkException) {
            return EINVAL;
        }
        if (t instanceof FileSystemLoopException) {
            return ELOOP;
        }
        if (t instanceof ConnectException) {
            int e = textErrno(t.getMessage());
            return e != 0 ? e : ECONNREFUSED;
        }
        if (t instanceof BindException) {
            int e = textErrno(t.getMessage());
            return e != 0 ? e : EADDRINUSE;
        }
        if (t instanceof NoRouteToHostException) {
            return EHOSTUNREACH;
        }
        if (t instanceof PortUnreachableException) {
            return ECONNREFUSED;
        }
        if (t instanceof SocketTimeoutException) {
            return ETIMEDOUT;
        }
        if (t instanceof AsynchronousCloseException) {
            return ECANCELED;
        }
        if (t instanceof ClosedChannelException) {
            return EBADF;
        }
        if (t instanceof OutOfMemoryError) {
            return ENOMEM;
        }
        if (t instanceof FileSystemException fse) {
            int e = textErrno(fse.getReason());
            if (e != 0) {
                return e;
            }
            String r = fse.getReason();
            if (r != null && r.startsWith("Too many levels of symbolic links")) {
                return ELOOP;
            }
            return fallback;
        }
        int e = textErrno(t.getMessage());
        if (e != 0) {
            return e;
        }
        if (t.getCause() != null && t.getCause() != t) {
            return errnoOf(t.getCause(), fallback);
        }
        return fallback;
    }

    /** {@link #errnoOf(Throwable, int)} with {@link #EIO} as the fallback. */
    public static int errnoOf(Throwable t) {
        return errnoOf(t, EIO);
    }

    /**
     * The errno named by a message: an exact {@code strerror} text, a text followed by detail
     * ({@code "Broken pipe (Write failed)"}, {@code "Connection refused: connect"}), the JDK's own spellings
     * ({@code "Connection reset"}), or an errno name it contains ({@code "ENOENT"}).
     */
    private static int textErrno(String msg) {
        if (msg == null || msg.isEmpty()) {
            return 0;
        }
        int e = fromStrerror(msg);
        if (e != 0) {
            return e;
        }
        String m = msg.toLowerCase(Locale.ROOT);
        if (m.startsWith("connection reset")) {
            return ECONNRESET;
        }
        if (m.startsWith("socket closed") || m.startsWith("socket is closed")) {
            return EBADF;
        }
        int best = 0;
        int bestLen = 0;
        for (Map.Entry<String, Integer> en : BY_TEXT.entrySet()) {
            String txt = en.getKey();
            if (txt.length() > bestLen && m.startsWith(txt)) {
                best = en.getValue();
                bestLen = txt.length();
            }
        }
        if (best != 0) {
            return best;
        }
        for (Map.Entry<String, Integer> en : BY_NAME.entrySet()) {
            int at = msg.indexOf(en.getKey());
            if (at >= 0) {
                int end = at + en.getKey().length();
                boolean wordStart = at == 0 || !Character.isLetterOrDigit(msg.charAt(at - 1));
                boolean wordEnd = end == msg.length() || !Character.isLetterOrDigit(msg.charAt(end));
                if (wordStart && wordEnd) {
                    return en.getValue();
                }
            }
        }
        return 0;
    }

    /** Whether {@code t} is an I/O failure this class can classify (anything but a programming error). */
    public static boolean isIoFailure(Throwable t) {
        return t instanceof IOException || t instanceof java.io.UncheckedIOException;
    }

    // =============================================================================================
    // Message formats
    // =============================================================================================

    /**
     * node's message for errno {@code err} named {@code code} (FileSystem.cpp:127-139): {@code code}, ": ",
     * {@code strerror(err)} with its first letter lower-cased, then ", " and {@code syscall} when that is not
     * empty, and then, only in that case, the quoted {@code path} when that is not empty:
     * {@code "ENOENT: no such file or directory, open '/x'"}. {@code syscall} may be null.
     */
    public static String nodeMessage(String code, int err, String syscall, String path) {
        String desc = TEXTS.containsKey(err) || err == 0 ? strerror(err) : "Unknown error " + err;
        if (!desc.isEmpty()) {
            desc = Character.toLowerCase(desc.charAt(0)) + desc.substring(1);
        }
        StringBuilder out = new StringBuilder(code).append(": ").append(desc);
        if (syscall != null && !syscall.isEmpty()) {
            out.append(", ").append(syscall);
            if (path != null && !path.isEmpty()) {
                out.append(" '").append(path).append('\'');
            }
        }
        return out.toString();
    }

    /** {@link #nodeMessage(String, int, String, String)} with the code {@link #name}{@code (err)}. */
    public static String nodeMessage(int err, String syscall, String path) {
        return nodeMessage(name(err), err, syscall, path);
    }

    /** The marker that starts a reason saying the resource failed (Core.hpp:96-104). */
    public static final char FAILED_MARKER = '\u0001';
    /** The marker that starts a reason saying the stream had ended. */
    public static final char ENDED_MARKER = '\u0002';
    /** The ended reason of a closed writable side, {@code Stream.Closed} (Core.hpp:122): byte-identical. */
    public static final String WRITABLE_CLOSED = ENDED_MARKER + "WritableStream is closed";

    /** {@code failureReason} (Core.cpp:126-138): {@code "\x01" origin "\x1f" code "\x1f" message}. */
    public static String failureReason(String origin, String code, String message) {
        return FAILED_MARKER + origin + '\u001f' + code + '\u001f' + message;
    }

    /** {@code errnoFailureReason} (Core.cpp:140-144): code {@code name(err)}, message "code: strerror". */
    public static String errnoFailureReason(String origin, int err) {
        String code = name(err);
        return failureReason(origin, code, code + ": " + strerror(err));
    }

    /** {@code isMarkedReason} (Core.cpp:146-148). */
    public static boolean isMarkedReason(String reason) {
        return !reason.isEmpty() && (reason.charAt(0) == FAILED_MARKER || reason.charAt(0) == ENDED_MARKER);
    }

    private static boolean isTlsCode(String code) {
        return code.startsWith("ERR_SSL_") || code.startsWith("ERR_TLS_") || code.startsWith("CERT_")
                || code.contains("_CERT") || code.equals("UNABLE_TO_VERIFY_LEAF_SIGNATURE");
    }

    /** {@code socketFailureReason} (Core.cpp:165-176), {@code err} an errno or 0. */
    public static String socketFailureReason(int err, String reason) {
        if (isMarkedReason(reason)) {
            return reason;
        }
        if (reason.isEmpty()) {
            return errnoFailureReason("socket", err != 0 ? err : EIO);
        }
        if (reason.equals("socket closed")) {
            return failureReason("socket", "ECANCELED", reason);
        }
        if (reason.equals("upgraded to WebSocket")) {
            return failureReason("socket", "ECO_TAKEN_OVER", reason);
        }
        String code;
        if (reason.startsWith("read ")) {
            code = reason.substring(5);
        } else if (reason.startsWith("write ")) {
            code = reason.substring(6);
        } else {
            code = err != 0 ? name(err) : "";
        }
        return failureReason(isTlsCode(code) ? "tls" : "socket", code, reason);
    }

    /** {@code websocketFailureReason} (Core.cpp:178-186). */
    public static String websocketFailureReason(int err, String reason) {
        if (isMarkedReason(reason)) {
            return reason;
        }
        if (reason.equals("heartbeat ETIMEDOUT")) {
            return failureReason("websocket", "ECO_WS_HEARTBEAT", reason);
        }
        if (reason.startsWith("ERR_WS_")) {
            int colon = reason.indexOf(':');
            return failureReason("websocket", colon < 0 ? reason : reason.substring(0, colon), reason);
        }
        return socketFailureReason(err, reason);
    }

    // =============================================================================================
    // Elm values (eco thread)
    // =============================================================================================

    /** The FErr {@code ( code, message )}. */
    public static Object ferr(String code, String message) {
        return Rt.tuple2(Rt.fromJavaString(code), Rt.fromJavaString(message));
    }

    /** {@code failFErr} (Core.cpp:85-92): a Task failing with the FErr {@code ( code, message )}. */
    public static Task failFErr(String code, String message) {
        return Task.fail(ferr(code, message));
    }

    /** {@code failErrno} (Core.cpp:94-97): the FErr {@code ( name(err), strerror(err) )}. */
    public static Task failErrno(int err) {
        return failFErr(name(err), strerror(err));
    }

    /** The FErr node's file kernels fail with (FileSystem.cpp {@code failRes}): name and {@link #nodeMessage}. */
    public static Task failNode(int err, String syscall, String path) {
        return failFErr(name(err), nodeMessage(err, syscall, path));
    }

    /** {@code failSErr} (Core.cpp:99-103): a Task failing with {@code ( kind, reason )}. */
    public static Task failSErr(long kind, String reason) {
        return Task.fail(Shapes.tuple2JO(kind, Rt.fromJavaString(reason)));
    }

    /**
     * {@code failRun} (Core.cpp:105-118): a Task failing with
     * {@code ( kind, code, ( exitCode, stdout, stderr ) )}; the byte arrays are handed over.
     */
    public static Task failRun(long kind, String code, long exitCode, byte[] out, byte[] err) {
        Object inner = Shapes.tuple3JOO(exitCode, ElmBytes.wrap(out), ElmBytes.wrap(err));
        return Task.fail(Shapes.tuple3JOO(kind, Rt.fromJavaString(code), inner));
    }

    /**
     * The classification tag of the eco/kernel IO error tuple for {@code err}
     * ({@code ioErrorTagFromErrno}, KernelHelpers.hpp; {@code Eco.IO.Error.tagFromCode}): 1 FileNotFound,
     * 2 PermissionDenied, 3 NotADirectory, 4 IsADirectory, 5 AlreadyExists, 6 NoSpaceLeft,
     * 7 TooManyOpenFiles, 8 BrokenPipe, 9 BadFileDescriptor, 0 anything else.
     */
    public static long ioErrorTag(int err) {
        return switch (err) {
            case ENOENT -> 1;
            case EACCES, EPERM -> 2;
            case ENOTDIR -> 3;
            case EISDIR -> 4;
            case EEXIST -> 5;
            case ENOSPC -> 6;
            case EMFILE, ENFILE -> 7;
            case EPIPE -> 8;
            case EBADF -> 9;
            default -> 0;
        };
    }

    /** The eco/kernel IO error tuple {@code ( tag, path, message )} (KernelHelpers.hpp {@code taskFailIO}). */
    public static Object ioErrorTuple(long tag, String path, String message) {
        return Shapes.tuple3JOO(tag, Rt.fromJavaString(path), Rt.fromJavaString(message));
    }

    /** {@code taskFailIO}: a Task failing with the IO error tuple. */
    public static Task failIO(long tag, String path, String message) {
        return Task.fail(ioErrorTuple(tag, path, message));
    }
}
