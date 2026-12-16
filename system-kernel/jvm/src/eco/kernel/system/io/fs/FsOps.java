package eco.kernel.system.io.fs;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.channels.NonReadableChannelException;
import java.nio.channels.NonWritableChannelException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.DirectoryStream;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.LinkOption;
import java.nio.file.OpenOption;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributeView;
import java.nio.file.attribute.BasicFileAttributes;
import java.nio.file.attribute.FileTime;
import java.nio.file.attribute.PosixFilePermission;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.EnumSet;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.TimeUnit;

/**
 * The FileSystem worker operations, run on service threads: a port of
 * system-kernel/src/eco-system/FileSystem/FileSystemOps.cpp (POSIX) over {@code java.nio.file}. Each
 * reads only plain arguments and returns an {@link FsRes}; none touches an Elm value (E4).
 *
 * <p>As natively (FileSystemOps.cpp:7-14), a failure carries the errno and the name of the call node would
 * report ({@code stat}/{@code lstat}, {@code scandir}, {@code rm}, {@code copyfile}...) and the path node
 * would quote; a stat result is the 11 Ints {@code entity, dev, uid, gid, size, blksize, blocks, atimeMs,
 * mtimeMs, ctimeMs, birthtimeMs}; entities are 0 File, 1 Directory, 2 Socket, 3 Symlink, 4 Device, 5 Pipe.
 * The errno of a Java failure is reconstructed by {@link Errno#errnoOf} (the JDK's reason text is glibc's
 * {@code strerror}).
 *
 * <p>JVM differences (E8), each documented at its operation: the handle operations {@code fstat},
 * {@code fchmod}, {@code fchown} and {@code futimes} act on the path the handle was opened with (Java
 * channels expose no descriptor), so after a rename or unlink of that path they act on whatever the path
 * names then; {@code st_blksize}/{@code st_blocks} are estimated (4096, size rounded up to 4096 in
 * 512-byte units), since the JDK gives neither; the birth time is the
 * JDK's {@code creationTime}, which is the {@code statx} birth time where the file system records one.
 */
public final class FsOps {
    private FsOps() {}

    private static final int CHUNK = 64 * 1024;

    // =============================================================================================
    // Helpers
    // =============================================================================================

    /** The errno of a Java failure, with the channel cases NIO reports as unchecked exceptions. */
    static int errnoOf(Throwable t) {
        if (t instanceof NonWritableChannelException || t instanceof NonReadableChannelException) {
            return Errno.EBADF;
        }
        if (t instanceof AtomicMoveNotSupportedException) {
            return Errno.EXDEV;
        }
        if (t instanceof InvalidPathException) {
            return Errno.ENOENT;
        }
        if (t instanceof UncheckedIOException u) {
            return Errno.errnoOf(u.getCause());
        }
        return Errno.errnoOf(t);
    }

    /**
     * The Path for {@code s}. The empty string names nothing natively (every call fails with ENOENT), but
     * {@code Path.of("")} is the working directory: callers check {@link #isEmptyPath} first.
     */
    static Path path(String s) {
        return Path.of(s);
    }

    static boolean isEmptyPath(String s) {
        return s.isEmpty() || s.indexOf('\0') >= 0;
    }

    private static LinkOption[] follow(boolean follow) {
        return follow ? new LinkOption[0] : new LinkOption[] {LinkOption.NOFOLLOW_LINKS};
    }

    /** {@code entityFromMode} (FileSystemOps.cpp:47-54). */
    static long entityFromMode(int m) {
        switch (m & 0170000) {
            case 0100000: return 0;
            case 0040000: return 1;
            case 0010000: return 5;
            case 0140000: return 2;
            case 0120000: return 3;
            default: return 4;
        }
    }

    private static long millis(Object t) {
        return ((FileTime) t).to(TimeUnit.MILLISECONDS);
    }

    /**
     * {@code statList} (FileSystemOps.cpp:96-140) of {@code p}, following a final symlink when
     * {@code follow}. Throws the failure.
     */
    static long[] statList(String p, boolean follow) throws IOException {
        Map<String, Object> a = Files.readAttributes(path(p), "unix:*", follow(follow));
        int mode = (Integer) a.get("mode");
        long size = (Long) a.get("size");
        // JVM difference: the JDK has no st_blksize or st_blocks, so they are estimated: a 4096-byte block,
        // the size rounded up to whole blocks, counted in 512-byte units.
        long blksize = 4096;
        long blocks = (size + 4095) / 4096 * 8;
        long ctime = millis(a.get("ctime"));
        Object birth = a.get("creationTime");
        long birthMs = birth == null ? ctime : millis(birth);
        return new long[] {
            entityFromMode(mode), (Long) a.get("dev"), (Integer) a.get("uid"), (Integer) a.get("gid"), size,
            blksize, blocks, millis(a.get("lastAccessTime")), millis(a.get("lastModifiedTime")), ctime, birthMs,
        };
    }

    private static FsRes ints(long[] v) {
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.INTS;
        r.ints = v;
        return r;
    }

    private static FsRes str(String s) {
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.STR;
        r.str = s;
        return r;
    }

    private static void writeAll(FileChannel ch, byte[] data, long offset) throws IOException {
        ByteBuffer b = ByteBuffer.wrap(data);
        long at = offset;
        while (b.hasRemaining()) {
            int w = offset >= 0 ? ch.write(b, at) : ch.write(b);
            at += w;
        }
    }

    /** {@code writeWhole} (FileSystemOps.cpp:177-185): a failing open is "open", a failing write or close {@code sc}. */
    private static FsRes writeWhole(String p, byte[] data, boolean append, String sc) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "open", p);
        }
        FileChannel ch;
        try {
            ch = FileChannel.open(path(p), StandardOpenOption.WRITE, StandardOpenOption.CREATE,
                    append ? StandardOpenOption.APPEND : StandardOpenOption.TRUNCATE_EXISTING);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "open", p);
        }
        int e = 0;
        try {
            writeAll(ch, data, -1);
        } catch (IOException | RuntimeException ex) {
            e = errnoOf(ex);
        }
        try {
            ch.close();
        } catch (IOException ex) {
            if (e == 0) {
                e = errnoOf(ex);
            }
        }
        return e != 0 ? FsRes.fail(e, sc, p) : FsRes.unit();
    }

    // =============================================================================================
    // Path operations
    // =============================================================================================

    /** {@code opStat}: reported as {@code stat} or {@code lstat}. */
    public static FsRes stat(String p, boolean resolveLink) {
        String sc = resolveLink ? "stat" : "lstat";
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, sc, p);
        }
        try {
            return ints(statList(p, resolveLink));
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), sc, p);
        }
    }

    /** {@code opAccess}: {@code mode} is node's 4 read, 2 write, 1 execute; 0 checks existence ({@code access(2)}). */
    public static FsRes access(String p, long mode) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "access", p);
        }
        List<java.nio.file.AccessMode> modes = new ArrayList<>();
        if ((mode & 4) != 0) {
            modes.add(java.nio.file.AccessMode.READ);
        }
        if ((mode & 2) != 0) {
            modes.add(java.nio.file.AccessMode.WRITE);
        }
        if ((mode & 1) != 0) {
            modes.add(java.nio.file.AccessMode.EXECUTE);
        }
        try {
            Path pp = path(p);
            pp.getFileSystem().provider().checkAccess(pp, modes.toArray(new java.nio.file.AccessMode[0]));
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "access", p);
        }
    }

    /** {@code opChmod}: sets the mode bits ({@code chmod(2)}, following links). */
    public static FsRes chmod(String p, long mode) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "chmod", p);
        }
        try {
            Files.setAttribute(path(p), "unix:mode", (int) (mode & 07777));
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "chmod", p);
        }
    }

    /**
     * {@code opChown}: {@code chown}, or {@code lchown} when not {@code resolveLink}. The JDK sets the uid
     * and the gid in two calls; a uid or gid of -1 is left unchanged, as {@code chown(2)} does.
     */
    public static FsRes chown(String p, boolean resolveLink, long uid, long gid) {
        String sc = resolveLink ? "chown" : "lchown";
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, sc, p);
        }
        try {
            setOwner(path(p), resolveLink, uid, gid);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), sc, p);
        }
    }

    private static void setOwner(Path pp, boolean follow, long uid, long gid) throws IOException {
        if ((int) uid != -1) {
            Files.setAttribute(pp, "unix:uid", (int) uid, follow(follow));
        }
        if ((int) gid != -1) {
            Files.setAttribute(pp, "unix:gid", (int) gid, follow(follow));
        }
        if ((int) uid == -1 && (int) gid == -1) {
            Files.readAttributes(pp, BasicFileAttributes.class, follow(follow));   // existence, as chown(2)
        }
    }

    /** {@code opUtimes}: whole seconds; {@code utime}, or {@code lutime} on the link itself. */
    public static FsRes utimes(String p, boolean resolveLink, long atime, long mtime) {
        String sc = resolveLink ? "utime" : "lutime";
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, sc, p);
        }
        try {
            setTimes(path(p), resolveLink, atime, mtime);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), sc, p);
        }
    }

    private static void setTimes(Path pp, boolean follow, long atime, long mtime) throws IOException {
        BasicFileAttributeView v = Files.getFileAttributeView(pp, BasicFileAttributeView.class, follow(follow));
        v.setTimes(FileTime.from(mtime, TimeUnit.SECONDS), FileTime.from(atime, TimeUnit.SECONDS), null);
    }

    /** {@code opRename}: {@code rename(2)}; a failure quotes the destination. */
    public static FsRes rename(String from, String to) {
        if (isEmptyPath(from) || isEmptyPath(to)) {
            return FsRes.fail(Errno.ENOENT, "rename", to);
        }
        try {
            Files.move(path(from), path(to), StandardCopyOption.ATOMIC_MOVE);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "rename", to);
        }
    }

    /** {@code opRealpath}: the absolute path with every symlink resolved. */
    public static FsRes realpath(String p) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "realpath", p);
        }
        try {
            return str(path(p).toRealPath().toString());
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "realpath", p);
        }
    }

    /**
     * {@code opCopyFile}: copies {@code src} to {@code dst} (replaced) with {@code src}'s mode bits; EISDIR
     * when {@code src} is a directory; every failure is {@code copyfile} quoting {@code dst}.
     */
    public static FsRes copyFile(String src, String dst) {
        if (isEmptyPath(src) || isEmptyPath(dst)) {
            return FsRes.fail(Errno.ENOENT, "copyfile", dst);
        }
        FileChannel in;
        try {
            in = FileChannel.open(path(src), StandardOpenOption.READ);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "copyfile", dst);
        }
        FsRes r = copyBody(in, src, dst);
        try {
            in.close();
        } catch (IOException ignored) {
            // the input's close is not checked natively either
        }
        return r;
    }

    private static FsRes copyBody(FileChannel inCh, String src, String dst) {
        Map<String, Object> a;
        try {
            a = Files.readAttributes(path(src), "unix:mode");
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "copyfile", dst);
        }
        int mode = (Integer) a.get("mode");
        if ((mode & 0170000) == 0040000) {
            return FsRes.fail(Errno.EISDIR, "copyfile", dst);
        }
        FileChannel out;
        try {
            out = FileChannel.open(path(dst), EnumSet.of(StandardOpenOption.WRITE, StandardOpenOption.CREATE,
                    StandardOpenOption.TRUNCATE_EXISTING), PosixFilePermissions.asFileAttribute(perms(mode)));
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "copyfile", dst);
        }
        int e = 0;
        try {
            ByteBuffer buf = ByteBuffer.allocate(CHUNK);
            while (inCh.read(buf) > 0) {
                buf.flip();
                while (buf.hasRemaining()) {
                    out.write(buf);
                }
                buf.clear();
            }
            Files.setAttribute(path(dst), "unix:mode", mode & 07777);
        } catch (IOException | RuntimeException ex) {
            e = errnoOf(ex);
        }
        try {
            out.close();
        } catch (IOException ex) {
            if (e == 0) {
                e = errnoOf(ex);
            }
        }
        return e != 0 ? FsRes.fail(e, "copyfile", dst) : FsRes.unit();
    }

    private static Set<PosixFilePermission> perms(int mode) {
        Set<PosixFilePermission> s = new HashSet<>();
        PosixFilePermission[] all = PosixFilePermission.values();   // OWNER_READ .. OTHERS_EXECUTE
        for (int i = 0; i < 9; i++) {
            if ((mode & (0400 >> i)) != 0) {
                s.add(all[i]);
            }
        }
        return s;
    }

    /** {@code opAppendFile}: creates if needed; a failing write is {@code write}. */
    public static FsRes appendFile(String p, byte[] data) {
        return writeWhole(p, data, true, "write");
    }

    /** {@code opWriteFile}: replaces the contents, creating if needed. */
    public static FsRes writeFile(String p, byte[] data) {
        return writeWhole(p, data, false, "write");
    }

    /** {@code opReadFile}: the whole contents as Bytes; a failing open is {@code open}, a failing read {@code read}. */
    public static FsRes readFile(String p) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "open", p);
        }
        FileChannel ch;
        try {
            ch = FileChannel.open(path(p), StandardOpenOption.READ);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "open", p);
        }
        int e = 0;
        byte[] data = new byte[0];
        try (FileChannel c = ch) {
            long size = 0;
            try {
                size = c.size();
            } catch (IOException ignored) {
                // not a regular file: grow as we read
            }
            if (size > MAX_ARRAY) {
                return tooLarge();
            }
            // Sized to the file, so a file that does not change while read lands in its final array with no
            // copy (the Bytes, and a String decoded from it, then keep it); a one-byte probe sees the end.
            byte[] buf = new byte[size > 0 ? (int) size : CHUNK];
            int len = 0;
            byte[] probe = new byte[1];
            for (;;) {
                if (len == buf.length) {
                    int n = c.read(ByteBuffer.wrap(probe));
                    if (n < 0) {
                        break;
                    }
                    if (n == 0) {
                        continue;
                    }
                    if (len >= MAX_ARRAY) {
                        return tooLarge();
                    }
                    buf = Arrays.copyOf(buf, (int) Math.min(Math.max((long) buf.length * 2, CHUNK), MAX_ARRAY));
                    buf[len++] = probe[0];
                    continue;
                }
                int n = c.read(ByteBuffer.wrap(buf, len, Math.min(buf.length - len, CHUNK * 16)));
                if (n < 0) {
                    break;
                }
                len += n;
            }
            data = len == buf.length ? buf : Arrays.copyOf(buf, len);
        } catch (IOException | RuntimeException ex) {
            e = errnoOf(ex);
        } catch (OutOfMemoryError ex) {
            return tooLarge();
        }
        if (e != 0) {
            return FsRes.fail(e, "read", p);
        }
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.BYTES;
        r.bytes = data;
        return r;
    }

    /** The largest Bytes value a JVM array holds. */
    static final int MAX_ARRAY = Integer.MAX_VALUE - 16;

    /**
     * The failure of a read whose result cannot be held: natively the reserve of the result string throws
     * {@code std::bad_alloc}, which the kernel guard turns into the FErr {@code ( "EIO", what() )}
     * (Core.hpp {@code failureFor}); a JVM array is limited to 2^31 bytes, so this happens sooner.
     */
    private static FsRes tooLarge() {
        FsRes r = new FsRes();
        r.code = "EIO";
        r.message = "std::bad_alloc";
        return r;
    }

    /** Sets the length of {@code ch}'s file to {@code len}, growing it with zeros as {@code ftruncate(2)} does. */
    static void setLength(FileChannel ch, long len) throws IOException {
        if (len < 0) {
            throw new IOException(Errno.strerror(Errno.EINVAL));
        }
        long size = ch.size();
        if (len < size) {
            ch.truncate(len);
        } else if (len > size) {
            ch.write(ByteBuffer.wrap(new byte[1]), len - 1);
        }
    }

    /** {@code opTruncate}: sets the length of file {@code p} ({@code truncate(2)}, which never creates). */
    public static FsRes truncate(String p, long length) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "truncate", p);
        }
        try (FileChannel ch = FileChannel.open(path(p), StandardOpenOption.WRITE)) {
            setLength(ch, length);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "truncate", p);
        }
    }

    /**
     * {@code opRemove}: removes {@code p} without following a final symlink; a directory only when
     * {@code recursive} (with its contents), else the code {@code ERR_FS_EISDIR}; failures are {@code rm}.
     */
    public static FsRes remove(String p, boolean recursive) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "rm", p);
        }
        Path pp = path(p);
        BasicFileAttributes a;
        try {
            a = Files.readAttributes(pp, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "rm", p);
        }
        if (a.isDirectory()) {
            if (!recursive) {
                FsRes r = new FsRes();
                r.code = "ERR_FS_EISDIR";
                r.message = "Path is a directory: rm returned EISDIR (is a directory) " + p;
                return r;
            }
            try {
                Files.walkFileTree(pp, new SimpleFileVisitor<Path>() {
                    @Override
                    public FileVisitResult visitFile(Path f, BasicFileAttributes at) throws IOException {
                        Files.delete(f);
                        return FileVisitResult.CONTINUE;
                    }

                    @Override
                    public FileVisitResult postVisitDirectory(Path d, IOException exc) throws IOException {
                        if (exc != null) {
                            throw exc;
                        }
                        Files.delete(d);
                        return FileVisitResult.CONTINUE;
                    }
                });
                return FsRes.unit();
            } catch (IOException | RuntimeException e) {
                return FsRes.fail(errnoOf(e), "rm", p);
            }
        }
        try {
            Files.delete(pp);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "rm", p);
        }
    }

    /**
     * {@code opListDirectory}: the entries other than . and .., with their entity codes (a symlink as
     * Symlink; a type that cannot be read is File), sorted by name in byte order ({@code strcmp} on UTF-8);
     * failures are {@code scandir}.
     */
    public static FsRes listDirectory(String p) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "scandir", p);
        }
        List<String> names = new ArrayList<>();
        try (DirectoryStream<Path> ds = Files.newDirectoryStream(path(p))) {
            for (Path e : ds) {
                names.add(e.getFileName().toString());
            }
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "scandir", p);
        }
        String[] arr = names.toArray(new String[0]);
        byte[][] keys = new byte[arr.length][];
        Integer[] order = new Integer[arr.length];
        for (int i = 0; i < arr.length; i++) {
            keys[i] = arr[i].getBytes(StandardCharsets.UTF_8);
            order[i] = i;
        }
        Arrays.sort(order, (x, y) -> Arrays.compareUnsigned(keys[x], keys[y]));
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.DIR;
        r.names = new ArrayList<>(arr.length);
        r.entities = new long[arr.length];
        Path dir = path(p);
        for (int i = 0; i < arr.length; i++) {
            String name = arr[order[i]];
            r.names.add(name);
            long kind = 0;
            try {
                int mode = (Integer) Files.getAttribute(dir.resolve(name), "unix:mode", LinkOption.NOFOLLOW_LINKS);
                kind = entityFromMode(mode);
            } catch (IOException | RuntimeException e) {
                kind = 0;
            }
            r.entities[i] = kind;
        }
        return r;
    }

    /** {@code mkdirRecursive} (FileSystemOps.cpp:191-218): 0, or the errno. */
    static int mkdirRecursive(String p) {
        if (p.isEmpty()) {
            return Errno.ENOENT;
        }
        int e = mkdir(p);
        if (e == 0) {
            return 0;
        }
        if (e == Errno.EEXIST) {
            return isDir(p) ? 0 : Errno.EEXIST;
        }
        if (e != Errno.ENOENT) {
            return e;
        }
        String parent = p;
        while (parent.length() > 1 && parent.endsWith("/")) {
            parent = parent.substring(0, parent.length() - 1);
        }
        int slash = parent.lastIndexOf('/');
        if (slash < 0) {
            return Errno.ENOENT;
        }
        parent = parent.substring(0, slash == 0 ? 1 : slash);
        if (parent.equals(p)) {
            return Errno.ENOENT;
        }
        int pe = mkdirRecursive(parent);
        if (pe != 0) {
            return pe;
        }
        e = mkdir(p);
        if (e == 0) {
            return 0;
        }
        if (e == Errno.EEXIST && isDir(p)) {
            return 0;
        }
        return e;
    }

    private static boolean isDir(String p) {
        return Files.isDirectory(path(p));
    }

    /** {@code mkdir(p, 0777)}: 0 or the errno. */
    private static int mkdir(String p) {
        try {
            Files.createDirectory(path(p));
            return 0;
        } catch (IOException | RuntimeException e) {
            return errnoOf(e);
        }
    }

    /** {@code opMakeDirectory}: with ancestors when {@code recursive} (an existing directory is then fine). */
    public static FsRes makeDirectory(String p, boolean recursive) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "mkdir", p);
        }
        int e = recursive ? mkdirRecursive(p) : mkdir(p);
        return e != 0 ? FsRes.fail(e, "mkdir", p) : FsRes.unit();
    }

    private static final String TEMP_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    private static final SecureRandom RANDOM = new SecureRandom();

    /**
     * {@code opMakeTempDirectory}: {@code mkdtemp(prefix + "XXXXXX")}, a new directory of mode 0700 whose
     * name ends in six random letters or digits; failures are {@code mkdtemp} quoting {@code prefix}.
     */
    public static FsRes makeTempDirectory(String prefix) {
        int last = Errno.EEXIST;
        for (int attempt = 0; attempt < 62 * 62 * 62; attempt++) {
            StringBuilder sb = new StringBuilder(prefix);
            for (int i = 0; i < 6; i++) {
                sb.append(TEMP_CHARS.charAt(RANDOM.nextInt(TEMP_CHARS.length())));
            }
            String p = sb.toString();
            try {
                Files.createDirectory(path(p), PosixFilePermissions.asFileAttribute(perms(0700)));
                return str(p);
            } catch (FileAlreadyExistsException e) {
                last = Errno.EEXIST;
            } catch (IOException | RuntimeException e) {
                return FsRes.fail(errnoOf(e), "mkdtemp", prefix);
            }
        }
        return FsRes.fail(last, "mkdtemp", prefix);
    }

    /** {@code opLink}: hard link {@code dst} to {@code src}; a failure quotes {@code dst}. */
    public static FsRes link(String src, String dst) {
        if (isEmptyPath(src) || isEmptyPath(dst)) {
            return FsRes.fail(Errno.ENOENT, "link", dst);
        }
        try {
            Files.createLink(path(dst), path(src));
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "link", dst);
        }
    }

    /** {@code opSymlink}: symlink {@code dst} whose target is the text {@code src}; a failure quotes {@code dst}. */
    public static FsRes symlink(String src, String dst) {
        if (isEmptyPath(dst) || src.indexOf('\0') >= 0) {
            return FsRes.fail(Errno.ENOENT, "symlink", dst);
        }
        try {
            Files.createSymbolicLink(path(dst), path(src));
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "symlink", dst);
        }
    }

    /** {@code opReadLink}: the target text of symlink {@code p}. */
    public static FsRes readLink(String p) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "readlink", p);
        }
        try {
            return str(Files.readSymbolicLink(path(p)).toString());
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "readlink", p);
        }
    }

    /** {@code opUnlink}: removes the name {@code p}; a directory fails with EISDIR, as {@code unlink(2)} on Linux. */
    public static FsRes unlink(String p) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "unlink", p);
        }
        Path pp = path(p);
        try {
            if (Files.readAttributes(pp, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS).isDirectory()) {
                return FsRes.fail(Errno.EISDIR, "unlink", p);
            }
            Files.delete(pp);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "unlink", p);
        }
    }

    // =============================================================================================
    // File handles
    // =============================================================================================

    /** {@code parseOpenFlags} (FileSystemOps.cpp:222-231): the options of r, r+, w, wx, w+, wx+, else null. */
    static Set<OpenOption> openFlags(String f) {
        StandardOpenOption R = StandardOpenOption.READ, W = StandardOpenOption.WRITE,
                C = StandardOpenOption.CREATE, T = StandardOpenOption.TRUNCATE_EXISTING,
                X = StandardOpenOption.CREATE_NEW;
        switch (f) {
            case "r": return Set.of(R);
            case "r+": return Set.of(R, W);
            case "w": return Set.of(W, C, T);
            case "wx": return Set.of(W, X, T);
            case "w+": return Set.of(R, W, C, T);
            case "wx+": return Set.of(R, W, X, T);
            default: return null;
        }
    }

    /** {@code opOpen}: opens {@code p} with node flag string {@code flags}; any other string fails with EINVAL. */
    public static FsRes open(String p, String flags, FileChannel[] out) {
        Set<OpenOption> opts = openFlags(flags);
        if (opts == null) {
            return FsRes.fail(Errno.EINVAL, "open", p);
        }
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "open", p);
        }
        try {
            out[0] = FileChannel.open(path(p), opts);
            FsRes r = new FsRes();
            r.kind = FsRes.Kind.INT;
            return r;
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "open", p);
        }
    }

    /** {@code opClose}. */
    public static FsRes close(FileChannel ch) {
        try {
            ch.close();
            return FsRes.unit();
        } catch (IOException e) {
            return FsRes.fail(errnoOf(e), "close", "");
        }
    }

    /**
     * {@code opFstat}. JVM: the stat of the path the handle was opened with, following links (a Java
     * channel has no descriptor to {@code fstat}); after that path is renamed or removed this differs.
     */
    public static FsRes fstat(OpenHandles.Entry h) {
        try {
            if (!h.channel.isOpen()) {
                return FsRes.fail(Errno.EBADF, "fstat", "");
            }
            return ints(statList(h.path, true));
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "fstat", "");
        }
    }

    /** {@code opFchmod}. JVM: {@code chmod} of the path the handle was opened with (see {@link #fstat}). */
    public static FsRes fchmod(OpenHandles.Entry h, long mode) {
        try {
            Files.setAttribute(path(h.path), "unix:mode", (int) (mode & 07777));
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "fchmod", "");
        }
    }

    /** {@code opFchown}. JVM: {@code chown} of the path the handle was opened with (see {@link #fstat}). */
    public static FsRes fchown(OpenHandles.Entry h, long uid, long gid) {
        try {
            setOwner(path(h.path), true, uid, gid);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "fchown", "");
        }
    }

    /** {@code opFutimes}. JVM: {@code utimes} of the path the handle was opened with (see {@link #fstat}). */
    public static FsRes futimes(OpenHandles.Entry h, long atime, long mtime) {
        try {
            setTimes(path(h.path), true, atime, mtime);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "futime", "");
        }
    }

    /**
     * {@code opReadFromOffset}: up to {@code length} bytes from {@code offset} (negative: 0) without moving
     * the position; a negative length reads to the end.
     */
    public static FsRes readFromOffset(OpenHandles.Entry h, long offset, long length) {
        long off = offset < 0 ? 0 : offset;
        long want = length < 0 ? Long.MAX_VALUE : length;
        byte[] data = new byte[(int) Math.min(want, CHUNK)];
        int len = 0;
        try {
            while (len < want) {
                if (len == data.length) {
                    data = Arrays.copyOf(data, (int) Math.min(Math.min((long) data.length * 2, want),
                            Integer.MAX_VALUE - 16));
                }
                int n = h.channel.read(ByteBuffer.wrap(data, len, Math.min(data.length - len, CHUNK)), off + len);
                if (n <= 0) {
                    break;
                }
                len += n;
            }
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "read", "");
        }
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.BYTES;
        r.bytes = len == data.length ? data : Arrays.copyOf(data, len);
        return r;
    }

    /** {@code opWriteFromOffset}: all of {@code data} at {@code offset}, or at the position (advancing it) when negative. */
    public static FsRes writeFromOffset(OpenHandles.Entry h, long offset, byte[] data) {
        try {
            writeAll(h.channel, data, offset < 0 ? -1 : offset);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "write", "");
        }
    }

    /** {@code opFtruncate}. */
    public static FsRes ftruncate(OpenHandles.Entry h, long length) {
        try {
            setLength(h.channel, length);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            int err = errnoOf(e);
            return FsRes.fail(err == Errno.EBADF ? Errno.EINVAL : err, "ftruncate", "");
        }
    }

    /** {@code opFsync}: {@code force(true)}. */
    public static FsRes fsync(OpenHandles.Entry h) {
        try {
            h.channel.force(true);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "fsync", "");
        }
    }

    /** {@code opFdatasync}: {@code force(false)}. */
    public static FsRes fdatasync(OpenHandles.Entry h) {
        try {
            h.channel.force(false);
            return FsRes.unit();
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "fdatasync", "");
        }
    }

    // =============================================================================================
    // File streams
    // =============================================================================================

    /**
     * {@code opReadFileStream}: opens {@code p} for reading at {@code start} (negative: 0); a non-negative
     * {@code endInclusive} limits the bytes read; a directory fails with EISDIR as {@code read}.
     */
    public static FsRes readFileStream(String p, long start, long endInclusive) {
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "open", p);
        }
        FileChannel ch;
        try {
            ch = FileChannel.open(path(p), StandardOpenOption.READ);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "open", p);
        }
        try {
            if (Files.isDirectory(path(p))) {
                ch.close();
                return FsRes.fail(Errno.EISDIR, "read", p);
            }
            long s = start < 0 ? 0 : start;
            if (s > 0) {
                ch.position(s);
            }
            FsRes r = new FsRes();
            r.kind = FsRes.Kind.READ_STREAM;
            r.channel = ch;
            if (endInclusive >= 0) {
                r.readLimit = endInclusive >= s ? endInclusive - s + 1 : 0;
            }
            return r;
        } catch (IOException | RuntimeException e) {
            try {
                ch.close();
            } catch (IOException ignored) {
                // already failing
            }
            return FsRes.fail(errnoOf(e), "read", p);
        }
    }

    /**
     * {@code opWriteFileStream}: {@code mode} bits 0-1 Replace (0, 3) / ReplaceFrom (1, at
     * {@code position}, truncated at close) / Append (2); bit 2 createNew; bit 3 sync at close.
     */
    public static FsRes writeFileStream(String p, long mode, long position) {
        long m = mode & 0x3;
        boolean createNew = (mode & 0x4) != 0;
        boolean syncOnClose = (mode & 0x8) != 0;
        Set<OpenOption> opts = new HashSet<>();
        boolean truncateOnClose = false;
        if (m == 1) {
            opts.add(StandardOpenOption.READ);
            opts.add(StandardOpenOption.WRITE);
            truncateOnClose = true;
        } else if (m == 2) {
            opts.add(StandardOpenOption.WRITE);
            opts.add(StandardOpenOption.CREATE);
            opts.add(StandardOpenOption.APPEND);
        } else {
            opts.add(StandardOpenOption.WRITE);
            opts.add(StandardOpenOption.CREATE);
            opts.add(StandardOpenOption.TRUNCATE_EXISTING);
        }
        if (createNew) {
            opts.remove(StandardOpenOption.CREATE);
            opts.add(StandardOpenOption.CREATE_NEW);
        }
        if (isEmptyPath(p)) {
            return FsRes.fail(Errno.ENOENT, "open", p);
        }
        FileChannel ch;
        try {
            ch = FileChannel.open(path(p), opts);
        } catch (IOException | RuntimeException e) {
            return FsRes.fail(errnoOf(e), "open", p);
        }
        if (m == 1 && position > 0) {
            try {
                ch.position(position);
            } catch (IOException | RuntimeException e) {
                try {
                    ch.close();
                } catch (IOException ignored) {
                    // already failing
                }
                return FsRes.fail(errnoOf(e), "write", p);
            }
        }
        FsRes r = new FsRes();
        r.kind = FsRes.Kind.WRITE_STREAM;
        r.channel = ch;
        r.truncateOnClose = truncateOnClose;
        r.syncOnClose = syncOnClose;
        return r;
    }

    // =============================================================================================
    // Directory getters (eco thread; FileSystem.cpp:367-422)
    // =============================================================================================

    /** {@code homeDirectoryString}: {@code HOME} when set and not empty, else the password database's home. */
    public static String homeDirectory() {
        String h = java.lang.System.getenv("HOME");
        if (h != null && !h.isEmpty()) {
            return h;
        }
        String u = java.lang.System.getProperty("user.home", "");
        return u.equals("?") ? "" : u;
    }

    /** {@code currentWorkingDirectoryString}: the working directory (the JVM's never changes), or ".". */
    public static String currentWorkingDirectory() {
        String d = java.lang.System.getProperty("user.dir");
        return d == null || d.isEmpty() ? "." : d;
    }

    /** {@code tmpDirectoryString}: the first of TMPDIR, TMP, TEMP set and not empty, without trailing '/' (but "/" stays), else "/tmp" ("C:/Windows/Temp" on Windows). */
    public static String tmpDirectory() {
        for (String var : new String[] {"TMPDIR", "TMP", "TEMP"}) {
            String v = java.lang.System.getenv(var);
            if (v != null && !v.isEmpty()) {
                String s = v;
                while (s.length() > 1 && s.endsWith("/")) {
                    s = s.substring(0, s.length() - 1);
                }
                return s;
            }
        }
        return WINDOWS ? "C:/Windows/Temp" : "/tmp";
    }

    /** Whether this is Windows, where FileSystem.cpp takes its {@code _WIN32} branches. */
    private static final boolean WINDOWS =
            java.lang.System.getProperty("os.name", "").toLowerCase(java.util.Locale.ROOT).startsWith("windows");

    /** {@code devNullString} (FileSystem.cpp:401-407). */
    public static String devNull() {
        return WINDOWS ? "//./nul" : "/dev/null";
    }

    /** {@code joinTmp} (FileSystem.cpp:254-257). */
    public static String joinTmp(String tmp, String prefix) {
        return !tmp.isEmpty() && tmp.endsWith("/") ? tmp + prefix : tmp + "/" + prefix;
    }
}
