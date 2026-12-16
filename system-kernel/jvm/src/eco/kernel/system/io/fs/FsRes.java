package eco.kernel.system.io.fs;

import java.nio.channels.FileChannel;
import java.util.List;

/**
 * The outcome of one FileSystem worker operation, plain Java data a service thread may build (E4):
 * native {@code FsRes} (system-kernel/src/eco-system/FileSystem/FileSystem.hpp:62-104). A failure
 * when {@link #err} is not 0 or {@link #code} is not null; otherwise {@link #kind} says which member holds
 * the value.
 */
public final class FsRes {
    /** What a success carries (FileSystem.hpp:66-69). */
    public enum Kind { UNIT, INT, STR, BYTES, INTS, DIR, READ_STREAM, WRITE_STREAM }

    public Kind kind = Kind.UNIT;
    /** Failure: an errno, or 0 with {@link #code} set. */
    public int err;
    /** A non-errno failure code such as {@code "ERR_FS_EISDIR"}, with {@link #message}; else null. */
    public String code;
    public String message = "";
    /** The call named in the node-style message; "" names none. */
    public String syscall = "";
    /** The path quoted in the node-style message; "" quotes none. */
    public String path = "";

    public long n;
    public String str;
    public byte[] bytes;
    public long[] ints;
    /** {@link Kind#DIR}: names and entity codes, already sorted. */
    public List<String> names;
    public long[] entities;
    /** A stream kind's open channel, handed to the Stream kernels on the eco thread. */
    public FileChannel channel;
    public long readLimit = -1;
    public boolean truncateOnClose;
    public boolean syncOnClose;

    /** A Unit success. */
    public static FsRes unit() {
        return new FsRes();
    }

    /** {@code FsRes::fail}: errno {@code e} from call {@code sc} quoting {@code p}. */
    public static FsRes fail(int e, String sc, String p) {
        FsRes r = new FsRes();
        r.err = e;
        r.syscall = sc;
        r.path = p == null ? "" : p;
        return r;
    }

    public boolean failed() {
        return err != 0 || code != null;
    }
}
