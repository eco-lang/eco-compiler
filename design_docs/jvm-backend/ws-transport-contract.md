# WebSocket transport contract (JVM kernels)

Published by the WebSocket kernel owner (package `eco.kernel.io.ws`); implemented or called by the
HTTP server (`eco.kernel.io.http`, `eco.kernel.eco.HttpServer`) and the sockets layer
(`eco.kernel.io.net`, `eco.kernel.eco.Socket`). Sources: `HttpUpgrade.cpp`, `WebSocket.cpp`,
`WsHandshake.cpp`, `H2StreamPort.hpp`. The WebSocket package imports neither of the other packages.

## 1. `interface WsTransport` — a byte connection (TCP or TLS) handed to WebSocket code

All methods may be called from any thread.

- `void attach(WsTransport.Receiver r)` — start delivering inbound bytes to `r`. Bytes already read
  past the HTTP head are passed separately (see 2).
- `interface Receiver { void onData(byte[] b); void onEof(); void onError(int errno, String reason
  /* Node-style, e.g. "read ECONNRESET" */); void onClosed(); /* transport fully gone, incl. after
  abort() */ }` — callbacks serialised (one at a time), in order, on any thread.
- `void write(byte[] bytes, java.util.function.IntConsumer done)` — in order, non-blocking;
  `done(0)` once taken, or `done(errno)`.
- `long outbound()` — bytes queued and not yet written.
- `void setReadPaused(boolean paused)` — back-pressure: stop or resume calling `onData`.
- `void closeGraceful(long drainMs)` — half-close after queued writes, then close; force-abort after
  `drainMs`.
- `void abort()` — close at once (no RST).
- `WsEndpoint local(); WsEndpoint remote();` — `record WsEndpoint(int kind /*0 inet, 1 unix*/,
  String text, long port)`, as `SockEndpoint`.
- `String alpn()` — `""` when none.
- `default void setNoDelay(boolean on) {}`

## 2. Called by the HTTP server, on the eco thread, from its `Http.Server.upgradeRequest` kernel

Port of `httpServerTakeUpgradeBody` (`HttpUpgrade.cpp`).

**HTTP/1.1:** `long eco.kernel.io.ws.WsHandshakes.addServerHandshake(WsTransport conn, byte[]
leftover, eco.kernel.platform.EventLoop.Hold peerHold)`

- The server first stops HTTP parsing on the connection (native `Http1Protocol::takeUpgradeHead`).
  After that nothing more on it is HTTP, and server close must not touch it.
- `leftover` = the bytes read past the request head.
- `peerHold` = the request's delivery hold. It moves to the WebSocket code, which releases it when
  the handshake is answered or dropped, or when the connection goes (it runs the watch mode,
  `HoldProtocol(gone)`, itself; the server does not post `HandshakeGone`).
- If the connection is already gone when the hand-over runs, call
  `WsHandshakes.addServerHandshake(null, null, hold)`: a later open fails `ECONNRESET "socket closed"`.
- Returns the handshake id. The server builds its own Task result
  `( hsId, (method,target,version), (headers,isH2,remote) )`. Helper:
  `WsHandshakes.upgradeResult(long hsId, String method, String target, String version,
  List<String[]> headers, boolean isH2, WsEndpoint remote)` returns that Elm tuple (not a Task).

**HTTP/2 (extended CONNECT, RFC 8441):** `long WsHandshakes.addServerH2Handshake(H2PendingUpgrade up,
EventLoop.Hold peerHold)`. The server implements `H2PendingUpgrade` (`H2StreamPort.hpp`); its
methods are called from any thread:

- `boolean describe(WsEndpoint[] localRemoteOut)`
- `boolean accept(int status, List<String[]> headers, H2StreamPort port)` — answers HEADERS without
  END_STREAM, then calls `port.bind(H2Tunnel tunnel, byte[] bufferedDataSoFar)`, and from then on
  reports stream events to `port.streamData(byte[])` / `streamEnd()` / `streamReset(int h2code)` /
  `streamWritable()`.
- `void reject(int status, List<String[]> headers, byte[] body, Runnable done)`
- `void abandon()` — RST_STREAM CANCEL if still pending.

The server also implements `H2Tunnel` per stream: `boolean tunnelWrite(byte[])`, `long
tunnelQueued()`, `void tunnelConsume(long n)` (credit WINDOW_UPDATE only as consumed), `void
tunnelEnd()` (END_STREAM), `void tunnelReset(int code)`. The server must advertise
`SETTINGS_ENABLE_CONNECT_PROTOCOL=1`, as native does.

## 3. From the sockets layer, for `WebSocket.readUpgrade(connId, timeoutMs)`

Takeover of an accepted `Socket.Connection` (`WebSocket.cpp:322-375`). Eco thread. A static call
`TakeOver takeOverForUpgrade(long connId, String detachReason)` whose result is exactly one of:

- `GONE` — unknown id, not open, closing, aborted or write side ended. (WebSocket fails
  `ECANCELED "socket closed"`.)
- `TAKEN` — already taken over. (`EBUSY "upgradeRequest EBUSY: the connection was taken over already"`.)
- `BUSY` — a face has a read, write or close in progress. (`EBUSY "upgradeRequest EBUSY: the
  connection has a read, write or close in progress"`.)
- `OK(WsTransport t, byte[] bufferedReadAhead)` — later operations on the faces fail as cancelled
  with reason `detachReason` ("upgraded to WebSocket").

## 4. From the sockets layer, for `WebSocket.dial` (eco thread or any thread)

`connect(String address, long port, long timeoutMs, TlsClient tlsOrNull, callback ok(WsTransport) |
fail(String code, String message))`

- Messages exactly as Socket's, e.g. `"connect ECONNREFUSED 127.0.0.1:1234"`.
- `TlsClient = (serverName, verification 0 system | 1 pem | 2 none, pem, List<String> alpn)`.
- A TLS-config builder that can fail with `(TlsError code, message)`, as `buildTlsClientConfig` does.
- After the handshake, `alpn()` gives the negotiated protocol.

Until these land, the WebSocket kernel uses its own java.nio + SSLSocket implementation of
`WsTransport` for dial and tests.

## As landed (frozen)

The interface files are in `jvm/kernel/src/eco/kernel/io/ws/`: `WsTransport`, `WsEndpoint`,
`H2Tunnel`, `H2StreamPort`, `H2PendingUpgrade`, `WsHandshakes`. Differences from the draft above:

1. `H2StreamPort` is an interface. The owner of the stream calls: `bind(H2Tunnel tunnel /* null =
   stream already gone */, byte[] buffered)`, `streamData(byte[])`, `streamEnd()`,
   `streamReset(int h2code /* 0 = normal close */)`, `streamWritable()`. Constant `CANCEL = 0x8`.
2. Threading: the HTTP server may call every `H2StreamPort` method from its own reactor thread; the
   WebSocket code re-serialises onto its own. The WebSocket code calls `H2PendingUpgrade` and
   `H2Tunnel` methods from its thread, so the HTTP server hops onto its reactor inside them:
   `describe` and `accept` may block briefly for that hop and return the result; `reject`'s `done`
   may run on any thread.
3. `WsHandshakes`: `static long addServerHandshake(WsTransport conn, byte[] leftover,
   EventLoop.Hold peerHold)`, `static long addServerH2Handshake(H2PendingUpgrade up, EventLoop.Hold
   peerHold)`, `static Object upgradeResult(long hsId, String method, String target, String
   version, List<String[]> headers, boolean isH2, WsEndpoint remote)`. Strings are Java strings.

`eco.kernel.eco.WebSocket` imports `eco.kernel.io.net.NetWsTransport.takeOverForUpgrade`,
`NetWsTransport.connect` and `TlsConfig.client` directly; package `eco.kernel.io.ws` does not
import `eco.kernel.io.net` (dials go through a connector interface that `WebSocket.java` fills in).
