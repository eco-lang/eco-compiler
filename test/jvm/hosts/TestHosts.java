package hosts;

import eco.kernel.elm.bytes.ElmBytes;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.PortHost;
import eco.runtime.platform.PortJson;
import eco.runtime.platform.Ports;
import eco.runtime.EcoMain;
import eco.runtime.ElmChar;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.TypeTable;

/**
 * The port host of the JVM E2E runner (test/scripts/run-jvm-e2e.js, plans/jvm-phase2-03-runner.md
 * step 5), attached to every test program with {@code -Deco.port.host=hosts.TestHosts}, as the native
 * harness installs its hosts in every child (test/ElmE2ETestBase.hpp {@code installPortEchoBounce}).
 * A program without these ports is not touched: each host subscribes only to a port the program
 * registered. It serves, as the native AOT port host does (test/aot_port_host.cpp):
 *
 * <ul>
 *   <li>the echo ({@code echoOut} to {@code echoIn}, ElmE2ETestBase.hpp:784-807,
 *       aot_port_host.cpp:89-108): a value of {@code echoIn}'s own type is sent back as it is;
 *       otherwise through the JSON a JavaScript host would see ({@link PortJson}), and a value
 *       {@code echoIn} refuses ends the program with the message on stderr and exit status 1;</li>
 *   <li>the direct-builder hosts of test/support/DirectHarness.hpp: {@code directOut} to
 *       {@code directIn} (PortDirectBuildTest) and {@code sealNamed}/{@code sealNamedStale} to
 *       {@code sealedNamed}/{@code sealedNamedStale} ({@link Direct});</li>
 *   <li>the emit harness of PortBytesEmitTest with the AOT host's semantics
 *       (aot_port_host.cpp:14-17, 156-188): the verdict is always 1, and ops 7 and 8, which need the
 *       native runtime's emit test hooks, are served as op 0 ({@link Emit}).</li>
 * </ul>
 *
 * <p>Not served: the lent-buffer host ({@code lendOut}, PortBytesLentTest) and the host behind a
 * frame without unwind information ({@code directNoCfiOut}): both pin native memory behaviour.
 */
public final class TestHosts implements PortHost {
    /** The program's type table (the port payload types). */
    static TypeTable types() {
        return TypeTable.current();
    }

    @Override
    public void attach() {
        if (Ports.exists("echoOut") && !Ports.isIncoming("echoOut")) {
            Ports.subscribe("echoOut", new Ports.PortListener() {
                @Override
                public void onValue(Object value, long typeId) {
                    echo(value, typeId);
                }

                // An Int, Float or Char payload bounces back raw when the ports' types agree (PORT_008:
                // the native echo host reads and builds it with no box).
                @Override
                public void onInt(long value, long typeId) {
                    if (typeId == Ports.typeId("echoIn") && Ports.isIncoming("echoIn")) {
                        sent(Ports.sendInt("echoIn", value, typeId));
                    } else {
                        echo(Long.valueOf(value), typeId);
                    }
                }

                @Override
                public void onFloat(double value, long typeId) {
                    if (typeId == Ports.typeId("echoIn") && Ports.isIncoming("echoIn")) {
                        sent(Ports.sendFloat("echoIn", value, typeId));
                    } else {
                        echo(Double.valueOf(value), typeId);
                    }
                }

                @Override
                public void onChar(int value, long typeId) {
                    if (typeId == Ports.typeId("echoIn") && Ports.isIncoming("echoIn")) {
                        sent(Ports.sendChar("echoIn", value, typeId));
                    } else {
                        echo(ElmChar.of(value), typeId);
                    }
                }
            });
        }
        Direct.install();
        Emit.install();
    }

    /** The echo bounce (ElmE2ETestBase.hpp portEchoBounce). Eco thread. */
    static void echo(Object payload, long typeId) {
        if (!Ports.exists("echoIn") || !Ports.isIncoming("echoIn")) {
            return;   // native: a send to an unregistered port is dropped
        }
        long want = Ports.typeId("echoIn");
        Object value = payload;
        if (typeId != want) {
            try {
                value = PortJson.fromJson(PortJson.toJson(payload, typeId), want, "echoIn");
            } catch (PortJson.DecodeError e) {
                fail(e.getMessage());
            }
        }
        if (Ports.send("echoIn", value, want) == Ports.SEND_REJECTED) {
            fail(Ports.lastError());
        }
    }

    private static void sent(int result) {
        if (result == Ports.SEND_REJECTED) {
            fail(Ports.lastError());
        }
    }

    /** The message on stderr, then exit status 1 (std::fprintf(stderr, ...); std::exit(1)). */
    static void fail(String message) {
        System.err.print(message + "\n");
        System.err.flush();
        throw EcoMain.exit(1);
    }

    // --- Values of the payload types ---------------------------------------------------------------

    /** The slot of record field {@code name} in a value of record type {@code typeId}, or -1. */
    static int fieldSlot(long typeId, String name) {
        TypeTable tt = types();
        int id = (int) typeId;
        if (tt == null || !tt.valid(id) || tt.kind(id) != TypeTable.KIND_RECORD) {
            return -1;
        }
        int ff = tt.recordFirstField(id);
        for (int i = 0; i < tt.recordFieldCount(id); i++) {
            if (name.equals(tt.fieldName(ff + i))) {
                return i;
            }
        }
        return -1;
    }

    /** The record field count of type {@code typeId} (0 when it is not a record). */
    static int fieldCount(long typeId) {
        TypeTable tt = types();
        int id = (int) typeId;
        return tt != null && tt.valid(id) && tt.kind(id) == TypeTable.KIND_RECORD ? tt.recordFieldCount(id) : 0;
    }

    /** The type of record field {@code name} of record type {@code typeId}, or -1. */
    static long fieldType(long typeId, String name) {
        int slot = fieldSlot(typeId, name);
        return slot < 0 ? -1 : types().fieldType(types().recordFirstField((int) typeId) + slot);
    }

    /** Field {@code name} of record value {@code v} of type {@code typeId}. */
    static Object field(Object v, long typeId, String name) {
        int slot = fieldSlot(typeId, name);
        if (slot < 0 || !(v instanceof Record r) || slot >= r.arity()) {
            throw new IllegalStateException("host: no field " + name + " in a value of type " + typeId);
        }
        return r.get(slot);
    }

    /** The tag of constructor {@code name} of custom type {@code typeId}. */
    static int ctorTag(long typeId, String name) {
        TypeTable tt = types();
        int id = (int) typeId;
        int first = tt.firstCtor(id);
        for (int i = 0; i < tt.ctorCount(id); i++) {
            if (name.equals(tt.ctorName(first + i))) {
                return tt.ctorTag(first + i);
            }
        }
        throw new IllegalStateException("host: no constructor " + name + " in type " + typeId);
    }

    /** A record of type {@code typeId} from (name, value) pairs, each put in its layout slot. */
    static Object record(long typeId, Object... namesAndValues) {
        Object[] fields = new Object[fieldCount(typeId)];
        for (int i = 0; i < namesAndValues.length; i += 2) {
            int slot = fieldSlot(typeId, (String) namesAndValues[i]);
            if (slot < 0) {
                throw new IllegalStateException("host: no field " + namesAndValues[i] + " in type " + typeId);
            }
            fields[slot] = namesAndValues[i + 1];
        }
        return Rt.record(fields);
    }

    /** Direct-builder hosts (test/support/DirectHarness.hpp). */
    static final class Direct {
        private Direct() {}

        static void install() {
            if (Ports.exists("directOut") && !Ports.isIncoming("directOut")) {
                Ports.subscribe("directOut", (v, t) -> directBuild(v, t, "directIn"));
            }
            if (Ports.exists("sealNamed") && !Ports.isIncoming("sealNamed")) {
                Ports.subscribe("sealNamed", (v, t) -> sealNamed(v, t, "sealedNamed"));
            }
            if (Ports.exists("sealNamedStale") && !Ports.isIncoming("sealNamedStale")) {
                // No collection moves a value on the JVM, so the late read is never stale: the
                // answer is sealNamed's (DirectHarness.hpp sealNamed, readLate without ECO_VALUE_STALE).
                Ports.subscribe("sealNamedStale", (v, t) -> sealNamed(v, t, "sealedNamedStale"));
            }
        }

        /**
         * directOut {name, data, items} -> {name, reversed, items, size}: name and items shared, the
         * bytes reversed, size Empty | Small n (n <= 8) | Large n ("large " ++ n) (DirectHarness.hpp
         * directBuild).
         */
        static void directBuild(Object payload, long typeId, String inPort) {
            if (!Ports.exists(inPort)) {
                return;
            }
            long inType = Ports.typeId(inPort);
            Object name = field(payload, typeId, "name");
            byte[] data = ElmBytes.toByteArray(field(payload, typeId, "data"));
            Object items = field(payload, typeId, "items");
            byte[] reversed = new byte[data.length];
            for (int i = 0; i < data.length; i++) {
                reversed[i] = data[data.length - 1 - i];
            }
            long sizeType = fieldType(inType, "size");
            int n = data.length;
            Object size;
            if (n == 0) {
                size = Rt.nullCons(ctorTag(sizeType, "Empty"));
            } else if (n <= 8) {
                size = Rt.custom(ctorTag(sizeType, "Small"), new Object[] {Rt.boxInt(n)});
            } else {
                size = Rt.custom(ctorTag(sizeType, "Large"), new Object[] {Rt.boxInt(n), Rt.fromJavaString("large " + n)});

            }
            Object answer = record(inType, "name", name, "reversed", ElmBytes.wrap(reversed), "items", items, "size", size);
            check(Ports.send(inPort, answer, inType), "send " + inPort);
        }

        /** sealNamed {name, data} -> the same shape, data XOR 0x5A (DirectHarness.hpp sealNamed). */
        static void sealNamed(Object payload, long typeId, String inPort) {
            if (!Ports.exists(inPort)) {
                return;
            }
            long inType = Ports.typeId(inPort);
            byte[] data = ElmBytes.toByteArray(field(payload, typeId, "data"));
            byte[] sealed = new byte[data.length];
            for (int i = 0; i < data.length; i++) {
                sealed[i] = (byte) (data[i] ^ 0x5A);
            }
            Object answer = record(inType, "name", field(payload, typeId, "name"), "data", ElmBytes.wrap(sealed));
            check(Ports.send(inPort, answer, inType), "send " + inPort);
        }

        /** DirectHarness.hpp check: a failed call reported on stderr; the program's own checks then fail. */
        static void check(int rc, String what) {
            if (rc != Ports.SEND_QUEUED) {
                System.err.print("HOST " + what + " failed (" + rc + "): " + Ports.lastError() + "\n");
                System.err.flush();
            }
        }
    }

    /** PortBytesEmitTest's emit harness, as the AOT host serves it (aot_port_host.cpp:110-188). */
    static final class Emit {
        private Emit() {}

        /** eco_port_emit results (eco_embed.h): the fill cancelled, and an emit made inside a fill. */
        static final int EMIT_CANCELLED = 2;
        static final int EMIT_NESTED = 4;

        /** The thread of the last op 5 or 6, joined by the next request. */
        private static Thread worker;

        static void install() {
            if (Ports.exists("emitOut") && !Ports.isIncoming("emitOut")) {
                Ports.subscribe("emitOut", (v, t) -> onRequest(v));
            }
        }

        static void emitReversed(byte[] body) {
            byte[] out = new byte[body.length];
            for (int i = 0; i < body.length; i++) {
                out[i] = body[body.length - 1 - i];
            }
            Ports.send("emitIn", ElmBytes.wrap(out));
        }

        static void emitByte(String port, int b) {
            Ports.send(port, ElmBytes.wrap(new byte[] {(byte) b}));
        }

        static void onRequest(Object request) {
            joinWorker();
            byte[] all = ElmBytes.toByteArray(request);
            if (all.length == 0) {
                return;
            }
            int op = all[0] & 0xFF;
            byte[] body = java.util.Arrays.copyOfRange(all, 1, all.length);
            switch (op) {
                case 3 -> emitByte("emitIn", EMIT_CANCELLED);
                case 4 -> emitByte("emitIn", EMIT_NESTED);
                case 5 -> {
                    Thread t = new Thread(() -> emitReversed(body), "emit-host-op5");
                    t.start();
                    join(t);
                }
                case 6 -> {
                    // The result and the verdict come from the thread, after this callback has returned;
                    // a HOST hold keeps the program up until the thread has sent both (PortHost).
                    EventLoop.Hold hold = EventLoop.acquireHold(EventLoop.HoldKind.HOST, "emit harness op 6");
                    worker = new Thread(() -> {
                        try {
                            emitReversed(body);
                            emitByte("emitVerdict", 1);
                        } finally {
                            hold.release();
                        }
                    }, "emit-host-op6");
                    worker.start();
                    return;
                }
                default -> emitReversed(body);   // 0, 1, 2, and 7 and 8 without the runtime's hooks
            }
            emitByte("emitVerdict", 1);
        }

        private static void joinWorker() {
            if (worker != null) {
                join(worker);
                worker = null;
            }
        }

        private static void join(Thread t) {
            boolean interrupted = false;
            while (true) {
                try {
                    t.join();
                    break;
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) {
                Thread.currentThread().interrupt();
            }
        }
    }
}
