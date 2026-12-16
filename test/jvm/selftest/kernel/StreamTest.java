package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.Stream;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PipedInputStream;
import java.io.PipedOutputStream;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.Deflater;
import java.util.zip.GZIPInputStream;
import java.util.zip.GZIPOutputStream;
import java.util.zip.Inflater;
import kernel.support.KT;

/**
 * The eco/system stream kernels (eco.kernel.system.Stream, eco.kernel.system.io.stream; plans/jvm-phase2-05-eco-kernels.md
 * WP J): in-memory pairs (identity, capacity and back-pressure, close, cancel, erasure), Custom transforms,
 * the zlib and text codecs (round trips against the JDK, zlib's error texts, gzip framing), pipes, channel
 * pairs over Java streams and files (EOF, read limit, failure reasons, withdrawn reads, liveness), and the
 * pure UTF-8 conversions. Each case runs Elm Tasks on the event loop, as a program would.
 */
public final class StreamTest {
    private StreamTest() {}

    private static final List<String> log = new ArrayList<>();

    private static void reset() {
        EventLoop.reset();
        Streams.resetForTest();
        log.clear();
    }

    // --- A little Task DSL ---------------------------------------------------------------------------

    private static Task t(Object task) {
        return (Task) task;
    }

    private static Task then(Object task, java.util.function.Function<Object, Object> f) {
        return Task.andThen(fn1(v -> f.apply(v)), task);
    }

    /** Logs {@code label: ok <value>} or {@code label: err <SErr>} and succeeds with unit. */
    private static Task describe(String label, Object task) {
        Task ok = then(task, v -> {
            log.add(label + ": ok " + showV(v));
            return Task.succeed(Empty.INSTANCE);
        });
        return Task.onError(fn1(e -> {
            log.add(label + ": err " + showV(e));
            return Task.succeed(Empty.INSTANCE);
        }), ok);
    }

    private static String showV(Object v) {
        if (v instanceof ElmBytes) {
            return "bytes:" + new String(ElmBytes.toByteArray(v), StandardCharsets.ISO_8859_1);
        }
        if (v instanceof Custom c && c.tag() == 0 && c.arity() == 1) {
            return "Just " + showV(c.get(0));
        }
        return show(v).replace("\u0001", "^A").replace("\u0002", "^B").replace("\u001f", "|");
    }

    private static Task seq(Object... tasks) {
        Task acc = Task.succeed(Empty.INSTANCE);
        for (Object x : tasks) {
            Task cur = (Task) x;
            acc = then(acc, v -> cur);
        }
        return acc;
    }

    /** Spawns {@code task}, runs the loop until it is quiescent and returns the log. */
    private static List<String> run(Object task) {
        EventLoop.rawSpawn((Task) task);
        EventLoop.runEventLoop();
        return new ArrayList<>(log);
    }

    private static Object bytes(String s) {
        return ElmBytes.wrap(s.getBytes(StandardCharsets.ISO_8859_1));
    }

    private static Object raw(byte[] b) {
        return ElmBytes.wrap(b.clone());
    }

    private static long idOf(Object task) {
        long[] id = new long[1];
        run(then(task, v -> {
            id[0] = (Long) v;
            return Task.succeed(Empty.INSTANCE);
        }));
        log.clear();
        return id[0];
    }

    /** Writes every chunk, closes, reads everything; logs the concatenation (or the failure). */
    private static Task pushAll(long id, List<Object> chunks) {
        List<Object> ts = new ArrayList<>();
        for (Object c : chunks) {
            ts.add(Stream.enqueue(c, id));
        }
        ts.add(Stream.closeWritable(id));
        return seq(ts.toArray());
    }

    private static Task readAll(long id, ByteArrayOutputStream into, StringBuilder text) {
        return Task.andThen(fn1(v -> {
            if (Rt.isStr(v)) {
                text.append(Rt.str(v));
            } else {
                byte[] b = ElmBytes.toByteArray(v);
                into.write(b, 0, b.length);
            }
            return readAll(id, into, text);
        }), t(Stream.read(id)));
    }

    private static final class Collected {
        final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        final StringBuilder text = new StringBuilder();
        String end;
    }

    /** Spawns a writer and a reader on codec/identity pair {@code id}. */
    private static Collected through(long id, List<Object> chunks) {
        Collected c = new Collected();
        EventLoop.rawSpawn(Task.onError(fn1(e -> {
            log.add("writer err " + showV(e));
            return Task.succeed(Empty.INSTANCE);
        }), pushAll(id, chunks)));
        Task reader = Task.onError(fn1(e -> {
            c.end = showV(e);
            return Task.succeed(Empty.INSTANCE);
        }), readAll(id, c.bytes, c.text));
        run(reader);
        return c;
    }

    private static List<Object> split(byte[] data, int n) {
        List<Object> out = new ArrayList<>();
        for (int i = 0; i < data.length; i += n) {
            out.add(ElmBytes.copyOf(data, i, Math.min(n, data.length - i)));
        }
        return out;
    }

    private static byte[] sample(int size) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; sb.length() < size; i++) {
            sb.append("line ").append(i % 2000).append('\n');
        }
        return sb.substring(0, size).getBytes(StandardCharsets.US_ASCII);
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("StreamTest");

        // --- Identity: round trip, Closed after close, Locked, missing ids -------------------------------
        reset();
        long id = idOf(Stream.identity(4, 1));
        run(seq(
                describe("enq a", Stream.enqueue(bytes("a"), id)),
                describe("enq 7", Stream.enqueue_Int(7, id)),
                describe("close", Stream.closeWritable(id)),
                describe("read 1", Stream.read(id)),
                describe("read 2", Stream.read(id)),
                describe("read 3", Stream.read(id)),
                describe("write after close", Stream.write(bytes("x"), id)),
                describe("read missing", Stream.read(id + 100)),
                describe("write missing", Stream.write(bytes("x"), id + 100))));
        t.eq("identity round trip", List.of(
                "enq a: ok <>", "enq 7: ok <>", "close: ok <>", "read 1: ok bytes:a", "read 2: ok 7",
                "read 3: err (0,<>)", "write after close: err (1,\"^BWritableStream is closed\")",
                "read missing: err (0,<>)", "write missing: err (1,\"^BWritableStream is closed\")"), log);
        t.eq("closed and drained pair is erased", 0, idCount());

        // --- Back-pressure: a write waits for its reader; a second write is Locked -----------------------
        reset();
        long bp = idOf(Stream.identity(1, 1));
        EventLoop.rawSpawn(seq(
                describe("w1", Stream.write(bytes("1"), bp)),
                describe("w2", Stream.write(bytes("2"), bp)),
                describe("w3", Stream.write(bytes("3"), bp))));
        run(seq(
                describe("r1", Stream.read(bp)),
                describe("r2", Stream.read(bp)),
                describe("r3", Stream.read(bp))));
        t.eq("back-pressure order", List.of("w1: ok <>", "r1: ok bytes:1", "w2: ok <>", "r2: ok bytes:2",
                "w3: ok <>", "r3: ok bytes:3"), log);

        reset();
        long lk = idOf(Stream.identity(1, 1));
        EventLoop.rawSpawn(describe("parked read", Stream.read(lk)));
        run(seq(describe("second read", Stream.read(lk)), describe("cancel", Stream.cancelReadable(s("r"), lk)),
                describe("write", Stream.write(bytes("v"), lk))));
        t.eq("read lock", List.of("second read: err (2,<>)", "cancel: err (2,<>)", "write: ok <>",
                "parked read: ok bytes:v"), log);

        // --- Cancel: readable then writable, reasons kept after erasure -------------------------------
        reset();
        long cw = idOf(Stream.identity(1, 1));
        run(seq(describe("cancelW", Stream.cancelWritable(s("boom"), cw)),
                describe("read", Stream.read(cw)),
                describe("write", Stream.write(bytes("x"), cw)),
                describe("read again", Stream.read(cw))));
        t.eq("cancel writable", List.of("cancelW: ok <>", "read: err (1,\"boom\")", "write: err (1,\"boom\")",
                "read again: err (1,\"boom\")"), log);
        t.eq("cancelled pair erased, reasons kept", 0, idCount());

        reset();
        long cr = idOf(Stream.identity(2, 2));
        run(seq(describe("enq", Stream.enqueue(bytes("x"), cr)),
                describe("cancelR", Stream.cancelReadable(s("stop"), cr)),
                describe("read", Stream.read(cr)),
                describe("write", Stream.write(bytes("y"), cr))));
        t.eq("cancel readable", List.of("enq: ok <>", "cancelR: ok <>", "read: err (0,<>)",
                "write: err (1,\"stop\")"), log);

        // --- Custom transform: Send, Close, Cancel; typed state ------------------------------------------
        reset();
        Object action = fn2((st, v) -> {
            long n = (Long) st + 1;
            long x = (Long) v;
            int ctor = x < 0 ? 3 : x == 0 ? 2 : 1;
            Object outs = Rt.cons(Long.valueOf(x * 10), Rt.cons(Long.valueOf(n), Empty.INSTANCE));
            return Rt.tuple3(Long.valueOf(ctor), Long.valueOf(n), Rt.tuple2(outs, x < 0 ? s("neg") : Empty.INSTANCE));
        });
        long cu = idOf(Stream.custom_Int(action, 0, 10, 10));
        run(seq(describe("w 5", Stream.write_Int(5, cu)),
                describe("w 0", Stream.write_Int(0, cu)),
                describe("w 6", Stream.write_Int(6, cu)),
                describe("r", Stream.read(cu)), describe("r", Stream.read(cu)),
                describe("r", Stream.read(cu)), describe("r", Stream.read(cu)),
                describe("r", Stream.read(cu))));
        t.eq("custom send/close", List.of("w 5: ok <>", "w 0: ok <>",
                "w 6: err (1,\"^BTransformStream has been terminated\")",
                "r: ok 50", "r: ok 1", "r: ok 0", "r: ok 2", "r: err (0,<>)"), log);

        reset();
        long cc = idOf(Stream.custom_Int(action, 0, 10, 10));
        run(seq(describe("w -1", Stream.write_Int(-1, cc)), describe("r", Stream.read(cc))));
        t.eq("custom cancel", List.of("w -1: ok <>", "r: err (1,\"neg\")"), log);

        // --- Codecs: zlib round trips against the JDK, zlib error texts --------------------------------
        byte[] data = sample(300_000);
        for (int alg = 0; alg < 3; alg++) {
            reset();
            long comp = idOf(Stream.compressor(alg));
            Collected c = through(comp, split(data, 7000));
            t.ok("compress alg " + alg + " ends Closed", "(0,<>)".equals(c.end));
            byte[] z = c.bytes.toByteArray();
            t.ok("compress alg " + alg + " is smaller", z.length < data.length / 3);
            t.ok("compress alg " + alg + " inflates with the JDK", java.util.Arrays.equals(data, jdkInflate(alg, z)));
            reset();
            long dec = idOf(Stream.decompressor(alg));
            Collected d = through(dec, split(jdkDeflate(alg, data), 1));
            t.ok("decompress alg " + alg + " byte by byte", java.util.Arrays.equals(data, d.bytes.toByteArray()));
            t.eq("decompress alg " + alg + " end", "(0,<>)", d.end);
        }
        reset();
        long corrupt = idOf(Stream.decompressor(0));
        Collected cg = through(corrupt, List.of(bytes("not gzip at all")));
        t.eq("corrupt gzip", "(1,\"^Acodec||incorrect header check\")", cg.end);
        t.eq("corrupt gzip: writer", List.of("writer err (1,\"^Acodec||incorrect header check\")"), log);
        reset();
        byte[] gz = jdkDeflate(0, data);
        long trunc = idOf(Stream.decompressor(0));
        Collected tg = through(trunc, List.of(ElmBytes.copyOf(gz, 0, gz.length - 5)));
        t.eq("truncated gzip", "(1,\"^Acodec||Unexpected end of compressed data.\")", tg.end);
        reset();
        byte[] two = concat(jdkDeflate(0, "a".getBytes(StandardCharsets.US_ASCII)),
                jdkDeflate(0, "b".getBytes(StandardCharsets.US_ASCII)));
        long mm = idOf(Stream.decompressor(0));
        Collected mg = through(mm, List.of(raw(two)));
        t.eq("multi-member gzip", "(1,\"^Acodec||Junk found after end of compressed data.\")", mg.end);
        reset();
        byte[] badCrc = gz.clone();
        badCrc[badCrc.length - 6] ^= 1;
        long bc = idOf(Stream.decompressor(0));
        Collected bcg = through(bc, List.of(raw(badCrc)));
        t.eq("gzip crc", "(1,\"^Acodec||incorrect data check\")", bcg.end);
        reset();
        long zc = idOf(Stream.decompressor(1));
        Collected zcg = through(zc, List.of(bytes("xx")));
        t.eq("zlib header", "(1,\"^Acodec||incorrect header check\")", zcg.end);

        // --- Text codecs (StreamCodecTextTest's cases) -------------------------------------------------
        reset();
        long td = idOf(Stream.textDecoder());
        Collected dt = through(td, List.of(raw(new byte[] {(byte) 0xEF, (byte) 0xBB}), raw(new byte[] {(byte) 0xBF, 'A'}),
                raw(new byte[] {(byte) 0xE2, (byte) 0x82}), raw(new byte[] {(byte) 0xAC, (byte) 0xC3, 'B', (byte) 0xF0})));
        t.eq("decoder: BOM split, split char, bad lead, unfinished", "A€�B�", dt.text.toString());
        reset();
        long te = idOf(Stream.textEncoder());
        Collected et = through(te, List.of(s("hé"), s("\ud83d"), s("\ude00x"), s("\udc00"), s("\ud800")));
        t.eq("encoder", "68 C3 A9 F0 9F 98 80 78 EF BF BD EF BF BD", hex(et.bytes.toByteArray()));

        // --- Pipes: pipeThrough a codec into pipeTo a file sink; file source with a limit ------------
        reset();
        Path dir = Files.createTempDirectory("eco-stream-test");
        Path file = dir.resolve("out.gz");
        long src = idOf(Stream.identity(4, 1));
        long gzc = idOf(Stream.compressor(0));
        long sink = Streams.createFileSink(FileChannel.open(file, StandardOpenOption.CREATE, StandardOpenOption.WRITE,
                StandardOpenOption.TRUNCATE_EXISTING), true, true);
        EventLoop.rawSpawn(pushAll(src, split(data, 50_000)));
        run(seq(describe("pipeThrough", Stream.pipeThrough(gzc, src)),
                describe("pipeTo", Stream.pipeTo(sink, gzc)),
                describe("write after", Stream.write(bytes("x"), sink))));
        t.eq("pipes", List.of("pipeThrough: ok <>", "pipeTo: ok <>",
                "write after: err (1,\"^BWritableStream is closed\")"), log);
        t.ok("piped file inflates", java.util.Arrays.equals(data, jdkInflate(0, Files.readAllBytes(file))));
        t.eq("pipes leave nothing", 0, idCount());

        reset();
        Path plain = dir.resolve("plain");
        Files.write(plain, "hello world".getBytes(StandardCharsets.US_ASCII));
        long fsrc = Streams.createFileSource(FileChannel.open(plain, StandardOpenOption.READ), 5);
        run(seq(describe("f1", Stream.read(fsrc)), describe("f2", Stream.read(fsrc)),
                describe("f3", Stream.read(fsrc))));
        t.eq("file source with limit", List.of("f1: ok bytes:hello", "f2: err (0,<>)", "f3: err (0,<>)"), log);

        // --- Pipe error propagation (StreamPipeErrorTest's first case) -------------------------------
        reset();
        long a = idOf(Stream.identity(1, 1));
        long b = idOf(Stream.identity(1, 1));
        EventLoop.rawSpawn(describe("pipe", Stream.pipeTo(b, a)));
        run(seq(describe("cancel src", Stream.cancelWritable(s("boom"), a)), describe("dst read", Stream.read(b))));
        t.eq("pipe source error", List.of("pipe: err (1,\"boom\")", "cancel src: ok <>",
                "dst read: err (1,\"boom\")"), log);

        // --- Channel source over an InputStream: chunks, EOF, readLine carry ------------------------
        reset();
        long is = Streams.createSource(new ByteArrayInputStream("ab\r\ncd\nrest".getBytes(StandardCharsets.US_ASCII)), "pipe");
        run(seq(describe("chunk", Stream.readChunk(is)), describe("eof", Stream.read(is)),
                describe("again", Stream.read(is))));
        t.eq("input stream source", List.of("chunk: ok bytes:ab\r\ncd\nrest", "eof: err (0,<>)", "again: err (0,<>)"), log);
        t.eq("ended source erased", 0, idCount());

        reset();
        long cl = idOf(Stream.identity(2, 2));
        run(seq(describe("append", Stream.carryAppend(bytes("ab\r\ncd\nrest"), cl)),
                describe("line", Stream.carryLine(Boolean.FALSE, cl)),
                describe("line", Stream.carryLine(Boolean.FALSE, cl)),
                describe("line", Stream.carryLine(Boolean.FALSE, cl)),
                describe("at end", Stream.carryLine(Boolean.TRUE, cl)),
                describe("empty", Stream.carryLine(Boolean.TRUE, cl))));
        t.eq("carry lines", List.of("append: ok <>", "line: ok Just bytes:ab",
                "line: ok Just bytes:cd", "line: ok <>", "at end: ok Just bytes:rest", "empty: ok <>"), log);

        // --- Sink failures: the errno reason of the channel's origin -------------------------------
        reset();
        long full = Streams.createSink(new OutputStream() {
            @Override
            public void write(int x) throws IOException {
                throw new IOException("No space left on device");
            }

            @Override
            public void write(byte[] bb, int off, int len) throws IOException {
                throw new IOException("No space left on device");
            }
        }, "file");
        run(seq(describe("w", Stream.write(bytes("x"), full)), describe("w2", Stream.write(bytes("y"), full))));
        t.eq("ENOSPC", List.of("w: err (1,\"^Afile|ENOSPC|ENOSPC: No space left on device\")",
                "w2: err (1,\"^Afile|ENOSPC|ENOSPC: No space left on device\")"), log);

        reset();
        ByteArrayOutputStream sunk = new ByteArrayOutputStream();
        long os = Streams.createSink(sunk, "pipe");
        run(seq(describe("enq", Stream.enqueue(bytes("one "), os)), describe("w", Stream.write(bytes("two"), os)),
                describe("close", Stream.closeWritable(os)), describe("close again", Stream.closeWritable(os))));
        t.eq("output stream sink", List.of("enq: ok <>", "w: ok <>", "close: ok <>",
                "close again: err (1,\"^BWritableStream is closed\")"), log);
        t.eq("sink bytes", "one two", sunk.toString(StandardCharsets.US_ASCII));

        // --- A withdrawn read loses no input; a parked channel read holds the loop -------------------
        reset();
        PipedOutputStream feed = new PipedOutputStream();
        InputStream pin = new PipedInputStream(feed);
        long ps = Streams.createSource(pin, "pipe");
        Object killer = then(EventLoop.spawnTask(describe("killed read", Stream.read(ps))),
                proc -> then(eco.kernel.elm.Process.sleep(50), u -> then(EventLoop.killTask(proc),
                        u2 -> {
                            Thread.ofVirtual().start(() -> {
                                sleepMs(100);
                                try {
                                    feed.write("hi".getBytes(StandardCharsets.US_ASCII));
                                    feed.flush();
                                    sleepMs(100);
                                    feed.close();
                                } catch (IOException e) {
                                    throw new RuntimeException(e);
                                }
                            });
                            return seq(describe("next read", Stream.read(ps)), describe("end", Stream.read(ps)));
                        })));
        long t0 = java.lang.System.nanoTime();
        run(killer);
        long ms = (java.lang.System.nanoTime() - t0) / 1_000_000;
        t.eq("withdrawn read", List.of("next read: ok bytes:hi", "end: err (0,<>)"), log);
        t.ok("loop waited for the channel (" + ms + " ms)", ms >= 150);

        // --- Pure conversions --------------------------------------------------------------------------
        t.eq("utf8ToString ok", "<Just \"h\u00e9\">", wrapJust(Stream.utf8ToString(raw(new byte[] {'h', (byte) 0xC3, (byte) 0xA9}))));
        t.same("utf8ToString surrogate", Empty.INSTANCE, Stream.utf8ToString(raw(new byte[] {(byte) 0xED, (byte) 0xA0, (byte) 0x80})));
        t.same("utf8ToString empty is Just \"\"", Empty.INSTANCE, ((Custom) Stream.utf8ToString(Empty.INSTANCE)).get(0));
        t.eq("stringToUtf8 lone surrogate", "ED A0 80", hex(ElmBytes.toByteArray(Stream.stringToUtf8(s("\ud800")))));
        t.same("stringToUtf8 empty", Empty.INSTANCE, Stream.stringToUtf8(Empty.INSTANCE));

        Files.deleteIfExists(file);
        Files.deleteIfExists(plain);
        Files.deleteIfExists(dir);
        t.done();
    }

    private static Object wrapJust(Object m) {
        return m instanceof Custom c ? "<Just \"" + c.get(0) + "\">" : m;
    }

    private static Task sleepTask(double ms) {
        return Task.binding(resume -> {
            EventLoop.Timer tm = EventLoop.schedule(ms, resume);
            return () -> EventLoop.withdraw(tm);
        });
    }

    private static void sleepMs(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    private static int idCount() {
        int n = 0;
        for (long i = 1; i < 200; i++) {
            if (Streams.exists(i)) {
                n++;
            }
        }
        return n;
    }

    private static String hex(byte[] b) {
        StringBuilder sb = new StringBuilder();
        for (byte x : b) {
            if (sb.length() > 0) {
                sb.append(' ');
            }
            sb.append(String.format("%02X", x & 0xFF));
        }
        return sb.toString();
    }

    private static byte[] concat(byte[] x, byte[] y) {
        byte[] r = java.util.Arrays.copyOf(x, x.length + y.length);
        System.arraycopy(y, 0, r, x.length, y.length);
        return r;
    }

    private static byte[] jdkDeflate(int alg, byte[] data) throws IOException {
        if (alg == 0) {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            try (GZIPOutputStream g = new GZIPOutputStream(bo)) {
                g.write(data);
            }
            return bo.toByteArray();
        }
        Deflater d = new Deflater(Deflater.DEFAULT_COMPRESSION, alg != 1);
        d.setInput(data);
        d.finish();
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        while (!d.finished()) {
            bo.write(buf, 0, d.deflate(buf));
        }
        d.end();
        return bo.toByteArray();
    }

    private static byte[] jdkInflate(int alg, byte[] z) throws Exception {
        if (alg == 0) {
            try (GZIPInputStream g = new GZIPInputStream(new ByteArrayInputStream(z))) {
                return g.readAllBytes();
            }
        }
        Inflater inf = new Inflater(alg != 1);
        inf.setInput(z);
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        while (!inf.finished()) {
            int n = inf.inflate(buf);
            if (n == 0 && (inf.needsInput() || inf.needsDictionary())) {
                break;
            }
            bo.write(buf, 0, n);
        }
        inf.end();
        return bo.toByteArray();
    }

    @SuppressWarnings("unused")
    private static Tuple2 serr(long k, Object r) {
        return Rt.tuple2(Long.valueOf(k), r);
    }
}
