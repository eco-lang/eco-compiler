package eco.kernel.test;

import eco.kernel.explorations.test.Test;
import eco.kernel.system.io.stream.Utf8Text;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.shape.Tuple2DO;
import java.io.ByteArrayOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.Optional;

/**
 * eco/test's worker kernel, {@code Eco.Kernel.TestRunner} (plans/eco-0.3.0-elm-explorations-10-eco-test-package-
 * and-worker.md §4): the JVM twin of eco-test/package/cpp/TestRunner/ (TestRunnerCore.cpp, TestRunnerExports.cpp)
 * and eco-test/package/src/Eco/Kernel/TestRunner.js. The protocol lines, the result file's frames and the slot
 * are eco-test/src/ResultFrames.hpp's and eco-test/src/Slot.hpp's, byte for byte.
 *
 * <p>Every kernel builds a Task whose IO happens when the Task runs: a synchronous one ({@link Tasks#sync}) on the
 * eco thread, except {@code next}, whose read of standard input blocks and so runs on a service thread ({@link
 * Tasks#blocking}). Only one of them runs at a time (the eco thread waits for {@code next}), so the worker's
 * state needs no lock; the service call's hand-over orders its writes.
 *
 * <p>JVM differences:
 * <ul>
 *   <li>The slot is a {@link MappedByteBuffer} written through a little-endian {@link VarHandle} view: the
 *       seqlock word with release stores, as Slot.hpp's {@code write}.
 *   <li>Log capture is {@link DebugOutput}'s thread-local capture buffer, between {@code begin} and
 *       {@code finish}.
 *   <li>A test that overflowed the stack (caught by elm-explorations/test's {@code runThunk}, {@link
 *       Test#stackOverflowCaught}) leaves the JVM unfit to go on (plan 05, ruling M1): after writing that test's
 *       result the worker flushes, writes {@code retire <resultsBytes> <logBytes>} and exits 0; the supervisor
 *       starts a replacement for the rest of the command.
 *   <li>Dying with the parent: a daemon thread polls the parent process once a second and halts the JVM when it
 *       is gone (the JDK has no PR_SET_PDEATHSIG).
 *   <li>The exit flush is an {@link EcoMain#addExitHook} hook: {@code Debug.todo} and every other exit run it.
 * </ul>
 */
public final class TestRunner {
    private TestRunner() {}

    // ---- protocol constants (ResultFrames.hpp) -------------------------------------------------------------
    private static final byte[] MARK = "\u001eET1 ".getBytes(StandardCharsets.UTF_8);
    private static final int PROTOCOL_VERSION = 1;
    private static final int FRAME_MAGIC = 0xE7;
    private static final int HEADER_BYTES = 48;
    private static final int HISTOGRAM = 40;
    private static final int KIND_PASS_RUN = 1;
    private static final int KIND_RECORD = 2;
    private static final int KIND_LABELS = 3;
    private static final int KIND_RANGE_DONE = 4;
    private static final int KIND_PASS = 5;

    // ---- the slot (Slot.hpp) -------------------------------------------------------------------------------
    private static final int SLOT_FILE_BYTES = 4096;
    private static final int SLOT_MAGIC = 0x31535445;
    private static final int SLOT_VERSION = 1;
    private static final int OFF_MAGIC = 0;
    private static final int OFF_VERSION = 4;
    private static final int OFF_SEQ = 8;
    private static final int OFF_ID = 16;
    private static final int OFF_SUB = 24;
    private static final int OFF_PHASE = 28;
    private static final int OFF_STARTED = 32;
    private static final int OFF_LOG_START = 40;
    private static final int PHASE_IDLE = 0;
    private static final int PHASE_BUILDING = 1;
    private static final int PHASE_RUNNING = 2;
    private static final int PHASE_REPORTING = 3;
    private static final long KEEP = -1L;

    private static final VarHandle U64 = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle U32 = MethodHandles.byteBufferViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);

    // ---- the worker's state (eco thread only, but for the exit hook) -------------------------------------------
    private static final InputStream IN = new FileInputStream(FileDescriptor.in);
    private static final OutputStream OUT = new FileOutputStream(FileDescriptor.out);
    private static final ByteArrayOutputStream inBuffer = new ByteArrayOutputStream();
    private static boolean eof;

    private static FileOutputStream results;
    private static FileOutputStream log;
    private static MappedByteBuffer slot;

    private static final ByteArrayOutputStream pending = new ByteArrayOutputStream();
    private static long resultsBytes;
    private static long logBytes;

    private static long runFirst = -1;
    private static long runCount;
    private static long runDurNs;

    private static int cmdKind = -1;
    private static long cmdA;
    private static long cmdB;
    private static long filtered;
    private static long resultCount;
    private static final long[] histogram = new long[HISTOGRAM];

    private static long slotId = -1;
    private static int slotSub = -1;

    private static boolean capturing;
    private static long beginNs;
    private static long lastDurNs;
    private static long lastLogOffset;
    private static long lastLogBytes;

    // =============================================================================================
    // Kernels
    // =============================================================================================

    /** {@code start : () -> Task Never String}: reads the config line, creates the files, maps the slot. */
    public static Object start(Object unit) {
        return Tasks.sync(() -> {
            String line = readLine();
            if (line == null) {
                throw EcoMain.terminate(0);
            }
            try {
                configure(line);
            } catch (IOException | RuntimeException e) {
                fatal(e.getMessage());
            }
            EcoMain.addExitHook(TestRunner::exitFlush);
            dieWithParent();
            return Task.succeed(Rt.fromJavaString(line));
        });
    }

    /** {@code announce : Int -> String -> Task Never ()}: writes {@code ready <count> <json>}. */
    public static Object announce(long count, Object json) {
        String text = Rt.str(json);
        return Tasks.sync(() -> {
            protocol("ready " + count + " " + text);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /**
     * {@code next : () -> Task Never ( Int, Int, Int )}: ends the current command, then reads the next one. The read
     * blocks, so it runs on a service thread ({@link Tasks#blocking}); the eco thread waits for it with nothing
     * else to run, and parses the line (or ends the process on {@code stop} or end of input) when it comes.
     */
    public static Object next(Object unit) {
        return Tasks.blocking(() -> {
            completeCommand();
            for (;;) {
                String line = readLine();
                if (line == null || !line.trim().isEmpty()) {
                    return Optional.ofNullable(line);
                }
            }
        }, TestRunner::command);
    }

    private static Task command(Optional<String> read) {
        if (read.isEmpty()) {
            stop();
        }
        String line = read.get();
        String[] words = line.trim().split("\\s+");
        if (words[0].equals("stop")) {
            stop();
        }
        int kind = switch (words[0]) {
            case "run" -> 0;
            case "resume" -> 1;
            case "labels" -> 2;
            default -> -1;
        };
        long a = 0;
        long b = 0;
        try {
            if (kind < 0 || words.length < 2 || (kind != 2 && words.length < 3)) {
                throw new NumberFormatException();
            }
            a = Long.parseLong(words[1]);
            b = kind == 2 ? 0 : Long.parseLong(words[2]);
        } catch (NumberFormatException e) {
            fatal("bad command: " + line);
        }
        cmdKind = kind;
        cmdA = a;
        cmdB = b;
        filtered = 0;
        resultCount = 0;
        java.util.Arrays.fill(histogram, 0);
        return Task.succeed(Shapes.tuple3JJJ(kind, a, b));
    }

    /** {@code enter : Int -> Task Never Int}: slot building {@code id}, testsStarted + 1; succeeds with the id. */
    public static Object enter(long id) {
        return Tasks.sync(() -> {
            slotWrite(id, -1, PHASE_BUILDING, 1, KEEP);
            return Task.succeedJ(id);
        });
    }

    /** {@code begin : Int -> Int -> Task Never Int}: slot running; starts the capture and the clock. */
    public static Object begin(long id, long sub) {
        return Tasks.sync(() -> {
            slotWrite(id, (int) sub, PHASE_RUNNING, 0, logBytes);
            DebugOutput.beginCapture();
            capturing = true;
            beginNs = System.nanoTime();
            return Task.succeedJ(id);
        });
    }

    /** {@code finish : () -> Task Never ( Float, String )}: the duration in ms and the captured log text. */
    public static Object finish(Object unit) {
        return Tasks.sync(() -> {
            long ns = Math.max(0, System.nanoTime() - beginNs);
            String text = capturing ? DebugOutput.endCapture() : "";
            capturing = false;
            lastDurNs = ns;
            lastLogOffset = logBytes;
            lastLogBytes = appendLog(text);
            slotPhase(PHASE_REPORTING);
            return Task.succeed(new Tuple2DO(ns / 1e6, Rt.fromJavaString(text)));
        });
    }

    /** {@code pass : Int -> Int -> Task Never ()}: a PassRun at sub 0, a Pass frame otherwise. */
    public static Object pass(long id, long sub) {
        return Tasks.sync(() -> {
            if (sub == 0 && runCount > 0 && runFirst + runCount == id) {
                runCount++;
                runDurNs += lastDurNs;
            } else if (sub == 0) {
                endPassRun();
                runFirst = id;
                runCount = 1;
                runDurNs = lastDurNs;
            } else {
                endPassRun();
                frame(KIND_PASS, id, sub, lastDurNs, lastLogOffset, lastLogBytes, new byte[0]);
            }
            countResult(lastDurNs);
            slotPhase(PHASE_IDLE);
            retireAfterStackOverflow();
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /** {@code record : Int -> Int -> String -> Task Never ()}: a Record frame. */
    public static Object record(long id, long sub, Object json) {
        byte[] payload = Utf8Text.encode(json);
        return Tasks.sync(() -> {
            endPassRun();
            frame(KIND_RECORD, id, sub, lastDurNs, lastLogOffset, lastLogBytes, payload);
            countResult(lastDurNs);
            slotPhase(PHASE_IDLE);
            retireAfterStackOverflow();
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /** {@code skipFiltered : Int -> Task Never ()}: counts the id as filtered out. */
    public static Object skipFiltered(long id) {
        return Tasks.sync(() -> {
            endPassRun();
            filtered++;
            slotPhase(PHASE_IDLE);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /** {@code labels : Int -> String -> Task Never ()}: a Labels frame. */
    public static Object labels(long id, Object json) {
        byte[] payload = Utf8Text.encode(json);
        return Tasks.sync(() -> {
            endPassRun();
            frame(KIND_LABELS, id, 0, 0, 0, 0, payload);
            slotPhase(PHASE_IDLE);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    // =============================================================================================
    // IO (TestRunnerCore.cpp)
    // =============================================================================================

    private static void configure(String line) throws IOException {
        Object parsed = MiniJson.parseObject(line);
        if (!(parsed instanceof java.util.Map<?, ?> config)) {
            throw new IOException("the config line is not a JSON object");
        }
        Object version = config.get("version");
        if (!(version instanceof Long v) || v != PROTOCOL_VERSION) {
            throw new IOException("unsupported protocol version in the config line");
        }
        String resultsPath = config.get("results") instanceof String s ? s : "";
        String logPath = config.get("log") instanceof String s ? s : "";
        String slotPath = config.get("slot") instanceof String s ? s : "";
        try {
            results = new FileOutputStream(resultsPath);
        } catch (IOException e) {
            throw new IOException("cannot create " + resultsPath + ": " + e.getMessage());
        }
        try {
            log = new FileOutputStream(logPath);
        } catch (IOException e) {
            throw new IOException("cannot create " + logPath + ": " + e.getMessage());
        }
        if (!slotPath.isEmpty()) {
            try (FileChannel ch = FileChannel.open(Path.of(slotPath), StandardOpenOption.READ, StandardOpenOption.WRITE)) {
                if (ch.size() < SLOT_FILE_BYTES) {
                    throw new IOException("the slot " + slotPath + " is shorter than 4096 bytes");
                }
                slot = ch.map(FileChannel.MapMode.READ_WRITE, 0, SLOT_FILE_BYTES);
            }
            if ((int) U32.getAcquire(slot, OFF_MAGIC) != SLOT_MAGIC
                    || (int) U32.getAcquire(slot, OFF_VERSION) != SLOT_VERSION) {
                throw new IOException(slotPath + " has no slot header (magic ETS1, version 1)");
            }
        }
    }

    private static String readLine() {
        for (;;) {
            byte[] buf = inBuffer.toByteArray();
            for (int i = 0; i < buf.length; i++) {
                if (buf[i] == '\n') {
                    int end = i > 0 && buf[i - 1] == '\r' ? i - 1 : i;
                    String line = new String(buf, 0, end, StandardCharsets.UTF_8);
                    inBuffer.reset();
                    inBuffer.write(buf, i + 1, buf.length - i - 1);
                    return line;
                }
            }
            if (eof) {
                if (buf.length == 0) {
                    return null;
                }
                inBuffer.reset();
                return new String(buf, StandardCharsets.UTF_8);
            }
            byte[] chunk = new byte[4096];
            int n;
            try {
                n = IN.read(chunk);
            } catch (IOException e) {
                n = -1;
            }
            if (n < 0) {
                eof = true;
            } else {
                inBuffer.write(chunk, 0, n);
            }
        }
    }

    private static void protocol(String text) {
        byte[] body = (text + "\n").getBytes(StandardCharsets.UTF_8);
        byte[] line = new byte[MARK.length + body.length];
        System.arraycopy(MARK, 0, line, 0, MARK.length);
        System.arraycopy(body, 0, line, MARK.length, body.length);
        System.out.flush();
        try {
            OUT.write(line);
            OUT.flush();
        } catch (IOException e) {
            // the supervisor went away; the next read sees end of input
        }
    }

    private static void fatal(String message) {
        System.err.println("eco-test worker: " + message);
        System.err.flush();
        throw EcoMain.terminate(1);
    }

    private static void stop() {
        flush();
        throw EcoMain.terminate(0);
    }

    private static void dieWithParent() {
        Optional<ProcessHandle> parent = ProcessHandle.current().parent();
        if (parent.isEmpty()) {
            return;
        }
        ProcessHandle p = parent.get();
        Thread watchdog = new Thread(() -> {
            for (;;) {
                try {
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    return;
                }
                if (!p.isAlive()) {
                    Runtime.getRuntime().halt(1);
                }
            }
        }, "eco-test-parent-watchdog");
        watchdog.setDaemon(true);
        watchdog.start();
    }

    private static void slotWrite(long id, int sub, int phase, long startedDelta, long logStart) {
        slotId = id;
        slotSub = sub;
        MappedByteBuffer b = slot;
        if (b == null) {
            return;
        }
        long s = (long) U64.getOpaque(b, OFF_SEQ);
        U64.setOpaque(b, OFF_SEQ, s + 1);
        VarHandle.releaseFence();
        U64.setOpaque(b, OFF_ID, id);
        U32.setOpaque(b, OFF_SUB, sub);
        U32.setOpaque(b, OFF_PHASE, phase);
        if (startedDelta != 0) {
            U64.setOpaque(b, OFF_STARTED, (long) U64.getOpaque(b, OFF_STARTED) + startedDelta);
        }
        if (logStart != KEEP) {
            U64.setOpaque(b, OFF_LOG_START, logStart);
        }
        U64.setRelease(b, OFF_SEQ, s + 2);
    }

    private static void slotPhase(int phase) {
        if (phase == PHASE_IDLE) {
            slotWrite(-1, -1, phase, 0, KEEP);
        } else {
            slotWrite(slotId, slotSub, phase, 0, KEEP);
        }
    }

    private static void frame(int kind, long id, long sub, long durNs, long logOffset, long logLen, byte[] payload) {
        ByteBuffer h = ByteBuffer.allocate(HEADER_BYTES).order(ByteOrder.LITTLE_ENDIAN);
        h.put(0, (byte) FRAME_MAGIC);
        h.put(1, (byte) kind);
        h.putInt(4, payload.length);
        h.putLong(8, id);
        h.putInt(16, (int) sub);
        h.putLong(24, durNs);
        h.putLong(32, logOffset);
        h.putLong(40, logLen);
        pending.write(h.array(), 0, HEADER_BYTES);
        pending.write(payload, 0, payload.length);
    }

    private static byte[] u64s(long... values) {
        ByteBuffer b = ByteBuffer.allocate(8 * values.length).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < values.length; i++) {
            b.putLong(8 * i, values[i]);
        }
        return b.array();
    }

    private static void endPassRun() {
        if (runCount > 0) {
            frame(KIND_PASS_RUN, runFirst, 0, 0, 0, 0, u64s(runCount, runDurNs));
        }
        runFirst = -1;
        runCount = 0;
        runDurNs = 0;
    }

    private static void flush() {
        endPassRun();
        if (pending.size() == 0 || results == null) {
            return;
        }
        try {
            results.write(pending.toByteArray());
            results.flush();
        } catch (IOException e) {
            // as natively: a write error loses the frames; the supervisor sees the short file
        }
        resultsBytes += pending.size();
        pending.reset();
    }

    private static long appendLog(String text) {
        if (text.isEmpty() || log == null) {
            return 0;
        }
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        try {
            log.write(bytes);
            log.flush();
        } catch (IOException e) {
            return 0;
        }
        logBytes += bytes.length;
        return bytes.length;
    }

    private static int bucket(long durNs) {
        long us = durNs / 1000;
        int k = 0;
        while (us >= 2 && k < HISTOGRAM - 1) {
            us >>>= 1;
            k++;
        }
        return k;
    }

    private static void countResult(long durNs) {
        resultCount++;
        histogram[bucket(durNs)]++;
    }

    private static void completeCommand() {
        if (cmdKind < 0) {
            return;
        }
        endPassRun();
        long end;
        if (cmdKind == 0 || cmdKind == 1) {
            end = cmdKind == 0 ? cmdB : cmdA + 1;
            long[] values = new long[2 + HISTOGRAM];
            values[0] = filtered;
            values[1] = resultCount;
            System.arraycopy(histogram, 0, values, 2, HISTOGRAM);
            frame(KIND_RANGE_DONE, end, 0, 0, 0, 0, u64s(values));
        } else {
            end = cmdA;
        }
        flush();
        protocol("done " + end + " " + resultsBytes + " " + logBytes);
        cmdKind = -1;
    }

    /** After a stack overflow (ruling M1): flush what is written, say {@code retire}, exit 0. */
    private static void retireAfterStackOverflow() {
        if (!Test.stackOverflowCaught()) {
            return;
        }
        flush();
        protocol("retire " + resultsBytes + " " + logBytes);
        throw EcoMain.terminate(0);
    }

    /** The exit hook: pending frames, and the partial capture of a test that did not finish. */
    private static void exitFlush() {
        if (capturing) {
            capturing = false;
            appendLog(DebugOutput.endCapture());
        }
        flush();
    }

    // =============================================================================================
    // The config line's JSON: a flat object of strings, integers, booleans and null
    // =============================================================================================

    /** A small reader for the config object (no dependency on a JSON kernel's heap form). */
    static final class MiniJson {
        private final String s;
        private int i;

        private MiniJson(String s) {
            this.s = s;
        }

        static Object parseObject(String text) throws IOException {
            MiniJson p = new MiniJson(text);
            Object v = p.value();
            p.ws();
            if (p.i != p.s.length()) {
                throw new IOException("the config line is not a JSON object: trailing text at position " + p.i);
            }
            return v;
        }

        private void ws() {
            while (i < s.length() && Character.isWhitespace(s.charAt(i))) {
                i++;
            }
        }

        private IOException error(String what) {
            return new IOException("the config line is not a JSON object: " + what + " at position " + i);
        }

        private Object value() throws IOException {
            ws();
            if (i >= s.length()) {
                throw error("unexpected end");
            }
            char c = s.charAt(i);
            if (c == '{') {
                java.util.Map<String, Object> m = new java.util.HashMap<>();
                i++;
                ws();
                if (i < s.length() && s.charAt(i) == '}') {
                    i++;
                    return m;
                }
                for (;;) {
                    ws();
                    if (i >= s.length() || s.charAt(i) != '"') {
                        throw error("expected a key");
                    }
                    String k = string();
                    ws();
                    if (i >= s.length() || s.charAt(i) != ':') {
                        throw error("expected ':'");
                    }
                    i++;
                    m.put(k, value());
                    ws();
                    if (i < s.length() && s.charAt(i) == ',') {
                        i++;
                        continue;
                    }
                    if (i < s.length() && s.charAt(i) == '}') {
                        i++;
                        return m;
                    }
                    throw error("expected ',' or '}'");
                }
            }
            if (c == '[') {
                java.util.List<Object> l = new java.util.ArrayList<>();
                i++;
                ws();
                if (i < s.length() && s.charAt(i) == ']') {
                    i++;
                    return l;
                }
                for (;;) {
                    l.add(value());
                    ws();
                    if (i < s.length() && s.charAt(i) == ',') {
                        i++;
                        continue;
                    }
                    if (i < s.length() && s.charAt(i) == ']') {
                        i++;
                        return l;
                    }
                    throw error("expected ',' or ']'");
                }
            }
            if (c == '"') {
                return string();
            }
            if (s.startsWith("true", i)) {
                i += 4;
                return Boolean.TRUE;
            }
            if (s.startsWith("false", i)) {
                i += 5;
                return Boolean.FALSE;
            }
            if (s.startsWith("null", i)) {
                i += 4;
                return null;
            }
            int start = i;
            boolean integer = true;
            while (i < s.length() && "+-0123456789.eE".indexOf(s.charAt(i)) >= 0) {
                if (".eE".indexOf(s.charAt(i)) >= 0) {
                    integer = false;
                }
                i++;
            }
            if (start == i) {
                throw error("unexpected character");
            }
            String num = s.substring(start, i);
            try {
                return integer ? (Object) Long.parseLong(num) : (Object) Double.parseDouble(num);
            } catch (NumberFormatException e) {
                throw error("bad number");
            }
        }

        private String string() throws IOException {
            StringBuilder b = new StringBuilder();
            i++;
            while (i < s.length()) {
                char c = s.charAt(i++);
                if (c == '"') {
                    return b.toString();
                }
                if (c != '\\') {
                    b.append(c);
                    continue;
                }
                if (i >= s.length()) {
                    break;
                }
                char e = s.charAt(i++);
                switch (e) {
                    case '"', '\\', '/' -> b.append(e);
                    case 'b' -> b.append('\b');
                    case 'f' -> b.append('\f');
                    case 'n' -> b.append('\n');
                    case 'r' -> b.append('\r');
                    case 't' -> b.append('\t');
                    case 'u' -> {
                        if (i + 4 > s.length()) {
                            throw error("bad escape");
                        }
                        b.append((char) Integer.parseInt(s.substring(i, i + 4), 16));
                        i += 4;
                    }
                    default -> throw error("bad escape");
                }
            }
            throw error("unterminated string");
        }
    }
}
