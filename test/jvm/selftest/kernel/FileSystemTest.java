package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.FileSystem;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.fs.FsOps;
import eco.kernel.system.io.fs.FsRes;
import eco.kernel.system.io.fs.OpenHandles;
import eco.kernel.system.io.fs.WatchService;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * The FileSystem kernels (eco.kernel.system.FileSystem, eco.kernel.system.io.fs; plans/jvm-phase2-05-eco-kernels.md
 * WP K): results and node-style errors of the path kernels, byte-ordered listings, stat lists, handles
 * (EBADF for stale ids, close after operations), the size limit of readFile, and the poll-mode watcher.
 * Works in a fresh directory under the system temporary directory.
 */
public final class FileSystemTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private FileSystemTest() {}

    /** Runs {@code task} to its end; returns {"ok", value} or {"err", error}. */
    private static Object[] run(Object task) {
        Object[] out = new Object[2];
        Task t = Task.onError(fn1(e -> {
            out[0] = "err";
            out[1] = e;
            return Task.succeed(Empty.INSTANCE);
        }), Task.andThen(fn1(v -> {
            out[0] = "ok";
            out[1] = v;
            return Task.succeed(Empty.INSTANCE);
        }), task));
        EventLoop.rawSpawn(t);
        EventLoop.runEventLoop();
        return out;
    }

    private static Object ok(KT t, String what, Object task) {
        Object[] r = run(task);
        t.eq(what + " ok", "ok", r[0]);
        if (!"ok".equals(r[0])) {
            System.out.println("  error: " + show(r[1]));
        }
        return r[1];
    }

    /** The FErr of a failing task as "CODE|message". */
    private static String err(Object task) {
        Object[] r = run(task);
        if (!"err".equals(r[0])) {
            return "no error: " + show(r[1]);
        }
        Tuple2 e = (Tuple2) r[1];
        return Rt.str(e.get(0)) + "|" + Rt.str(e.get(1));
    }

    private static Object b(String s) {
        return ElmBytes.wrap(s.getBytes(StandardCharsets.UTF_8));
    }

    private static String text(Object bytes) {
        return new String(ElmBytes.toByteArray(bytes), StandardCharsets.UTF_8);
    }

    private static List<Object> items(Object list) {
        List<Object> out = new ArrayList<>();
        for (Object c = list; c instanceof Cons cell; c = cell.tail()) {
            out.add(cell.head());
        }
        return out;
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("FileSystemTest");
        EventLoop.reset();
        Path root = Files.createTempDirectory("eco-fs-selftest-");
        String d = root.toString();
        try {
            String a = d + "/a.txt";
            ok(t, "write", FileSystem.writeFile(b("hello"), es(a)));
            t.eq("read", "hello", text(ok(t, "read", FileSystem.readFile(es(a)))));
            ok(t, "append", FileSystem.appendFile(b(" world"), es(a)));
            t.eq("read appended", "hello world", text(ok(t, "read2", FileSystem.readFile(es(a)))));
            t.eq("read missing", "ENOENT|ENOENT: no such file or directory, open '" + d + "/nope'",
                    err(FileSystem.readFile(es(d + "/nope"))));
            t.eq("read empty path", "ENOENT|ENOENT: no such file or directory, open", err(FileSystem.readFile(es(""))));
            t.eq("read dir", "EISDIR|EISDIR: is a directory, read '" + d + "'",
                    err(FileSystem.readFile(es(d))));
            t.eq("write into missing dir", "ENOENT|ENOENT: no such file or directory, open '" + d + "/x/y'",
                    err(FileSystem.writeFile(b("x"), es(d + "/x/y"))));

            // truncate grows with zeros and shrinks; never creates
            ok(t, "truncate grow", FileSystem.truncate(13, es(a)));
            byte[] grown = ElmBytes.toByteArray(ok(t, "read grown", FileSystem.readFile(es(a))));
            t.eq("grown size", 13, grown.length);
            t.eq("grown zero", 0, (int) grown[12]);
            ok(t, "truncate shrink", FileSystem.truncate(5, es(a)));
            t.eq("shrunk", "hello", text(ok(t, "read shrunk", FileSystem.readFile(es(a)))));
            t.eq("truncate missing", "ENOENT|ENOENT: no such file or directory, truncate '" + d + "/nope'",
                    err(FileSystem.truncate(1, es(d + "/nope"))));

            // listing in byte order, symlink as Symlink, directory as Directory
            ok(t, "mkdir", FileSystem.makeDirectory(Boolean.FALSE, es(d + "/sub")));
            ok(t, "write B", FileSystem.writeFile(b("B"), es(d + "/B.txt")));
            ok(t, "symlink", FileSystem.symlink(es("a.txt"), es(d + "/l")));
            List<String> names = new ArrayList<>();
            for (Object e : items(ok(t, "list", FileSystem.listDirectory(es(d))))) {
                Tuple2 p = (Tuple2) e;
                names.add(Rt.str(p.get(0)) + ":" + p.get(1));
            }
            t.eq("listing", "[B.txt:0, a.txt:0, l:3, sub:1]", names.toString());
            t.eq("list file", "ENOTDIR|ENOTDIR: not a directory, scandir '" + a + "'", err(FileSystem.listDirectory(es(a))));

            // stat / lstat
            List<Object> st = items(ok(t, "stat", FileSystem.stat(Boolean.TRUE, es(d + "/l"))));
            t.eq("stat length", 11, st.size());
            t.eq("stat entity", 0L, st.get(0));
            t.eq("stat size", 5L, st.get(4));
            t.ok("stat blksize > 0", (Long) st.get(5) > 0);
            t.ok("stat mtime", (Long) st.get(8) > 1_500_000_000_000L);
            t.eq("lstat entity", 3L, items(ok(t, "lstat", FileSystem.stat(Boolean.FALSE, es(d + "/l")))).get(0));
            t.eq("stat missing", "ENOENT|ENOENT: no such file or directory, lstat '" + d + "/nope'",
                    err(FileSystem.stat(Boolean.FALSE, es(d + "/nope"))));
            ok(t, "utimes", FileSystem.utimes(Boolean.TRUE, 1_000_000_000L, 1_500_000_000L, es(a)));
            List<Object> st2 = items(ok(t, "stat2", FileSystem.stat(Boolean.TRUE, es(a))));
            t.eq("atime", 1_000_000_000_000L, st2.get(7));
            t.eq("mtime", 1_500_000_000_000L, st2.get(8));

            // mkdir
            t.eq("mkdir exists", "EEXIST|EEXIST: file exists, mkdir '" + d + "/sub'",
                    err(FileSystem.makeDirectory(Boolean.FALSE, es(d + "/sub"))));
            ok(t, "mkdir -p", FileSystem.makeDirectory(Boolean.TRUE, es(d + "/p/q/r")));
            ok(t, "mkdir -p again", FileSystem.makeDirectory(Boolean.TRUE, es(d + "/p/q/r")));
            t.eq("mkdir -p through file", "ENOTDIR|ENOTDIR: not a directory, mkdir '" + a + "/x'",
                    err(FileSystem.makeDirectory(Boolean.TRUE, es(a + "/x"))));

            // remove / unlink
            t.eq("remove dir non-recursive",
                    "ERR_FS_EISDIR|Path is a directory: rm returned EISDIR (is a directory) " + d + "/p",
                    err(FileSystem.remove(Boolean.FALSE, es(d + "/p"))));
            ok(t, "remove dir recursive", FileSystem.remove(Boolean.TRUE, es(d + "/p")));
            t.ok("removed", !Files.exists(Path.of(d, "p")));
            t.eq("unlink dir", "EISDIR|EISDIR: is a directory, unlink '" + d + "/sub'",
                    err(FileSystem.unlink(es(d + "/sub"))));
            t.eq("copy dir", "EISDIR|EISDIR: is a directory, copyfile '" + d + "/c'",
                    err(FileSystem.copyFile(es(d + "/sub"), es(d + "/c"))));
            ok(t, "copy", FileSystem.copyFile(es(a), es(d + "/c")));
            t.eq("copied", "hello", text(ok(t, "read copy", FileSystem.readFile(es(d + "/c")))));
            t.eq("rename missing", "ENOENT|ENOENT: no such file or directory, rename '" + d + "/z'",
                    err(FileSystem.rename(es(d + "/nope"), es(d + "/z"))));
            t.eq("readlink not link", "EINVAL|EINVAL: invalid argument, readlink '" + a + "'",
                    err(FileSystem.readLink(es(a))));
            t.eq("readlink", "a.txt", Rt.str(ok(t, "readlink", FileSystem.readLink(es(d + "/l")))));

            // handles
            long h = (Long) ok(t, "open w+", FileSystem.open(es("w+"), es(d + "/h.txt")));
            ok(t, "write at", FileSystem.writeFromOffset(h, -1, b("hello world!")));
            ok(t, "write offset", FileSystem.writeFromOffset(h, 0, b("J")));
            t.eq("read from offset", "world", text(ok(t, "pread", FileSystem.readFromOffset(h, 6, 5))));
            t.eq("read to end", "Jello world!", text(ok(t, "pread all", FileSystem.readFromOffset(h, -3, -1))));
            t.eq("read past end", Empty.INSTANCE, ok(t, "pread past", FileSystem.readFromOffset(h, 100, 5)));
            ok(t, "ftruncate", FileSystem.ftruncate(h, 5));
            t.eq("fstat size", 5L, items(ok(t, "fstat", FileSystem.fstat(h))).get(4));
            ok(t, "fsync", FileSystem.fsync(h));
            ok(t, "fdatasync", FileSystem.fdatasync(h));
            ok(t, "close", FileSystem.close(h));
            t.eq("close twice", "EBADF|EBADF: bad file descriptor", err(FileSystem.close(h)));
            t.eq("stale write", "EBADF|EBADF: bad file descriptor", err(FileSystem.writeFromOffset(h, 0, b("x"))));
            t.eq("no handles left", 0, OpenHandles.size());
            long h2 = (Long) ok(t, "open r", FileSystem.open(es("r"), es(d + "/h.txt")));
            t.ok("ids never reused", h2 > h);
            t.eq("write on read-only", "EBADF|EBADF: bad file descriptor, write",
                    err(FileSystem.writeFromOffset(h2, 0, b("x"))));
            t.eq("ftruncate on read-only", "EINVAL|EINVAL: invalid argument, ftruncate",
                    err(FileSystem.ftruncate(h2, 0)));
            ok(t, "close r", FileSystem.close(h2));
            t.eq("open wx existing", "EEXIST|EEXIST: file exists, open '" + d + "/h.txt'",
                    err(FileSystem.open(es("wx"), es(d + "/h.txt"))));
            t.eq("open bad flags", "EINVAL|EINVAL: invalid argument, open '" + d + "/h.txt'",
                    err(FileSystem.open(es("a"), es(d + "/h.txt"))));

            // a sparse file larger than any JVM array fails with the native guard's error
            ok(t, "huge", FileSystem.truncate(1L << 40, es(d + "/h.txt")));
            t.eq("huge read", "EIO|std::bad_alloc", err(FileSystem.readFile(es(d + "/h.txt"))));

            // temp directories and getters
            String tmp = Rt.str(ok(t, "mkdtemp", FileSystem.makeTempDirectory(es("eco-fs-selftest-x-"))));
            t.ok("mkdtemp name", tmp.startsWith(FsOps.joinTmp(FsOps.tmpDirectory(), "eco-fs-selftest-x-"))
                    && tmp.length() == FsOps.joinTmp(FsOps.tmpDirectory(), "eco-fs-selftest-x-").length() + 6);
            t.ok("mkdtemp dir", Files.isDirectory(Path.of(tmp)));
            Files.delete(Path.of(tmp));
            t.eq("devNull", "/dev/null", ok(t, "devNull", FileSystem.devNull()));
            t.eq("tmp join", "/tmp/x", FsOps.joinTmp("/tmp", "x"));
            t.eq("tmp join slash", "/x", FsOps.joinTmp("/", "x"));

            // the poll-mode watcher: a created file is Moved, a changed one Changed
            long w = WatchService.add(d, false);
            t.ok("watch id", w > 0);
            t.eq("watch missing", 0L, WatchService.add(d + "/nope", false));
            Files.writeString(Path.of(d, "new.txt"), "1");
            Thread.sleep(WatchService.INTERVAL_MS * 2 + 300);
            List<String> evs = new ArrayList<>();
            for (WatchService.Event ev : WatchService.drain()) {
                evs.add(ev.kind() + ":" + ev.path());
            }
            t.ok("watch saw new.txt as Moved: " + evs, evs.contains("1:new.txt"));
            WatchService.remove(w);

            FsRes r = FsOps.stat(d + "/nope", true);
            t.eq("FsRes failure", true, r.failed());
        } finally {
            FsOps.remove(d, true);
        }
        t.done();
    }
}
