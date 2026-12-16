package eco.kernel.system;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.Errno;
import eco.kernel.system.io.fs.FileSystemManager;
import eco.kernel.system.io.fs.FsOps;
import eco.kernel.system.io.fs.FsRes;
import eco.kernel.system.io.fs.OpenHandles;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.util.concurrent.Callable;

/**
 * The {@code Eco.Kernel.FileSystem} kernels (eco/system): a port of
 * system-kernel/src/eco-system/FileSystem/FileSystemExports.cpp and FileSystem.cpp. Symbol
 * {@code Eco_Kernel_FileSystem_<name>} binds to {@code <name>} here; each descriptor comes from the
 * kernel's MLIR declaration (Int as {@code long}, everything else, Bool included, as {@code Object}).
 *
 * <p>Every kernel returns a Task and does no IO when called. The four directory getters are synchronous
 * (S-mode, {@code makeBinding}). Every other kernel is P-mode (FileSystem.hpp:3-12): each time its Task
 * runs, the arguments are copied to plain Java data on the eco thread, one worker operation
 * ({@link FsOps}) runs on a service thread, and its {@link FsRes} becomes the Task's result back on the
 * eco thread. A failure is the FErr {@code ( code, message )}, node-style:
 * {@code "ENOENT: no such file or directory, open '/x'"} ({@link Errno#nodeMessage}). As natively, killing
 * the Task does not withdraw a started operation (its kill handle is {@code ()}): the operation runs to
 * its end under its own hold and its result is dropped.
 *
 * <p>Handles ({@code FileSystem.Handle}) are ids in {@link OpenHandles}, never descriptors: an unknown or
 * closing id fails with {@code ( "EBADF", "EBADF: bad file descriptor" )} before anything starts, and a
 * close waits for the operations started before it. The class's static initialiser registers the
 * {@code FileSystem} effect manager (watches) with {@link Managers#provide}.
 */
public final class FileSystem {
    private FileSystem() {}

    static {
        Managers.provide(FileSystemManager.HOME, FileSystemManager::new);
    }

    // =============================================================================================
    // The pool body (fsPoolSubmit, FileSystem.cpp:270-349) and the completion (fsComplete, :176-228)
    // =============================================================================================

    /** The Task for a finished operation (eco thread). */
    static Task complete(FsRes r) {
        if (r.failed()) {
            if (r.code != null) {
                return Errno.failFErr(r.code, r.message);
            }
            return Errno.failNode(r.err, r.syscall, r.path);
        }
        switch (r.kind) {
            case UNIT:
                return Task.succeed(Empty.INSTANCE);
            case INT:
                return Task.succeedJ(r.n);
            case STR:
                return Task.succeed(Rt.fromJavaString(r.str));
            case BYTES:
                return Task.succeed(ElmBytes.wrap(r.bytes));
            case INTS: {
                Object list = Empty.INSTANCE;
                for (int i = r.ints.length - 1; i >= 0; i--) {
                    list = Shapes.cons(r.ints[i], list);
                }
                return Task.succeed(list);
            }
            case DIR: {
                Object list = Empty.INSTANCE;
                for (int i = r.names.size() - 1; i >= 0; i--) {
                    list = Rt.cons(Shapes.tuple2OJ(Rt.fromJavaString(r.names.get(i)), r.entities[i]), list);
                }
                return Task.succeed(list);
            }
            case READ_STREAM:
            case WRITE_STREAM: {
                try {
                    long id = r.kind == FsRes.Kind.READ_STREAM
                            ? Streams.createFileSource(r.channel, r.readLimit)
                            : Streams.createFileSink(r.channel, r.truncateOnClose, r.syncOnClose);
                    return Task.succeedJ(id);
                } catch (RuntimeException e) {
                    try {
                        r.channel.close();
                    } catch (IOException ignored) {
                        // already failing
                    }
                    return Errno.failFErr("EIO", String.valueOf(e.getMessage()));
                }
            }
            default:
                return Task.succeed(Empty.INSTANCE);
        }
    }

    /** The failure for an unexpected Java exception in a worker (ECO_SYSTEM_ASYNC_GUARD: FErr "EIO"). */
    private static Task guard(Throwable t) {
        return Errno.failFErr("EIO", String.valueOf(t.getMessage() != null ? t.getMessage() : t.toString()));
    }

    /** A P-mode Task over a path operation. */
    private static Task pool(Callable<FsRes> op) {
        return Tasks.binding(done -> {
            EventLoop.runOnService(op, r -> done.complete(complete(r)), e -> done.complete(guard(e)));
            return null;
        });
    }

    /** The operation on an open handle. */
    @FunctionalInterface
    private interface HandleOp {
        FsRes run(OpenHandles.Entry h) throws Exception;
    }

    private static Task ebadf() {
        return Errno.failFErr("EBADF", "EBADF: bad file descriptor");
    }

    /** A P-mode Task over a handle operation ({@code FsKind::Handle}). */
    private static Task poolHandle(long id, HandleOp op) {
        return Tasks.binding(done -> {
            OpenHandles.Entry h = OpenHandles.begin(id);
            if (h == null) {
                done.complete(ebadf());
                return null;
            }
            try {
                EventLoop.runOnService(() -> {
                    try {
                        return op.run(h);
                    } finally {
                        OpenHandles.done(id);
                    }
                }, r -> done.complete(complete(r)), e -> done.complete(guard(e)));
            } catch (RuntimeException | Error e) {
                OpenHandles.done(id);
                throw e;
            }
            return null;
        });
    }

    // =============================================================================================
    // Path kernels
    // =============================================================================================

    /** {@code stat : Bool -> String -> Task FErr (List Int)}. */
    public static Object stat(Object resolveLink, Object path) {
        boolean follow = resolveLink == Boolean.TRUE;
        String p = Rt.str(path);
        return pool(() -> FsOps.stat(p, follow));
    }

    /** {@code access : Int -> String -> Task FErr ()}. */
    public static Object access(long mode, Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.access(p, mode));
    }

    /** {@code chmod : Int -> String -> Task FErr ()}. */
    public static Object chmod(long mode, Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.chmod(p, mode));
    }

    /** {@code chown : Bool -> Int -> Int -> String -> Task FErr ()}. */
    public static Object chown(Object resolveLink, long uid, long gid, Object path) {
        boolean follow = resolveLink == Boolean.TRUE;
        String p = Rt.str(path);
        return pool(() -> FsOps.chown(p, follow, uid, gid));
    }

    /** {@code utimes : Bool -> Int -> Int -> String -> Task FErr ()}. */
    public static Object utimes(Object resolveLink, long atime, long mtime, Object path) {
        boolean follow = resolveLink == Boolean.TRUE;
        String p = Rt.str(path);
        return pool(() -> FsOps.utimes(p, follow, atime, mtime));
    }

    /** {@code rename : String -> String -> Task FErr ()}. */
    public static Object rename(Object from, Object to) {
        String f = Rt.str(from);
        String t = Rt.str(to);
        return pool(() -> FsOps.rename(f, t));
    }

    /** {@code realpath : String -> Task FErr String}. */
    public static Object realpath(Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.realpath(p));
    }

    /** {@code copyFile : String -> String -> Task FErr ()}. */
    public static Object copyFile(Object src, Object dest) {
        String s = Rt.str(src);
        String d = Rt.str(dest);
        return pool(() -> FsOps.copyFile(s, d));
    }

    /** {@code appendFile : Bytes -> String -> Task FErr ()}. */
    public static Object appendFile(Object bytes, Object path) {
        byte[] data = ElmBytes.toByteArray(bytes);
        String p = Rt.str(path);
        return pool(() -> FsOps.appendFile(p, data));
    }

    /** {@code readFile : String -> Task FErr Bytes}. */
    public static Object readFile(Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.readFile(p));
    }

    /** {@code writeFile : Bytes -> String -> Task FErr ()}. */
    public static Object writeFile(Object bytes, Object path) {
        byte[] data = ElmBytes.toByteArray(bytes);
        String p = Rt.str(path);
        return pool(() -> FsOps.writeFile(p, data));
    }

    /** {@code truncate : Int -> String -> Task FErr ()}. */
    public static Object truncate(long length, Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.truncate(p, length));
    }

    /** {@code remove : Bool -> String -> Task FErr ()}. */
    public static Object remove(Object recursive, Object path) {
        boolean rec = recursive == Boolean.TRUE;
        String p = Rt.str(path);
        return pool(() -> FsOps.remove(p, rec));
    }

    /** {@code listDirectory : String -> Task FErr (List ( String, Int ))}, sorted by name in byte order. */
    public static Object listDirectory(Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.listDirectory(p));
    }

    /** {@code makeDirectory : Bool -> String -> Task FErr ()}. */
    public static Object makeDirectory(Object recursive, Object path) {
        boolean rec = recursive == Boolean.TRUE;
        String p = Rt.str(path);
        return pool(() -> FsOps.makeDirectory(p, rec));
    }

    /** {@code makeTempDirectory : String -> Task FErr String}: the prefix is placed in {@link #tmpDirectory}. */
    public static Object makeTempDirectory(Object prefix) {
        String pre = Rt.str(prefix);
        return Tasks.binding(done -> {
            String full = FsOps.joinTmp(FsOps.tmpDirectory(), pre);   // eco thread, as natively
            EventLoop.runOnService(() -> FsOps.makeTempDirectory(full), r -> done.complete(complete(r)),
                    e -> done.complete(guard(e)));
            return null;
        });
    }

    /** {@code link : String -> String -> Task FErr ()}. */
    public static Object link(Object src, Object dest) {
        String s = Rt.str(src);
        String d = Rt.str(dest);
        return pool(() -> FsOps.link(s, d));
    }

    /** {@code symlink : String -> String -> Task FErr ()}. */
    public static Object symlink(Object src, Object dest) {
        String s = Rt.str(src);
        String d = Rt.str(dest);
        return pool(() -> FsOps.symlink(s, d));
    }

    /** {@code readLink : String -> Task FErr String}. */
    public static Object readLink(Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.readLink(p));
    }

    /** {@code unlink : String -> Task FErr ()}. */
    public static Object unlink(Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.unlink(p));
    }

    // =============================================================================================
    // Handles
    // =============================================================================================

    /** {@code open : String -> String -> Task FErr Int}: the new handle's id (FsKind::Open). */
    public static Object open(Object flags, Object path) {
        String f = Rt.str(flags);
        String p = Rt.str(path);
        return Tasks.binding(done -> {
            FileChannel[] ch = new FileChannel[1];
            EventLoop.runOnService(() -> FsOps.open(p, f, ch), r -> {
                if (!r.failed()) {
                    r.n = OpenHandles.add(ch[0], p);
                }
                done.complete(complete(r));
            }, e -> done.complete(guard(e)));
            return null;
        });
    }

    /** {@code close : Int -> Task FErr ()} (FsKind::Close). */
    public static Object close(long handle) {
        return Tasks.binding(done -> {
            OpenHandles.Entry h = OpenHandles.beginClose(handle);
            if (h == null) {
                done.complete(ebadf());
                return null;
            }
            try {
                EventLoop.runOnService(() -> {
                    OpenHandles.awaitIdle(handle);
                    FsRes r = FsOps.close(h.channel);
                    OpenHandles.remove(handle);
                    return r;
                }, r -> done.complete(complete(r)), e -> done.complete(guard(e)));
            } catch (RuntimeException | Error e) {
                OpenHandles.undoClose(handle);
                throw e;
            }
            return null;
        });
    }

    /** {@code fstat : Int -> Task FErr (List Int)}. */
    public static Object fstat(long handle) {
        return poolHandle(handle, FsOps::fstat);
    }

    /** {@code fchmod : Int -> Int -> Task FErr ()}. */
    public static Object fchmod(long handle, long mode) {
        return poolHandle(handle, h -> FsOps.fchmod(h, mode));
    }

    /** {@code fchown : Int -> Int -> Int -> Task FErr ()}. */
    public static Object fchown(long handle, long uid, long gid) {
        return poolHandle(handle, h -> FsOps.fchown(h, uid, gid));
    }

    /** {@code futimes : Int -> Int -> Int -> Task FErr ()}. */
    public static Object futimes(long handle, long atime, long mtime) {
        return poolHandle(handle, h -> FsOps.futimes(h, atime, mtime));
    }

    /** {@code readFromOffset : Int -> Int -> Int -> Task FErr Bytes}. */
    public static Object readFromOffset(long handle, long offset, long length) {
        return poolHandle(handle, h -> FsOps.readFromOffset(h, offset, length));
    }

    /** {@code writeFromOffset : Int -> Int -> Bytes -> Task FErr ()}. */
    public static Object writeFromOffset(long handle, long offset, Object bytes) {
        byte[] data = ElmBytes.toByteArray(bytes);
        return poolHandle(handle, h -> FsOps.writeFromOffset(h, offset, data));
    }

    /** {@code ftruncate : Int -> Int -> Task FErr ()}. */
    public static Object ftruncate(long handle, long length) {
        return poolHandle(handle, h -> FsOps.ftruncate(h, length));
    }

    /** {@code fsync : Int -> Task FErr ()}. */
    public static Object fsync(long handle) {
        return poolHandle(handle, FsOps::fsync);
    }

    /** {@code fdatasync : Int -> Task FErr ()}. */
    public static Object fdatasync(long handle) {
        return poolHandle(handle, FsOps::fdatasync);
    }

    // =============================================================================================
    // File streams
    // =============================================================================================

    /** {@code readFileStream : Int -> Int -> String -> Task FErr Int}: a readable stream's id. */
    public static Object readFileStream(long start, long endInclusive, Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.readFileStream(p, start, endInclusive));
    }

    /** {@code writeFileStream : Int -> Int -> String -> Task FErr Int}: a writable stream's id. */
    public static Object writeFileStream(long mode, long position, Object path) {
        String p = Rt.str(path);
        return pool(() -> FsOps.writeFileStream(p, mode, position));
    }

    // =============================================================================================
    // Directory getters (S-mode)
    // =============================================================================================

    /** {@code homeDirectory : Task Never String}. */
    public static Object homeDirectory() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(FsOps.homeDirectory())));
    }

    /** {@code currentWorkingDirectory : Task Never String}. */
    public static Object currentWorkingDirectory() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(FsOps.currentWorkingDirectory())));
    }

    /** {@code tmpDirectory : Task Never String}. */
    public static Object tmpDirectory() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(FsOps.tmpDirectory())));
    }

    /** {@code devNull : Task Never String}. */
    public static Object devNull() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(FsOps.devNull())));
    }
}
