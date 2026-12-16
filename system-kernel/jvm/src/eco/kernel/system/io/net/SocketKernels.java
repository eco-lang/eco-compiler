package eco.kernel.system.io.net;

import eco.kernel.system.io.Args;
import eco.kernel.system.io.Errno;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.util.ArrayList;
import java.util.List;

/**
 * The bodies of the {@code Eco.Kernel.Socket} and {@code Eco.Kernel.Tls} kernels (Socket.cpp, Udp.cpp, Tls.cpp):
 * each returns a Task that does its work every time it is stepped. Modes as natively: S (sync), P (blocking work on a
 * service thread, its result finished on the eco thread), R (the reactor completes the task by a {@link SocketEvent}),
 * A (parked on a listener or UDP socket). Payloads are the Elm tuples of the kernels' annotations. Eco thread.
 */
public final class SocketKernels {
    private SocketKernels() {}

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    private static Task unit() {
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code socketIoUnavailable}: the FErr Task of a kernel run without a reactor. */
    public static Task ioUnavailable(String op) {
        return Errno.failFErr(NetReactor.UNAVAILABLE_CODE,
                op + " " + NetReactor.UNAVAILABLE_CODE + " " + NetReactor.UNAVAILABLE_MESSAGE);
    }

    static boolean ioAvailable() {
        return reactor().ok();
    }

    static long i(Object v) {
        return (Long) v;
    }

    static String s(Object v) {
        return Rt.str(v);
    }

    static boolean b(Object v) {
        return v == Boolean.TRUE;
    }

    static List<String> strings(Object list) {
        List<String> out = new ArrayList<>();
        for (Object l = list; l instanceof Cons c; l = c.tail()) {
            out.add(s(c.head()));
        }
        return out;
    }

    // --- lookup ---------------------------------------------------------------------------------------------

    /** {@code lookup : String -> Task FErr (List String)} (P). */
    public static Object lookup(Object name) {
        String n = s(name);
        return Tasks.blocking(() -> NetOps.lookup(n), r -> {
            if (!r.code().isEmpty()) {
                return Errno.failFErr(r.code(), r.message());
            }
            Object list = Empty.INSTANCE;
            for (int k = r.addresses().size() - 1; k >= 0; k--) {
                list = Shapes.cons(Rt.fromJavaString(r.addresses().get(k)), list);
            }
            return Task.succeed(list);
        }, e -> Errno.failFErr("EIO", "getaddrinfo EIO " + n));
    }

    // --- connect --------------------------------------------------------------------------------------------

    /**
     * {@code socketStartConnect}: connects to {@code spec} over the transport {@code factory} makes (null: plain) and
     * completes the Task with the ConnT or the connect's FErr (R). Killing it cancels the connect.
     */
    static Runnable startConnect(Conn.ConnectSpec spec, Transport.Factory factory, Tasks.Completion done) {
        SocketTables.ensure();
        if (!ioAvailable()) {
            done.complete(ioUnavailable("connect"));
            return null;
        }
        long token = SocketTables.park(done);
        continueConnect(spec, factory, token);
        return () -> {
            SocketTables.take(token);
            SocketTables.cancelPendingConnect(token);
        };
    }

    /** {@code socketContinueConnect}: starts the connect for a task already parked under {@code token}. */
    static void continueConnect(Conn.ConnectSpec spec, Transport.Factory factory, long token) {
        Conn c = Conn.makeClient(spec, factory, token);
        SocketTables.addPendingConnect(token, c);
        reactor().submit(c::startConnect);
    }

    /** {@code tcpConnect : ( String, Int, Int ) -> ( Bool, Int ) -> Task FErr ConnT}. */
    public static Object tcpConnect(Object target, Object settings) {
        Tuple3 t = (Tuple3) target;
        Tuple2 st = (Tuple2) settings;
        Conn.ConnectSpec spec = new Conn.ConnectSpec(false, s(t.get(0)), Args.i(t, 1), Math.max(0, Args.i(t, 2)), b(st.get(0)), Args.i(st, 1));
        return Tasks.binding(done -> startConnect(spec, null, done));
    }

    /** {@code unixConnect : String -> Task FErr ConnT}. */
    public static Object unixConnect(Object path) {
        Conn.ConnectSpec spec = new Conn.ConnectSpec(true, s(path), 0, 0, false, 0);
        return Tasks.binding(done -> startConnect(spec, null, done));
    }

    // --- listen ---------------------------------------------------------------------------------------------

    /**
     * {@code completeListen}: the FErr of a failed listen, or records a listener over its channel, starts it on the
     * reactor and succeeds with the ListenT. Eco thread.
     */
    static Task completeListen(NetOps.ListenResult r, Transport.Factory factory) {
        if (r.failed()) {
            return Errno.failFErr(r.code, r.message);
        }
        if (!ioAvailable()) {
            r.discard();
            return ioUnavailable("listen");
        }
        SocketTables.ensure();
        long id = SocketTables.peekListenerId();
        boolean ownsPath = !r.createdPath.isEmpty();
        String listenPath = r.isUnix ? r.bound.text() : "";
        ListenerHandler h = new ListenerHandler(r.channel, id, r.isUnix, r.isV6, listenPath, ownsPath, factory);
        r.channel = null;
        r.createdPath = "";
        long got = SocketTables.addListener(h, r.bound);
        reactor().submit(h::start);
        return Task.succeed(SocketTables.buildListenT(got, r.bound));
    }

    /** A Task running {@code work} on a service thread and finishing its ListenResult with {@code complete}. */
    static Task listenTask(java.util.concurrent.Callable<NetOps.ListenResult> work,
            java.util.function.Function<NetOps.ListenResult, Task> complete) {
        return Tasks.binding(done -> {
            SocketTables.ensure();
            EventLoop.ServiceCall call = EventLoop.runOnService(work, r -> done.complete(complete.apply(r)),
                    e -> done.complete(Errno.failFErr("EIO", "listen EIO")));
            return call::cancel;
        });
    }

    /** {@code tcpListen : ( String, Int ) -> ( Int, Bool ) -> Task FErr ListenT}. */
    public static Object tcpListen(Object target, Object settings) {
        Tuple2 t = (Tuple2) target;
        Tuple2 st = (Tuple2) settings;
        String address = s(t.get(0));
        long port = Args.i(t, 1);
        long backlog = Args.i(st, 0);
        boolean v6only = b(st.get(1));
        return listenTask(() -> NetOps.tcpListen(address, port, backlog, v6only), r -> completeListen(r, null));
    }

    /** {@code unixListen : String -> ( Bool, Int ) -> Task FErr ListenT}. */
    public static Object unixListen(Object path, Object settings) {
        String p = s(path);
        Tuple2 st = (Tuple2) settings;
        boolean remove = b(st.get(0));
        long mode = Args.i(st, 1);
        return listenTask(() -> NetOps.unixListen(p, remove, mode), r -> completeListen(r, null));
    }

    // --- listener operations ------------------------------------------------------------------------------------

    /** {@code accept : Int -> Task FErr ConnT} (S or A). */
    public static Object accept(long id) {
        return Tasks.binding(done -> {
            SocketTables.ensure();
            return SocketTables.accept(id, done);
        });
    }

    /** {@code closeListener : Int -> Task FErr ()} (R). */
    public static Object closeListener(long id) {
        return Tasks.binding(done -> {
            SocketTables.ensure();
            return SocketTables.closeListener(id, done);
        });
    }

    /** {@code close : Int -> Task Never ()} (S): aborts the connection on the reactor. */
    public static Object close(long id) {
        return Tasks.sync(() -> {
            SocketTables.ensure();
            SocketTables.abortConnection(id, false);
            return unit();
        });
    }

    /** {@code reset : Int -> Task Never ()} (S): aborts with a TCP reset. */
    public static Object reset(long id) {
        return Tasks.sync(() -> {
            SocketTables.ensure();
            SocketTables.abortConnection(id, true);
            return unit();
        });
    }

    private interface Option {
        int set(Conn c);
    }

    private static Object optionTask(long id, Option fn) {
        return Tasks.binding(done -> {
            SocketTables.ensure();
            SocketTables.ConnEntry e = SocketTables.findConn(id);
            if (e == null || e.conn == null || e.isUnix) {
                done.complete(unit());
                return null;
            }
            Conn c = e.conn;
            long token = SocketTables.park(done);
            reactor().submit(() -> {
                int err = fn.set(c);
                SocketEvent ev = new SocketEvent(SocketEvent.Kind.OP_DONE);
                ev.token = token;
                if (err != 0) {
                    ev.failed = true;
                    ev.code = Errno.name(err);
                    ev.message = "setsockopt " + ev.code;
                }
                SocketEvents.post(ev);
            });
            return () -> SocketTables.take(token);
        });
    }

    /** {@code setNoDelay : Bool -> Int -> Task FErr ()} (R). */
    public static Object setNoDelay(Object on, long id) {
        boolean v = b(on);
        return optionTask(id, c -> c.setNoDelay(v));
    }

    /** {@code setKeepAlive : Int -> Int -> Task FErr ()} (R). */
    public static Object setKeepAlive(long seconds, long id) {
        return optionTask(id, c -> c.setKeepAlive(seconds));
    }

    /** {@code peerCredentials : Int -> Task FErr ( Int, Int, Int )} (S). */
    public static Object peerCredentials(long id) {
        return Tasks.sync(() -> {
            SocketTables.ensure();
            SocketTables.ConnEntry e = SocketTables.findConn(id);
            if (e == null || !e.isUnix) {
                return Errno.failFErr("EINVAL", "peerCredentials EINVAL");
            }
            if (e.cred == null) {
                return Errno.failFErr("ENOTSUP", "peerCredentials ENOTSUP");
            }
            return Task.succeed(Shapes.tuple3JJJ(e.cred.pid(), e.cred.uid(), e.cred.gid()));
        });
    }

    // --- UDP ---------------------------------------------------------------------------------------------------

    /** {@code udpBind : ( String, Int ) -> ( Bool, Bool, Bool ) -> Task FErr UdpT} (P). */
    public static Object udpBind(Object target, Object settings) {
        Tuple2 t = (Tuple2) target;
        Tuple3 st = (Tuple3) settings;
        String address = s(t.get(0));
        long port = Args.i(t, 1);
        boolean reuse = b(st.get(0));
        boolean broadcast = b(st.get(1));
        boolean v6only = b(st.get(2));
        return Tasks.binding(done -> {
            UdpTables.ensure();
            if (!ioAvailable()) {
                done.complete(ioUnavailable("bind"));
                return null;
            }
            EventLoop.ServiceCall call = EventLoop.runOnService(
                    () -> NetOps.udpBind(address, port, reuse, broadcast, v6only),
                    r -> {
                        if (!r.code.isEmpty()) {
                            done.complete(Errno.failFErr(r.code, r.message));
                            return;
                        }
                        java.nio.channels.DatagramChannel ch = r.channel;
                        r.channel = null;
                        done.complete(Task.succeed(UdpTables.add(ch, r.isV6, r.bound)));
                    },
                    e -> done.complete(Errno.failFErr("EIO", "bind EIO " + address + ":" + port)));
            return call::cancel;
        });
    }

    /** {@code udpSend : ( String, Int ) -> Bytes -> Int -> Task FErr ()} (R). */
    public static Object udpSend(Object to, Object data, long id) {
        Tuple2 t = (Tuple2) to;
        String address = s(t.get(0));
        long port = Args.i(t, 1);
        byte[] bytes = eco.kernel.elm.bytes.ElmBytes.toByteArray(data);
        return Tasks.binding(done -> {
            UdpTables.ensure();
            UdpTables.UdpEntry e = UdpTables.find(id);
            if (e == null || e.closed || e.handler == null) {
                done.complete(Errno.failFErr("ECANCELED", "send ECANCELED " + address + ":" + port));
                return null;
            }
            UdpHandler h = e.handler;
            long token = SocketTables.park(done);
            reactor().submit(() -> h.send(token, address, port, bytes));
            return () -> SocketTables.take(token);
        });
    }

    /** {@code udpReceive : Int -> Task FErr DgramT} (S or A). */
    public static Object udpReceive(long id) {
        return Tasks.binding(done -> {
            UdpTables.ensure();
            return UdpTables.receive(id, done);
        });
    }

    /** {@code udpClose : Int -> Task Never ()} (S). */
    public static Object udpClose(long id) {
        return Tasks.sync(() -> {
            UdpTables.ensure();
            UdpTables.close(id);
            return unit();
        });
    }

    /** {@code udpMembership : Bool -> String -> String -> Int -> Task FErr ()} (R). */
    public static Object udpMembership(Object join, Object group, Object iface, long id) {
        boolean j = b(join);
        String g = s(group);
        String in = s(iface);
        return Tasks.binding(done -> {
            UdpTables.ensure();
            UdpTables.UdpEntry e = UdpTables.find(id);
            if (e == null || e.closed || e.handler == null) {
                done.complete(Errno.failFErr("ECANCELED", (j ? "addMembership " : "dropMembership ") + "ECANCELED"));
                return null;
            }
            UdpHandler h = e.handler;
            long token = SocketTables.park(done);
            reactor().submit(() -> h.membership(token, j, g, in));
            return () -> SocketTables.take(token);
        });
    }

    // --- TLS ----------------------------------------------------------------------------------------------------

    /**
     * {@code Tls.connect : ( String, Int, Int ) -> ( Bool, Int ) -> ( String, ( Int, String ), List String ) -> Task
     * FErr ConnT}: builds the client configuration on a service thread, then connects with the TLS transport under
     * the same parked task (Tls.cpp {@code tlsConnectBody}).
     */
    public static Object tlsConnect(Object target, Object settings, Object tls) {
        Tuple3 t = (Tuple3) target;
        Tuple2 st = (Tuple2) settings;
        Tuple3 tt = (Tuple3) tls;
        Tuple2 vt = (Tuple2) tt.get(1);
        Conn.ConnectSpec spec = new Conn.ConnectSpec(false, s(t.get(0)), Args.i(t, 1), Math.max(0, Args.i(t, 2)), b(st.get(0)), Args.i(st, 1));
        String serverName = s(tt.get(0));
        long mode = Args.i(vt, 0);
        String pem = s(vt.get(1));
        List<String> alpn = strings(tt.get(2));
        return Tasks.binding(done -> {
            SocketTables.ensure();
            if (!ioAvailable()) {
                done.complete(ioUnavailable("connect"));
                return null;
            }
            long token = SocketTables.park(done);
            boolean[] connecting = {false};
            EventLoop.ServiceCall call = EventLoop.runOnService(
                    () -> TlsConfig.client(mode, pem, serverName, alpn),
                    cfg -> {
                        if (SocketTables.findParked(token)) {
                            connecting[0] = true;
                            continueConnect(spec, TlsTransport.clientFactory(cfg), token);
                        }
                    },
                    e -> {
                        String code = e instanceof TlsConfig.TlsError te ? te.code : "ERR_SSL_UNKNOWN";
                        SocketTables.resumeFail(token, code.isEmpty() ? "ERR_SSL_UNKNOWN" : code, e.getMessage());
                    });
            return () -> {
                SocketTables.take(token);
                if (connecting[0]) {
                    SocketTables.cancelPendingConnect(token);
                } else {
                    call.cancel();
                }
            };
        });
    }

    /**
     * {@code Tls.listen : ( String, Int ) -> ( Int, Bool ) -> ( String, String, List String ) -> Task FErr ListenT}:
     * one service job builds the server configuration and opens the listener (Tls.cpp {@code tlsListenBody}).
     */
    public static Object tlsListen(Object target, Object settings, Object tls) {
        Tuple2 t = (Tuple2) target;
        Tuple2 st = (Tuple2) settings;
        Tuple3 tt = (Tuple3) tls;
        String address = s(t.get(0));
        long port = Args.i(t, 1);
        long backlog = Args.i(st, 0);
        boolean v6only = b(st.get(1));
        String chain = s(tt.get(0));
        String key = s(tt.get(1));
        List<String> alpn = strings(tt.get(2));
        TlsConfig.Server[] cfg = new TlsConfig.Server[1];
        return listenTask(() -> {
            try {
                cfg[0] = TlsConfig.server(chain, key, alpn, false, false);
            } catch (TlsConfig.TlsError e) {
                NetOps.ListenResult r = new NetOps.ListenResult();
                r.code = e.code.isEmpty() ? "ERR_SSL_UNKNOWN" : e.code;
                r.message = e.getMessage();
                return r;
            }
            return NetOps.tcpListen(address, port, backlog, v6only);
        }, r -> completeListen(r, r.failed() ? null : TlsTransport.serverFactory(cfg[0])));
    }

    /** {@code Tls.info : Int -> Task FErr ( String, Maybe String, String )} (S). */
    public static Object tlsInfo(long id) {
        return Tasks.sync(() -> {
            SocketTables.ensure();
            SocketTables.ConnEntry e = SocketTables.findConn(id);
            if (e == null || e.tls == null) {
                return Errno.failFErr("EINVAL", "info EINVAL: not a TLS connection");
            }
            SocketEvent.TlsInfo info = e.tls;
            Object alpn = info.alpn().isEmpty() ? Empty.INSTANCE
                    : Rt.custom(0, new Object[] {Rt.fromJavaString(info.alpn())});
            return Task.succeed(Rt.tuple3(Rt.fromJavaString(info.protocol()), alpn,
                    Rt.fromJavaString(info.cipher())));
        });
    }
}
