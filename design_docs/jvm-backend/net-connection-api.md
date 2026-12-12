# Sockets connection API (JVM kernels, package `eco.kernel.io.net`)

Published by the sockets kernel owner for the HTTP server and WebSocket kernels. It is a 1:1 port
of the native reactor / `Conn` / `ConnProtocol` / `ListenerHandler`, so the C++ `ConnProtocol`
code of the HTTP/1, HTTP/2 and WebSocket protocols ports directly.

## Reactor

`NetReactor.instance()`; `ok()`; `submit(Runnable)` (any thread); `nowMs()`; `add(Handler,
SelectableChannel)`; `setInterest(Handler, read, write) -> errno`; `setTimer(Handler, monoMs)`;
`remove(Handler)`; `afterDeregister(Runnable)`; `closeAll(waitMs)`. Abstract class
`NetReactor.Handler { onReady(r, w, err); onTimer(); onCloseAll(); }`. One daemon thread; every
`Conn`/listener method runs on it.

## Connection (`Conn`, reactor thread)

- `static Conn makeClient(Conn.ConnectSpec(isUnix, address, port, timeoutMs, noDelay,
  keepAliveSec), Transport.Factory factoryOrNull, long token)`;
  `setConnectCallback((conn, ok, code, message) -> ...)` (then the result goes to the callback,
  not a `SocketEvent`); `startConnect()`; `boolean cancelConnect()` (any thread).
- `static Conn makeAccepted(SocketChannel, isUnix, isV6, Transport orNull)`;
  `beginServer(deadlineMs, (conn, ok) -> ...)`.
- `setProtocol(ConnProtocol, byte[] leftover)`; `protocol()`; `face()`;
  `setFaceDetachedReason(String)`.
- `write(byte[], IntConsumer done /* 0 or errno */)`; `long outbound()`; `updateInterest()`;
  `shutdownWrite(IntConsumer)` (half-close: TLS close_notify then FIN); `cancelWrites(err)`;
  `closeGraceful(drainMs)`; `abort(boolean reset)`.
- `setDeadline(timerId 0..7, monoMs)` / `deadline(id)` — `TIMER_IDLE=2, HEADERS=3, REQUEST=4,
  HEARTBEAT=5, PONG=6, CLOSE_HANDSHAKE=7` are free for protocols.
- `addCloseHook(Consumer<Conn>)`; `describe(SocketEvent ev, String listenPath)` (fills
  local/remote endpoints, TLS info); `setNoDelay(bool)` / `setKeepAlive(sec) -> errno`;
  `tlsInfo() -> SocketEvent.TlsInfo(protocol, alpn, cipher)` or null.
- State getters: `phase()`, `eofSeen()`, `readError()`, `readErrorReason()`, `writeError()`,
  `writeErrorReason()`, `writeEnded()`, `aborted()`, `closing()`, `isUnix()`.
- Constants `LOW_WATERMARK = 64 KiB`, `FACE_DRAIN_MS = 2000`.

## `ConnProtocol` (reactor thread; native semantics)

`onOpen(Conn)`; `onData(Conn, byte[] buf, int off, int len)` (copy what you keep); `onEof(Conn)`;
`onError(Conn, int errno, String "read X" / "write X")`; `onWritable(Conn)`; `onTimer(Conn, int
id)`; `onCloseAll(Conn)`; `boolean wantsRead()`.

## Listener

`new ListenerHandler(ServerSocketChannel boundAndListening, long id, isUnix, isV6, String
unixPath, boolean ownsPath, Transport.Factory orNull)`; `setCallbackMode(Function<Conn,
ConnProtocol> factory, long maxConnections /* -1 none */)` (before `start`; native callback mode:
no `SocketEvent`s, the connection stays on the reactor); `start()`; `addCredit(n)`;
`setUnlimited(on)`; `close()`. Constants `MAX_HANDSHAKES = 64`, `HANDSHAKE_TIMEOUT_MS = 120000`.

Blocking listen on a service thread: `NetOps.tcpListen(address, port, backlog, ipv6Only) ->
NetOps.ListenResult { channel, isV6, bound (SocketEvent.Endpoint), code, message; discard() }`
with native messages (`"listen EADDRINUSE addr:port"`); `NetOps.unixListen(path, removeExisting,
mode)`; `NetOps.lookup(name)`.

## TLS

`TlsConfig.server(chainPem, keyPem, List<String> alpn, boolean alpnNoAck, boolean h2Ciphers)
throws TlsConfig.TlsError(code, getMessage())`; `TlsConfig.client(long mode 0/1/2, String pem,
String serverName, List<String> alpn) throws TlsError` (`EINVAL` for a bad ALPN name,
`ERR_SSL_NO_CERTIFICATES`, …). Factories: `TlsTransport.serverFactory(TlsConfig.Server)`,
`TlsTransport.clientFactory(TlsConfig.Client)`. After the handshake `conn.tlsInfo().alpn()` (`""`
when none). Transport errors use OpenSSL-style codes (`ERR_SSL_<reason>`, `CERT_HAS_EXPIRED`, …).

## WebSocket entry points (see `ws-transport-contract.md` §3–4)

Class `NetWsTransport implements eco.kernel.io.ws.WsTransport, ConnProtocol`:

- `static TakeOver takeOverForUpgrade(long connId, String detachReason)` (eco thread; waits
  briefly for the reactor; checks as `WebSocket.cpp:345-370`). `TakeOver` is a sealed interface of
  the records `Gone()`, `Taken()`, `Busy()`, `Ok(WsTransport transport, byte[] bufferedReadAhead)`.
- `static NetWsTransport.Dial connect(String address, long port, long timeoutMs, TlsConfig.Client
  tlsOrNull, NetWsTransport.ConnectCallback { ok(WsTransport); fail(String code, String message); })`
  (any thread; callbacks on the reactor thread; Socket's messages; `Dial.cancel()` returns boolean).
- The TLS builder is `TlsConfig.client`; `alpn()` and `isTls()` come from the handshake.

`NetWsTransport` enters the tree only once `eco.kernel.io.ws.WsTransport` is in the tree; the rest
of the package does not depend on `ws`.
