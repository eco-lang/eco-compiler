package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.Socket;
import eco.kernel.system.Stream;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.net.NetAddr;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Function;
import kernel.support.KT;

/**
 * The eco/system socket kernels (eco.kernel.system.Socket, eco.kernel.system.io.net; plans/jvm-phase2-05-eco-kernels.md WP L):
 * address text in and out ({@code inet_pton} / {@code inet_ntop} rules), TCP echo with a half close, refused
 * connects and their Node-style message, accept/closeListener, lookup, UDP send/receive, a Unix socket with peer
 * credentials, and TCP options. Loopback only; ports come from the OS. Each case runs Elm Tasks on the event loop.
 */
public final class SocketTest {
    private SocketTest() {}

    private static final List<String> log = new ArrayList<>();

    private static Task then(Object task, Function<Object, Object> f) {
        return Task.andThen(fn1(v -> f.apply(v)), task);
    }

    private static Task orLog(String label, Object task) {
        return Task.onError(fn1(e -> {
            log.add(label + ": err " + showV(e));
            return Task.succeed(Empty.INSTANCE);
        }), (Task) task);
    }

    private static String showV(Object v) {
        if (v instanceof ElmBytes) {
            return "bytes:" + new String(ElmBytes.toByteArray(v), StandardCharsets.ISO_8859_1);
        }
        if (v instanceof Custom c && c.tag() == 0 && c.arity() == 1) {
            return "Just " + showV(c.get(0));
        }
        return show(v).replace("\u0001","^A").replace("\u001f","|");
    }

    private static List<String> run(Object task) {
        log.clear();
        EventLoop.rawSpawn(orLog("failed", task));
        EventLoop.runEventLoop();
        return new ArrayList<>(log);
    }

    private static Object bytes(String s) {
        return ElmBytes.wrap(s.getBytes(StandardCharsets.ISO_8859_1));
    }

    private static long connId(Object connT) {
        return ((Tuple3) connT).getLong(0);
    }

    private static long readable(Object connT) {
        return ((Tuple2) ((Tuple3) connT).get(1)).getLong(0);
    }

    private static long writable(Object connT) {
        return ((Tuple2) ((Tuple3) connT).get(1)).getLong(1);
    }

    private static Tuple3 remote(Object connT) {
        return (Tuple3) ((Tuple2) ((Tuple3) connT).get(2)).get(1);
    }

    private static Tuple3 local(Object connT) {
        return (Tuple3) ((Tuple2) ((Tuple3) connT).get(2)).get(0);
    }

    private static long listenPort(Object listenT) {
        return ((Tuple3) ((Tuple2) listenT).get(1)).getLong(2);
    }

    /** Reads until the end (a read failing with {@code Closed}, kind 0), logging the text under {@code label}. */
    private static Task readAll(String label, long id, StringBuilder acc) {
        Task step = then(Stream.read(id), v -> {
            acc.append(new String(ElmBytes.toByteArray(v), StandardCharsets.ISO_8859_1));
            return readAll(label, id, acc);
        });
        return Task.onError(fn1(e -> {
            if (((Tuple2) e).get(0).equals(0L)) {
                log.add(label + ": " + acc);
                return Task.succeed(Empty.INSTANCE);
            }
            return Task.fail(e);
        }), step);
    }

    private static Task sleep(double ms) {
        return eco.runtime.platform.Tasks.binding(done -> {
            EventLoop.Timer timer = EventLoop.scheduleCallback(ms, () -> done.succeed(Empty.INSTANCE));
            return () -> EventLoop.withdraw(timer);
        });
    }

    private static Object tcpListenLocal() {
        return Socket.tcpListen(Rt.tuple2(s("127.0.0.1"), 0L), Rt.tuple2(511L, Boolean.FALSE));
    }

    private static Object tcpConnect(long port) {
        return Socket.tcpConnect(Rt.tuple3(s("127.0.0.1"), port, 0L), Rt.tuple2(Boolean.FALSE, 0L));
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("SocketTest");

        // --- address text ---------------------------------------------------------------------------
        t.eq("v6 loopback","::1", NetAddr.formatV6(NetAddr.parseIPv6("::1")));
        t.eq("v6 any","::", NetAddr.formatV6(NetAddr.parseIPv6("0:0:0:0:0:0:0:0")));
        t.eq("v6 mapped","::ffff:127.0.0.1", NetAddr.formatV6(NetAddr.parseIPv6("::ffff:7f00:1")));
        t.eq("v6 longest run","2001:db8::1:0:0:1", NetAddr.formatV6(NetAddr.parseIPv6("2001:db8:0:0:1:0:0:1")));
        t.eq("v6 single zero kept","1:0:2:3:4:5:6:7", NetAddr.formatV6(NetAddr.parseIPv6("1:0:2:3:4:5:6:7")));
        t.ok("v4 leading zero rejected", NetAddr.parseIPv4("127.0.0.01") == null);
        t.ok("v4 bad", NetAddr.parseIPv4("1.2.3") == null && NetAddr.parseIPv4("256.1.1.1") == null);
        t.ok("v6 bad", NetAddr.parseIPv6("1::2::3") == null && NetAddr.parseIPv6(":1") == null);
        t.ok("scope on v4 rejected", NetAddr.parse("127.0.0.1%1", 0) == null);
        t.ok("port range", NetAddr.parse("127.0.0.1", 65536) == null && NetAddr.parse("127.0.0.1", 65535) != null);
        t.eq("unix too long", 36, NetAddr.checkUnixPath("x".repeat(108)));
        t.eq("unix empty", 2, NetAddr.checkUnixPath(""));

        // --- TCP echo with a half close -----------------------------------------------------------------
        EventLoop.reset();
        Streams.resetForTest();
        List<String> got = run(then(tcpListenLocal(), lt -> {
            long lid = ((Tuple2) lt).getLong(0);
            long port = listenPort(lt);
            log.add("port nonzero: " + (port > 0));
            Task server = then(Socket.accept(lid), sc -> then(readAll("server got", readable(sc), new StringBuilder()),
                    x -> then(Stream.write(bytes("pong"), writable(sc)), y -> Stream.closeWritable(writable(sc)))));
            Task client = then(tcpConnect(port), cc -> {
                log.add("client remote: " + show(remote(cc)).replace(Long.toString(port), "P"));
                log.add("client local host: " + show(local(cc).get(1)));
                return then(Stream.write(bytes("ping"), writable(cc)), x -> then(Stream.closeWritable(writable(cc)),
                        y -> then(readAll("client got", readable(cc), new StringBuilder()),
                                z -> then(Socket.close(connId(cc)), w -> Socket.closeListener(lid)))));
            });
            return then(EventLoop.spawnTask(orLog("server", server)), p -> client);
        }));
        t.eq("tcp echo", List.of("port nonzero: true","client remote: (0,\"127.0.0.1\",P)",
                "client local host: \"127.0.0.1\"","server got: ping","client got: pong"), got);

        // --- refused ---------------------------------------------------------------------------------------
        long freePort;
        try (java.net.ServerSocket ss = new java.net.ServerSocket(0)) {
            freePort = ss.getLocalPort();
        }
        got = run(orLog("refused", tcpConnect(freePort)));
        t.eq("refused", List.of("refused: err (\"ECONNREFUSED\",\"connect ECONNREFUSED 127.0.0.1:" + freePort
                + "\")"), got);

        // --- listener: accept after close, close twice --------------------------------------------------------
        got = run(then(tcpListenLocal(), lt -> {
            long lid = ((Tuple2) lt).getLong(0);
            return then(Socket.closeListener(lid), a -> then(Socket.closeListener(lid),
                    b -> orLog("accept after close", Socket.accept(lid))));
        }));
        t.eq("closed listener", List.of("accept after close: err (\"ECANCELED\",\"accept ECANCELED\")"), got);

        // --- lookup ------------------------------------------------------------------------------------------
        got = run(then(orLog("empty", Socket.lookup(Empty.INSTANCE)), x -> then(Socket.lookup(s("127.0.0.1")), v -> {
            log.add("literal: " + show(v));
            return Task.succeed(Empty.INSTANCE);
        })));
        t.eq("lookup", List.of("empty: err (\"ENOTFOUND\",\"getaddrinfo ENOTFOUND \")","literal: [\"127.0.0.1\"]"),
                got);

        // --- UDP ----------------------------------------------------------------------------------------------
        Object bindLocal = Socket.udpBind(Rt.tuple2(s("127.0.0.1"), 0L),
                Rt.tuple3(Boolean.FALSE, Boolean.FALSE, Boolean.FALSE));
        got = run(then(bindLocal, a -> then(bindLocal, b -> {
            long aId = ((Tuple2) a).getLong(0);
            long bId = ((Tuple2) b).getLong(0);
            long bPort = ((Tuple2) ((Tuple2) b).get(1)).getLong(1);
            long aPort = ((Tuple2) ((Tuple2) a).get(1)).getLong(1);
            return then(Socket.udpSend(Rt.tuple2(s("127.0.0.1"), bPort), bytes("dgram"), aId),
                    x -> then(Socket.udpReceive(bId), d -> {
                        Tuple2 dg = (Tuple2) d;
                        Tuple2 from = (Tuple2) dg.get(1);
                        log.add("udp " + showV(dg.get(0)) + " from " + from.get(0) + " port ok " + (from.get(1).equals(aPort)));
                        return then(Socket.udpClose(aId), y -> then(Socket.udpClose(bId),
                                z -> orLog("receive after close", Socket.udpReceive(bId))));
                    }));
        })));
        t.eq("udp", List.of("udp bytes:dgram from 127.0.0.1 port ok true",
                "receive after close: err (\"ECANCELED\",\"receive ECANCELED\")"), got);

        // --- Unix socket and peer credentials ----------------------------------------------------------------
        Path dir = Files.createTempDirectory("eco-sock-test");
        String path = dir.resolve("s.sock").toString();
        got = run(then(Socket.unixListen(s(path), Rt.tuple2(Boolean.FALSE, 0600L)), lt -> {
            long lid = ((Tuple2) lt).getLong(0);
            try {
                log.add("mode: " + java.nio.file.attribute.PosixFilePermissions.toString(
                        Files.getPosixFilePermissions(Path.of(path))));
            } catch (java.io.IOException e) {
                log.add("mode: " + e);
            }
            return then(EventLoop.spawnTask(then(Socket.accept(lid), sc -> then(
                    Socket.peerCredentials(connId(sc)), cr -> {
                        log.add("server cred pid self: " + ((Tuple3) cr).get(0).equals(ProcessHandle.current().pid()));
                        return Task.succeed(Empty.INSTANCE);
                    }))), p -> then(Socket.unixConnect(s(path)), cc -> then(Socket.peerCredentials(connId(cc)), cr -> {
                        log.add("client cred pid self: " + ((Tuple3) cr).get(0).equals(ProcessHandle.current().pid()));
                        log.add("client remote: " + show(remote(cc)));
                        return then(Socket.setNoDelay(Boolean.TRUE, connId(cc)), x -> then(sleep(300),
                                w -> then(Socket.close(connId(cc)), y -> Socket.closeListener(lid))));
                    })));
        }));
        t.eq("unix", List.of("mode: rw-------","client cred pid self: true","client remote: (1,\"" + path
                + "\",0)","server cred pid self: true"), got);
        t.ok("socket file removed on close", !Files.exists(Path.of(path)));
        got = run(orLog("connect missing", Socket.unixConnect(s(path))));
        t.eq("unix missing", List.of("connect missing: err (\"ENOENT\",\"connect ENOENT " + path + "\")"), got);
        Files.deleteIfExists(dir);

        // --- TCP options on a live connection; peer credentials of TCP -------------------------------------------
        got = run(then(tcpListenLocal(), lt -> {
            long lid = ((Tuple2) lt).getLong(0);
            return then(tcpConnect(listenPort(lt)), cc -> then(Socket.setNoDelay(Boolean.TRUE, connId(cc)),
                    a -> then(Socket.setKeepAlive(2L, connId(cc)), b -> then(orLog("tcp cred",
                            Socket.peerCredentials(connId(cc))), c -> {
                                log.add("options ok");
                                return then(Socket.reset(connId(cc)), d -> Socket.closeListener(lid));
                            }))));
        }));
        t.eq("options", List.of("tcp cred: err (\"EINVAL\",\"peerCredentials EINVAL\")","options ok"), got);
        t.done();
    }
}
