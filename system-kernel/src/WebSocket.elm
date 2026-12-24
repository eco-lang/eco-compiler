effect module WebSocket where { subscription = MySub } exposing
    ( WebSocket, Whole, Streamed, Message(..), StreamedMessage(..)
    , readable, readableStreamed, writable, sendText, sendBinary
    , protocol, compression, Negotiated, localEndpoint, remoteEndpoint
    , onMessage, onClose, ping, close, awaitClose
    , CloseCode(..), CloseInfo, Heartbeat
    , ConnectOptions, ClientCompression, defaultConnectOptions, connect, connectStreamed
    , Upgrade, receiveUpgrade, upgradeTarget, upgradeHeaders, upgradeProtocols, upgradeOrigin
    , upgradeRemote, AcceptOptions, ServerCompression, defaultAcceptOptions
    , accept, acceptStreamed, reject
    , Error(..), errorToString, fromStreamFailure
    )

{-| A WebSocket is a full-duplex connection that carries messages rather than bytes
and is opened by an HTTP request, and this module opens WebSockets as a client and answers them
as a server.

A client [`connect`](#connect)s to a `ws://` or `wss://` URL. A server receives a client's
opening request as an [`Upgrade`](#Upgrade), either on a [`Socket.Connection`](Socket#Connection)
it accepted ([`receiveUpgrade`](#receiveUpgrade)) or from an HTTP server
([`Http.Server.upgradeRequest`](Http-Server#upgradeRequest)), and answers it with
[`accept`](#accept) or [`reject`](#reject). Either way an open connection is a
[`WebSocket`](#WebSocket).

    WebSocket.connect (WebSocket.defaultConnectOptions "wss://example.com/chat")
        |> Task.andThen
            (\ws ->
                Stream.write (WebSocket.Text "hello") (WebSocket.writable ws)
                    |> Task.mapError (\_ -> ...)
            )

Several modules define functions such as `close`, `accept` and `readable`, so import this module
qualified:

    import WebSocket

**Messages.** A message is text or binary data ([`Message`](#Message)). A connection is opened in
one of two _modes_, and its type says which. In the _whole_ mode ([`connect`](#connect),
[`accept`](#accept)) every message arrives in one piece, on [`readable`](#readable) or through
[`onMessage`](#onMessage), and a message larger than the `maxMessageSize` of its options fails
the connection. In the _streamed_ mode ([`connectStreamed`](#connectStreamed),
[`acceptStreamed`](#acceptStreamed)) every message arrives as a stream of its own
([`StreamedMessage`](#StreamedMessage)), whatever its size. A streamed message must be read to
its end (`Closed`) or cancelled, because the connection delivers nothing after it until then. In
both modes each value written to [`writable`](#writable) is one message, and
[`sendText`](#sendText) and [`sendBinary`](#sendBinary) send one message whose content is read
from a stream. While about 1 MiB of received messages, or 1024 of them, wait unread, the
connection stops reading from the network. An unread streamed message stops it too, once it has
arrived whole or about 1 MiB of its content waits.

**Ending.** A connection normally ends with a _closing handshake_: one end sends a Close frame,
which can carry a [`CloseCode`](#CloseCode) and a reason, the other answers with its own, and the
connection is then gone. This end can also _fail_ a connection, for example on a protocol error,
an invalid or oversized message, or a silent peer: it sends a Close frame with a code saying why,
unless it has sent one already, and closes the connection without waiting for an answer. And the
network connection can simply be lost. [`awaitClose`](#awaitClose) and [`onClose`](#onClose)
report how a connection ended, as a [`CloseInfo`](#CloseInfo).

The tasks of this module that can fail fail with this module's [`Error`](#Error), which holds
the failure of whichever layer failed: the connection underneath, TLS for `wss://`, or the
WebSocket itself. The streams of an open connection fail as the [`Stream`](Stream) module
describes instead: when the connection fails, a read of [`readable`](#readable) fails with
`Stream.Failed`, and [`fromStreamFailure`](#fromStreamFailure) reads that failure back as an
`Error`, such as [`ProtocolViolation`](#Error) when the peer broke the protocol.

**Liveness.** By default this end checks that the peer is still there: when nothing has arrived
for 30 seconds on a connection that is not closing, it sends a ping, and when still nothing at
all has arrived 30 seconds later it fails the connection ([`Heartbeat`](#Heartbeat)). Pings from
the peer are answered as they are read, until this end starts closing. While the connection has
stopped reading from the network, the check is suspended and the peer's pings are not answered.

**Compression.** The permessage-deflate extension compresses the content of messages. By default
a client offers it and a server accepts a valid offer, both without _context takeover_: a
compressed message does not refer back to earlier ones. With
`contextTakeover = True` in the compression options of both sides a message may refer back into
earlier messages, which compresses a run of similar messages better. A message written to
[`writable`](#writable) that is shorter than the compression options' `threshold` bytes is sent
uncompressed, while a non-empty message sent with [`sendText`](#sendText) or
[`sendBinary`](#sendBinary) is compressed whatever its size. [`compression`](#compression) tells
what the handshake agreed. Do not send secrets and data an attacker controls on one compressed
connection: the compressed sizes can reveal the secrets.

A connection keeps the program running while an [`onMessage`](#onMessage) subscription exists
and the connection is open, while an [`onClose`](#onClose) subscription waits for its
`CloseInfo`, while an [`awaitClose`](#awaitClose) waits, during a closing handshake this end
started, and while an operation on it, such as a read, a write or a [`ping`](#ping), is waiting.

**Client limits.** A client opens a new connection for every [`connect`](#connect), even to a
host it is already connecting to, although the WebSocket protocol asks a client to wait for one
opening handshake with a host to finish before it starts another. Redirects are not followed (a
redirect status fails the handshake), and no proxy is used.

On native Windows, WebSockets are not supported: [`connect`](#connect) looks up the host but then
fails with [`SocketError`](#Error) of kind [`Socket.NotSupported`](Socket#ErrorKind).


## Connections

@docs WebSocket, Whole, Streamed, Message, StreamedMessage
@docs readable, readableStreamed, writable, sendText, sendBinary
@docs protocol, compression, Negotiated, localEndpoint, remoteEndpoint


## Events and closing

@docs onMessage, onClose, ping, close, awaitClose
@docs CloseCode, CloseInfo, Heartbeat


## Clients

@docs ConnectOptions, ClientCompression, defaultConnectOptions, connect, connectStreamed


## Servers

@docs Upgrade, receiveUpgrade, upgradeTarget, upgradeHeaders, upgradeProtocols, upgradeOrigin
@docs upgradeRemote, AcceptOptions, ServerCompression, defaultAcceptOptions
@docs accept, acceptStreamed, reject


## Errors

@docs Error, errorToString, fromStreamFailure

-}

import Bytes exposing (Bytes)
import Bytes.Encode
import Dict exposing (Dict)
import Eco.Kernel.WebSocket
import Platform
import Process
import Socket
import Socket.Address as Address exposing (Endpoint)
import Socket.Internal
import Socket.Tls
import Stream
import Stream.Internal
import Task exposing (Task)
import WebSocket.Internal as Internal
import WebSocket.Internal.Handshake as Handshake



-- CONNECTIONS


{-| An open WebSocket connection, in the mode `mode`: [`Whole`](#Whole) or
[`Streamed`](#Streamed).

A value is made only by [`connect`](#connect), [`connectStreamed`](#connectStreamed),
[`accept`](#accept) and [`acceptStreamed`](#acceptStreamed), and its `mode` is the mode that
function opened the connection in, so a function that takes only one mode can rely on it. The
value stays usable after the connection has ended.

-}
type alias WebSocket mode =
    Internal.WebSocket mode


{-| The mode of a connection whose messages arrive whole, each as one [`Message`](#Message). It
has no values; it is only used as the `mode` of a [`WebSocket`](#WebSocket).
-}
type Whole
    = Whole Never


{-| The mode of a connection whose messages arrive as streams, each a
[`StreamedMessage`](#StreamedMessage). It has no values; it is only used as the `mode` of a
[`WebSocket`](#WebSocket).
-}
type Streamed
    = Streamed Never


{-| A message: `Text` carries text and `Binary` carries bytes. Both kinds can be sent and
received on one connection, in any order.

A received `Text` has been checked to be valid UTF-8: a text message that is not fails the
connection with `InvalidData`. On the native and JVM backends a lone surrogate in a sent `Text`
goes out as bytes that are not valid UTF-8; the JavaScript backend sends U+FFFD in its place.

-}
type Message
    = Text String
    | Binary Bytes


{-| A message received in the streamed mode, whose content can be read as a stream while the rest
of it is still arriving, decompressed when the message was compressed. Its chunks need not be
the pieces the peer sent.

`StreamedText` carries a stream of text whose chunks always end on a whole character; text that
is not valid UTF-8 fails the connection with `InvalidData`. `StreamedBinary` carries a stream of
bytes.

The next message is delivered only once this one's stream has been read to `Closed`, or
cancelled with `Stream.cancelReadable`, which drops the rest of the message. When the connection
ends or fails before the message is complete, the chunks already received can still be read, and
then the stream fails with `Stream.Failed`, which [`fromStreamFailure`](#fromStreamFailure) reads
as an [`Error`](#Error).

-}
type StreamedMessage
    = StreamedText (Stream.Readable String)
    | StreamedBinary (Stream.Readable Bytes)


{-| Returns the stream of the messages the peer sends, in order.

Once the peer's Close frame has arrived, reads fail with `Closed` after the messages received
before it. When the connection fails or is lost instead, reads fail with `Stream.Failed`, again
after the messages received before it. [`fromStreamFailure`](#fromStreamFailure) reads the
failure as an [`Error`](#Error), such as [`ProtocolViolation`](#Error) when the peer broke the
protocol, [`MessageTooLarge`](#Error) for a message over `maxMessageSize`,
[`HeartbeatTimedOut`](#Error) when the heartbeat found the peer silent, and [`SocketError`](#Error)
when the connection underneath failed or was closed. [`awaitClose`](#awaitClose) gives the close
code and reason.

While the connection has an [`onMessage`](#onMessage) subscription, messages go to the
subscription instead, and a read fails with `Locked`.

-}
readable : WebSocket Whole -> Stream.Readable Message
readable (Internal.WebSocket ws) =
    Stream.Internal.Readable ws.readable


{-| Returns the stream of the messages of a streamed connection, each a
[`StreamedMessage`](#StreamedMessage). It ends and fails as [`readable`](#readable) does.
-}
readableStreamed : WebSocket Streamed -> Stream.Readable StreamedMessage
readableStreamed (Internal.WebSocket ws) =
    Stream.Internal.Readable ws.readable


{-| Returns the stream that sends messages: each value written is one message, sent after the
messages written or streamed before it.

Closing it with `Stream.closeWritable` starts the closing handshake with `Normal` and no reason,
as [`close`](#close) does. Cancelling it with `Stream.cancelWritable` fails the connection with
`InternalError`. After that, writes fail with `Stream.Closed` or `Stream.Cancelled`, as on any
stream. When the connection is closing or has ended for another reason, such as
[`close`](#close), a write fails with `Stream.Failed`, which
[`fromStreamFailure`](#fromStreamFailure) usually reads as [`SocketError`](#Error) of kind
[`Socket.Cancelled`](Socket#ErrorKind).

-}
writable : WebSocket mode -> Stream.Writable Message
writable (Internal.WebSocket ws) =
    Stream.Internal.Writable ws.writable


{-| Sends one text message whose content is read from `source` as it arrives, so that a message
too large to hold in memory can be sent. The task succeeds once `source` has ended and the
message's last frame has been written.

The message takes its place among the outgoing messages when the task starts: messages written
to [`writable`](#writable), or sent with `sendText` or [`sendBinary`](#sendBinary), after that
go out after it, while pings and pongs are not held up. The content is sent in pieces as it is
read, compressed when the connection uses compression. An empty `source`
sends an empty message.

If `source` fails after part of the message has gone out, the message cannot be completed and
the connection fails with `InternalError`; if nothing of it has gone out yet, nothing is sent.
Either way the task fails with the [`Error`](#Error) that
[`fromStreamFailure`](#fromStreamFailure) reads from the failure of `source`, or, when it reads
none or `source` was cancelled from its writing side, with [`SocketError`](#Error) of kind
[`Socket.Cancelled`](Socket#ErrorKind). The task fails with `SocketError` of kind
[`Socket.Busy`](Socket#ErrorKind) when `source` is locked, and usually of kind `Socket.Cancelled`
when the connection is closing or has ended, or ends before the message is complete.

-}
sendText : Stream.Readable String -> WebSocket mode -> Task Error ()
sendText =
    sendStream 1


{-| Sends one binary message whose content is read from `source` as it arrives, exactly as
[`sendText`](#sendText) does for text.
-}
sendBinary : Stream.Readable Bytes -> WebSocket mode -> Task Error ()
sendBinary =
    sendStream 2


{-| Sends one message of kernel kind `kind` (1 text, 2 binary) whose content is piped from
`source` into a new outgoing message stream, as [`sendText`](#sendText) describes.
-}
sendStream : Int -> Stream.Readable a -> WebSocket mode -> Task Error ()
sendStream kind source (Internal.WebSocket ws) =
    kOpenOutgoing ws.id kind
        |> Task.mapError (Socket.Internal.toError >> fromSocketError)
        |> Task.andThen
            (\sink ->
                Stream.pipeTo (Stream.Internal.Writable sink) source
                    |> Task.onError
                        (\error ->
                            -- A pipe that never started (a locked source) leaves the outgoing
                            -- stream open: drop it, or it would hold up later messages.
                            Stream.cancelWritable "sendText: the stream failed" (Stream.Internal.Writable sink)
                                |> Task.onError (\_ -> Task.succeed ())
                                |> Task.andThen (\_ -> Task.fail (streamError error))
                        )
            )


{-| Returns the `Error` for a failed pipe: a `SocketError` of kind `Cancelled` (`ECANCELED`)
with the reason for `Cancelled`, and with `"socket closed"` for `Closed`; of kind `Busy`
(`EBUSY`) for `Locked`; and for `Failed`, the failure as `fromStreamFailure` reads it, or a
`SocketError` of kind `Cancelled` when it reads none.
-}
streamError : Stream.Error -> Error
streamError error =
    case error of
        Stream.Cancelled reason ->
            SocketError (Socket.Internal.error "ECANCELED" reason)

        Stream.Closed ->
            SocketError (Socket.Internal.error "ECANCELED" "socket closed")

        Stream.Locked ->
            SocketError (Socket.Internal.error "EBUSY" "the stream is locked")

        Stream.Failed failure ->
            fromStreamFailure failure
                |> Maybe.withDefault (SocketError (Socket.Internal.error "ECANCELED" (Stream.failureToString failure)))


{-| Returns the subprotocol the handshake agreed on (`Sec-WebSocket-Protocol`), or `Nothing`
when it agreed none.
-}
protocol : WebSocket mode -> Maybe String
protocol (Internal.WebSocket ws) =
    ws.protocol


{-| Why a WebSocket task failed, or why a connection's message streams failed.

A WebSocket runs on layers: a connection, TLS for a `wss://` URL, and the WebSocket protocol
itself. Each layer's own failure appears here once, at the same depth, whichever URL scheme was
used:

| Failure | `ws://` | `wss://` |
|---|---|---|
| The connection: refused, reset, timed out, host not found | `SocketError` | `SocketError` |
| TLS: certificate rejected, handshake failed | (cannot happen) | `TlsError` |
| The opening handshake | `HandshakeRefused`, `HandshakeFailed` | the same two |

So a refused connection is `SocketError` with kind
[`Socket.ConnectionRefused`](Socket#ErrorKind) for both schemes, and one pattern handles it.

  - `SocketError`: the connection underneath failed, or a task was refused at the socket level,
    for example with kind [`Socket.InvalidInput`](Socket#ErrorKind) for an invalid argument,
    [`Socket.Busy`](Socket#ErrorKind) for a locked stream or [`Socket.Cancelled`](Socket#ErrorKind)
    for a connection that is closing or has ended.
  - `TlsError`: the TLS of a `wss://` connection failed, for example
    [`Socket.Tls.CertificateRejected`](Socket-Tls#Problem). A peer that goes away during the TLS
    handshake is a `SocketError`, since only failures made by TLS itself are a `TlsError`.
    [`Socket.Tls.CertificateUnusable`](Socket-Tls#Problem) means that no certificate was read from
    the `TrustedCertificates` of the connection's `verification`.
  - `HandshakeRefused status`: the server answered the opening request with an HTTP `status`
    other than 101, or other than 2xx over HTTP/2, for example `HandshakeRefused 403`.
  - `HandshakeFailed`: the HTTP exchange of the opening handshake failed in another way. A client
    gets it, for example, when the server's answer has missing or wrong handshake headers or a
    subprotocol or extension that was not offered, is not HTTP, or never comes because the server
    closes the connection. A server gets it from [`receiveUpgrade`](#receiveUpgrade) and
    [`accept`](#accept), for example when the client's request is not HTTP or not a valid opening
    request, or the client closes the connection before sending one.
  - `HeartbeatTimedOut`: the [`Heartbeat`](#Heartbeat) found the peer silent and failed the
    connection.
  - `MessageTooLarge`: the peer sent a message larger than the `maxMessageSize` of the
    connection's options, and the connection was failed with the close code `MessageTooBig`.
  - `ProtocolViolation details`: this end failed the connection for a reason other than those
    two, which `details` describes. Usually the peer broke the WebSocket protocol, for example
    with an invalid frame or a text message that is not valid UTF-8. A connection this end failed
    with the close code `InternalError`, as cancelling its [`writable`](#writable) does, gives
    this case too.

`HandshakeRefused` and `HandshakeFailed` come from the tasks that open a connection. When an open
connection fails, its message streams fail with `Stream.Failed`, which
[`fromStreamFailure`](#fromStreamFailure) reads as one of the other cases. One type covers both,
so a program can handle them in one place, at the cost that a `case` on it has branches that
cannot be reached.

-}
type Error
    = SocketError Socket.Error
    | TlsError Socket.Tls.Problem
    | HandshakeRefused Int
    | HandshakeFailed
    | HeartbeatTimedOut
    | MessageTooLarge
    | ProtocolViolation String


{-| Returns a description of the error for people to read. A `SocketError` or a `TlsError` is
described as [`Socket.errorToString`](Socket#errorToString) and
[`Socket.Tls.errorToString`](Socket-Tls#errorToString) describe it, and the others by what
happened, such as `"handshake refused with status 403"`.
-}
errorToString : Error -> String
errorToString error =
    case error of
        SocketError e ->
            Socket.errorToString e

        TlsError problem ->
            Socket.Tls.errorToString (Socket.Tls.TlsError problem)

        HandshakeRefused status ->
            "handshake refused with status " ++ String.fromInt status

        HandshakeFailed ->
            "the opening handshake failed"

        HeartbeatTimedOut ->
            "the heartbeat timed out: the peer stopped answering"

        MessageTooLarge ->
            "the peer sent a message larger than maxMessageSize"

        ProtocolViolation details ->
            "the peer broke the WebSocket protocol: " ++ details


{-| Reads a failure of a WebSocket's streams, such as [`readable`](#readable),
[`writable`](#writable) or a [`StreamedMessage`](#StreamedMessage), as an [`Error`](#Error).

Returns `Nothing` for a failure that came from neither a WebSocket, a socket connection nor TLS,
such as that of a file's stream. A failure of the streams of a plain
[`Socket.Connection`](Socket#Connection) is read too, as a `SocketError` or a `TlsError`.

    case streamError of
        Stream.Failed failure ->
            case WebSocket.fromStreamFailure failure of
                Just WebSocket.HeartbeatTimedOut ->
                    ...

                _ ->
                    ...

        _ ->
            ...

For a failed read of a WebSocket's stream, `HeartbeatTimedOut`, `MessageTooLarge` or
`ProtocolViolation` means that this end failed the connection, and `TlsError` that the TLS of a
`wss://` connection failed after the handshake. A failed write does not tell why this end failed the
connection.

-}
fromStreamFailure : Stream.Failure -> Maybe Error
fromStreamFailure ((Stream.Internal.Failure f) as failure) =
    case f.origin of
        "websocket" ->
            Just
                (case f.code of
                    "ECO_WS_HEARTBEAT" ->
                        HeartbeatTimedOut

                    "ERR_WS_MESSAGE_TOO_BIG" ->
                        MessageTooLarge

                    _ ->
                        ProtocolViolation (afterCode f.message)
                )

        "socket" ->
            Just (SocketError (Socket.Internal.error f.code f.message))

        "tls" ->
            Socket.Tls.fromStreamFailure failure
                |> Maybe.map fromTlsError

        _ ->
            Nothing


{-| Returns the text of `message` after its first `": "`, which ends the `ERR_WS_` code that a
WebSocket failure's message starts with, or all of it when it has none.
-}
afterCode : String -> String
afterCode message =
    case String.indices ": " message of
        i :: _ ->
            String.dropLeft (i + 2) message

        [] ->
            message


{-| Converts a `Socket.Tls.Error` case for case: a `wss://` connection's TLS failure.
-}
fromTlsError : Socket.Tls.Error -> Error
fromTlsError error =
    case error of
        Socket.Tls.SocketError e ->
            SocketError e

        Socket.Tls.TlsError problem ->
            TlsError problem


{-| Sorts a failure this module's tasks met, as the kernels and the code here report it, into an
`Error`. An `ERR_WS_HANDSHAKE` is `HandshakeRefused` with the status when its message carries one
(`Internal.handshakeErrorPrefix`), and `HandshakeFailed` otherwise. A TLS code is a `TlsError`, as
`Socket.Tls` sorts it, and any other code a `SocketError`.
-}
fromSocketError : Socket.Error -> Error
fromSocketError ((Socket.Internal.Error e) as error) =
    if e.code == "ERR_WS_HANDSHAKE" then
        if String.startsWith Internal.handshakeErrorPrefix e.message then
            e.message
                |> String.dropLeft (String.length Internal.handshakeErrorPrefix)
                |> String.split ":"
                |> List.head
                |> Maybe.andThen String.toInt
                |> Maybe.map HandshakeRefused
                |> Maybe.withDefault HandshakeFailed

        else
            HandshakeFailed

    else
        case Socket.Tls.fromStreamFailure (Stream.Internal.failure "tls" e.code e.message) of
            Just (Socket.Tls.TlsError problem) ->
                TlsError problem

            _ ->
                SocketError error


{-| Returns the permessage-deflate settings the handshake agreed on, or `Nothing` when it agreed
none.

A `Just` does not mean that every message is compressed: a message written to
[`writable`](#writable) that is shorter than the `threshold` is still sent uncompressed, and what
the peer compresses is up to the peer.

-}
compression : WebSocket mode -> Maybe Negotiated
compression (Internal.WebSocket ws) =
    ws.compression


{-| The permessage-deflate settings the two ends of a connection have agreed on.

`serverNoContextTakeover` and `clientNoContextTakeover` are `True` when that end, the server or
the client, compresses its messages independently of one another. `serverMaxWindowBits` and
`clientMaxWindowBits` limit, in window bits (as [`ClientCompression`](#ClientCompression) explains
them), how far back what that end sends may refer. The window its compressor is set to can
differ. In the settings [`compression`](#compression) returns, both are from 8 to 15.

-}
type alias Negotiated =
    { serverNoContextTakeover : Bool
    , clientNoContextTakeover : Bool
    , serverMaxWindowBits : Int
    , clientMaxWindowBits : Int
    }


{-| Returns this end of the connection.
-}
localEndpoint : WebSocket mode -> Endpoint
localEndpoint (Internal.WebSocket ws) =
    ws.local


{-| Returns the peer's end of the connection.
-}
remoteEndpoint : WebSocket mode -> Endpoint
remoteEndpoint (Internal.WebSocket ws) =
    ws.remote



-- EVENTS AND CLOSING


{-| Creates a subscription to the messages of a connection.

While a connection has `onMessage` subscriptions, each message goes to all of them, in order,
and reads of [`readable`](#readable) fail with `Locked`. Messages that arrive while it has none
wait on the readable. A subscription does not start while a `Stream.read` of the readable is
waiting.

While the connection is open, an `onMessage` subscription keeps the program running.

-}
onMessage : WebSocket Whole -> (Message -> msg) -> Sub msg
onMessage (Internal.WebSocket ws) toMsg =
    subscription (OnMessage ws.id (\arg -> toMsg (fromWire arg)))


{-| Creates a subscription to the end of a connection. Its [`CloseInfo`](#CloseInfo) is
delivered once, to every `onClose` subscription the connection has at that moment. A
subscription made after it was delivered receives nothing. If no `onClose` subscription names
the connection when it ends, the `CloseInfo` is kept and delivered once, to the `onClose`
subscriptions of the first later update that has any. On the native and JVM backends it can be
lost once 4096 other connections have ended after it, as for [`awaitClose`](#awaitClose).

Until its `CloseInfo` has been delivered, an `onClose` subscription keeps the program running.

-}
onClose : WebSocket mode -> (CloseInfo -> msg) -> Sub msg
onClose (Internal.WebSocket ws) toMsg =
    subscription (OnClose ws.id (\arg -> toMsg (toCloseInfo arg)))


{-| Sends a ping and waits for its pong, giving the round trip time in milliseconds.

Fails with [`SocketError`](#Error) of kind [`Socket.Cancelled`](Socket#ErrorKind) when the
connection is closing or has ended, or ends before the pong arrives, and of kind
[`Socket.TimedOut`](Socket#ErrorKind) when no pong arrives within the heartbeat's `timeout` (30
seconds when `heartbeat` is `Nothing` or its `timeout` is 0 or less). While the connection has
stopped reading because messages wait unread, that wait is suspended, and it starts again when
reading resumes. The pong for one `ping` also answers each earlier `ping` still waiting.

-}
ping : WebSocket mode -> Task Error Int
ping (Internal.WebSocket ws) =
    kPing ws.id
        |> Task.mapError (Socket.Internal.toError >> fromSocketError)


{-| Starts the closing handshake with `code` and `reason`: the messages already written or being
streamed are sent first, then a Close frame. The reason is cut to its longest start that is at
most 123 bytes of UTF-8. The task succeeds once the Close frame has been written, or when the
connection ends before that. The connection normally ends when the peer's Close frame has been
read. If the peer has not answered 30 seconds after this end started closing, the connection
ends all the same, which is reported as `Abnormal`.

Once this end has started closing, newly arriving messages are dropped, while those already
received can still be read. A streamed message that is still arriving fails with `Stream.Failed`,
and so do writes to [`writable`](#writable).

Fails with [`SocketError`](#Error) of kind [`Socket.InvalidInput`](Socket#ErrorKind) for a code
that cannot be sent: only 1000 to 1003, 1007 to 1014 and 3000 to 4999 can, so `NoStatus`,
`Abnormal`, and `Other` with a code outside those ranges cannot. Closing a connection that is
closing or has ended, with a code that can be sent, succeeds and sends nothing more.

-}
close : CloseCode -> String -> WebSocket mode -> Task Error ()
close code reason (Internal.WebSocket ws) =
    let
        n =
            closeCodeToInt code
    in
    if isSendable n then
        kClose ws.id n (truncateUtf8 123 reason)
            |> Task.mapError never

    else
        Task.fail
            (SocketError
                (Socket.Internal.error "EINVAL"
                    ("close: the close code " ++ String.fromInt n ++ " cannot be sent")
                )
            )


{-| Waits until the connection has ended and returns how it ended. Once it has ended, it returns
at once. On the native and JVM backends, once 4096 other connections have ended after it, a
connection may be reported as `Abnormal`, with an empty reason and `clean` `False`, whatever its
real end.

A waiting `awaitClose` keeps the program running.

-}
awaitClose : WebSocket mode -> Task x CloseInfo
awaitClose (Internal.WebSocket ws) =
    kClosed ws.id
        |> Task.map toCloseInfo
        |> Task.mapError never


{-| Why a connection is closing or has ended, as the code of a Close frame says it.

`Normal`, `GoingAway`, `ProtocolError` and `UnsupportedData` are the codes 1000 to 1003, and
`InvalidData`, `PolicyViolation`, `MessageTooBig`, `MandatoryExtension` and `InternalError` the
codes 1007 to 1011.

`NoStatus` (1005) and `Abnormal` (1006) are never sent; they describe how a connection ended.
`NoStatus` is reported when the peer's Close frame carried no code. `Abnormal` is reported when,
for example, the network connection was lost, the peer did not answer a Close frame in time, or
the heartbeat found the peer silent.

`Other` carries any other code, such as an application's own code from 4000 to 4999. A received
code that has a constructor of its own is always given that constructor, never `Other`.

-}
type CloseCode
    = Normal
    | GoingAway
    | ProtocolError
    | UnsupportedData
    | NoStatus
    | Abnormal
    | InvalidData
    | PolicyViolation
    | MessageTooBig
    | MandatoryExtension
    | InternalError
    | Other Int


{-| How a connection ended.

When the closing handshake completed, `code` and `reason` are the ones the peer's Close frame
carried and `clean` is `True`, whichever end started closing. When this end failed the connection
before a valid Close frame arrived, they are the code and reason of the failure, the reason cut
to at most 123 bytes of UTF-8, and `clean` is `False`; a heartbeat that found the peer silent is
the exception, reported as `Abnormal` with an empty reason. When the connection was lost before a
Close frame arrived, or the peer did not answer a Close frame in time, `code` is `Abnormal`,
`reason` is empty and `clean` is `False`.

-}
type alias CloseInfo =
    { code : CloseCode
    , reason : String
    , clean : Bool
    }


{-| The liveness check of a connection, both times in milliseconds.

When nothing has arrived from the peer for `interval`, and the connection is not closing, a ping
is sent. If nothing at all arrives within a further `timeout`, the connection is failed: a Close
frame with `GoingAway` is sent, unless one has been sent already, the connection is closed, its
end is reported as `Abnormal`, and reads fail with `Stream.Failed`, which
[`fromStreamFailure`](#fromStreamFailure) reads as
[`HeartbeatTimedOut`](#Error). Anything received counts, not only the pong. While the connection
has stopped reading because messages wait unread, the check is suspended.

An `interval` of 0 or less turns the check off, as `heartbeat = Nothing` does, while a `timeout`
of 0 or less means 30 seconds. Both are plain `Int`s, so the compiler accepts any value.

-}
type alias Heartbeat =
    { interval : Int
    , timeout : Int
    }


{-| Returns the number a close code stands for.
-}
closeCodeToInt : CloseCode -> Int
closeCodeToInt code =
    case code of
        Normal ->
            1000

        GoingAway ->
            1001

        ProtocolError ->
            1002

        UnsupportedData ->
            1003

        NoStatus ->
            1005

        Abnormal ->
            1006

        InvalidData ->
            1007

        PolicyViolation ->
            1008

        MessageTooBig ->
            1009

        MandatoryExtension ->
            1010

        InternalError ->
            1011

        Other n ->
            n


{-| Returns the close code for a number: its own constructor where there is one, and `Other n`
otherwise.
-}
intToCloseCode : Int -> CloseCode
intToCloseCode n =
    case n of
        1000 ->
            Normal

        1001 ->
            GoingAway

        1002 ->
            ProtocolError

        1003 ->
            UnsupportedData

        1005 ->
            NoStatus

        1006 ->
            Abnormal

        1007 ->
            InvalidData

        1008 ->
            PolicyViolation

        1009 ->
            MessageTooBig

        1010 ->
            MandatoryExtension

        1011 ->
            InternalError

        _ ->
            Other n


{-| Tells whether a close code may be sent in a Close frame: 1000 to 1003, 1007 to 1014, or 3000
to 4999.
-}
isSendable : Int -> Bool
isSendable n =
    (n >= 1000 && n <= 1003) || (n >= 1007 && n <= 1014) || (n >= 3000 && n <= 4999)


{-| Returns the longest start of `text` whose UTF-8 encoding has at most `limit` bytes, never
cutting inside a character.
-}
truncateUtf8 : Int -> String -> String
truncateUtf8 limit text =
    let
        step c ( size, acc ) =
            let
                code =
                    Char.toCode c

                width =
                    if code < 0x80 then
                        1

                    else if code < 0x0800 then
                        2

                    else if code < 0x00010000 then
                        3

                    else
                        4
            in
            if size + width > limit then
                ( limit + 1, acc )

            else
                ( size + width, c :: acc )
    in
    String.foldl step ( 0, [] ) text
        |> Tuple.second
        |> List.reverse
        |> String.fromList


{-| Builds a `CloseInfo` from the kernel's `( code, reason, clean )` tuple.
-}
toCloseInfo : ( Int, String, Bool ) -> CloseInfo
toCloseInfo ( code, reason, clean ) =
    { code = intToCloseCode code, reason = reason, clean = clean }



-- CLIENTS


{-| How a client connects.

  - `url`: `ws://host[:port]/path?query`, or `wss://...` for a connection over TLS. An IPv6
    address is written in brackets, and a zone in it may be written `%25`, as in
    `ws://[fe80::1%25eth0]/`. A fragment (`#`) or user information makes the URL invalid.
  - `headers`: extra request headers, such as `Authorization`. A name must be an HTTP token and
    a value may not hold a carriage return, line feed or NUL. `Host`, `Upgrade`, `Connection`,
    `Sec-WebSocket-Key`, `Sec-WebSocket-Version`, `Sec-WebSocket-Accept`,
    `Sec-WebSocket-Protocol`, `Sec-WebSocket-Extensions`, `Content-Length` and
    `Transfer-Encoding` are refused, in any case.
  - `protocols`: the subprotocols to offer, in order; each must be an HTTP token and be listed
    once. [`protocol`](#protocol) tells which one the server chose.
  - `verification`: which server certificates a `wss` connection accepts.
  - `timeout`: the time allowed, in milliseconds, for connecting, TLS and the HTTP exchange
    together; the name lookup before them is not limited. `Nothing`, or a value of 0 or less,
    is no limit.
  - `maxMessageSize`: the largest message accepted, in bytes after decompression; a larger one
    fails the connection with `MessageTooBig`. A value of 0 or less accepts only empty
    messages. It does not apply to a streamed connection.
  - `heartbeat`: the [`Heartbeat`](#Heartbeat), or `Nothing` for none.
  - `compression`: the permessage-deflate offer, or `Nothing` to offer none.
  - `http2`: for a `wss` URL, try a WebSocket over HTTP/2 first; a `ws` URL always uses
    HTTP/1.1. The TLS handshake then offers `h2`. When the server chooses it and its
    settings allow WebSockets (`SETTINGS_ENABLE_CONNECT_PROTOCOL`), the WebSocket runs on one
    stream of a new HTTP/2 connection. A server that chooses HTTP/1.1 gets the HTTP/1.1
    handshake on the same connection, and an HTTP/2 server whose settings do not allow
    WebSockets is left and dialed again over HTTP/1.1, within the same `timeout`.

-}
type alias ConnectOptions =
    { url : String
    , headers : List ( String, String )
    , protocols : List String
    , verification : Socket.Tls.Verification
    , timeout : Maybe Int
    , maxMessageSize : Int
    , heartbeat : Maybe Heartbeat
    , compression : Maybe ClientCompression
    , http2 : Bool
    }


{-| What a client offers for permessage-deflate.

_Window bits_ give a window, the distance back that compressed data may refer, as a power of two:
from 8 (256 bytes) to 15 (32 KiB). A value outside 8 to 15 is clamped into that range.

  - `clientMaxWindowBits`: `Just (Just n)` sends `n` as the limit of the client's own window.
    `Just Nothing` sends the parameter without a value, which lets the server choose a limit
    for the client's window. `Nothing` leaves the parameter out, and a server that answers with
    a limit for the client's window then fails the handshake.
  - `serverMaxWindowBits`: `Just n` asks the server to keep to a window of at most `n` window
    bits; a server that answers with more fails the handshake.
  - `contextTakeover`: `False` offers `client_no_context_takeover` and
    `server_no_context_takeover`, and the client then compresses its messages independently of
    one another. `True` offers neither, and the server may still answer with them.
  - `threshold`: a message written to [`writable`](#writable) that is shorter than this many
    bytes is sent uncompressed.

-}
type alias ClientCompression =
    { clientMaxWindowBits : Maybe (Maybe Int)
    , serverMaxWindowBits : Maybe Int
    , contextTakeover : Bool
    , threshold : Int
    }


{-| Returns the options for connecting to `url`: no extra headers or subprotocols,
`Socket.Tls.SystemCertificates`, a 30 second timeout, messages up to 16 MiB, the default
heartbeat (a ping after 30 seconds without anything received, then 30 seconds for anything to
arrive), permessage-deflate offered without context takeover, with `client_max_window_bits`
sent without a value and a threshold of 64 bytes, and `http2 = False`.
-}
defaultConnectOptions : String -> ConnectOptions
defaultConnectOptions url =
    { url = url
    , headers = []
    , protocols = []
    , verification = Socket.Tls.SystemCertificates
    , timeout = Just 30000
    , maxMessageSize = 16 * 1024 * 1024
    , heartbeat = Just defaultHeartbeat
    , compression =
        Just
            { clientMaxWindowBits = Just Nothing
            , serverMaxWindowBits = Nothing
            , contextTakeover = False
            , threshold = 64
            }
    , http2 = False
    }


{-| The heartbeat of both default option sets: a ping after 30 seconds without anything
received, then a further 30 seconds for anything to arrive.
-}
defaultHeartbeat : Heartbeat
defaultHeartbeat =
    { interval = 30000, timeout = 30000 }


{-| Opens a connection in the whole mode to `options.url`.

A host name is looked up first; an address written in the URL is used as it is. The addresses
are tried in order until a connection is made, and the opening handshake follows. When no
connection can be made, the error of the last address tried is reported.

Fails with:

  - [`SocketError`](#Error) of kind [`Socket.InvalidInput`](Socket#ErrorKind) for an invalid
    URL, header or subprotocol;
  - `SocketError` with the errors of [`Socket.lookup`](Socket#lookup), such as
    [`Socket.HostNotFound`](Socket#ErrorKind), and of the connection, such as
    [`Socket.ConnectionRefused`](Socket#ErrorKind);
  - [`TlsError`](#Error) when the TLS of a `wss://` connection fails, for example
    [`Socket.Tls.CertificateRejected`](Socket-Tls#Problem) when the server's certificate is
    rejected;
  - `SocketError` of kind [`Socket.TimedOut`](Socket#ErrorKind) when the `timeout` runs out;
  - [`HandshakeRefused status`](#Error) when the server answers with an HTTP status other than
    101 (over HTTP/2, other than 2xx), and [`HandshakeFailed`](#Error) when the HTTP exchange of
    the opening handshake fails in another way.

-}
connect : ConnectOptions -> Task Error (WebSocket Whole)
connect options =
    connectWith 1 fromWire options
        |> Task.mapError fromSocketError


{-| Opens a connection in the streamed mode; everything else is as for [`connect`](#connect).
-}
connectStreamed : ConnectOptions -> Task Error (WebSocket Streamed)
connectStreamed options =
    connectWith 2 fromWireStreamed options
        |> Task.mapError fromSocketError


{-| Opens a client connection in kernel mode `mode` (1 whole, 2 streamed), where `decode` turns a
received message's kernel tuple into a value of the readable: checks the URL and builds the
request headers, both failing with `EINVAL`, then looks up the host and dials.
-}
connectWith : Int -> (( Int, String, Bytes ) -> a) -> ConnectOptions -> Task Socket.Error (WebSocket mode)
connectWith mode decode options =
    case Handshake.parseUrl options.url of
        Err text ->
            Task.fail (einval text)

        Ok url ->
            kHandshakeKey
                |> Task.mapError never
                |> Task.andThen
                    (\( key, expectedAccept ) ->
                        case
                            Handshake.requestHeaders
                                { host = Handshake.hostHeader url
                                , key = key
                                , protocols = options.protocols
                                , extensions = Maybe.map Handshake.clientOffer (offeredCompression options)
                                , headers = options.headers
                                }
                        of
                            Err text ->
                                Task.fail (einval text)

                            Ok headers ->
                                addressesOf url.host
                                    |> Task.andThen (dial mode decode options url expectedAccept headers)
                    )


{-| Returns the permessage-deflate offer a client makes: its `compression` option, unchanged.
-}
offeredCompression : ConnectOptions -> Maybe ClientCompression
offeredCompression options =
    options.compression


{-| Returns the addresses to dial for a URL's host, as text: the address itself for an address,
or what `Socket.lookup` finds for a name.
-}
addressesOf : Handshake.Host -> Task Socket.Error (List String)
addressesOf host =
    case host of
        Handshake.Literal address ->
            Task.succeed [ Address.toString address ]

        Handshake.Name name ->
            Socket.lookup name
                |> Task.map (List.map Address.toString)


{-| Dials `addresses` in order with the request `headers`, checks the server's answer against
`expectedAccept`, the offered subprotocols and the compression offer, and opens the WebSocket.
When the check or the opening fails, the handshake is abandoned, which closes its connection.
-}
dial :
    Int
    -> (( Int, String, Bytes ) -> a)
    -> ConnectOptions
    -> Handshake.Url
    -> String
    -> List ( String, String )
    -> List String
    -> Task Socket.Error (WebSocket mode)
dial mode decode options url expectedAccept headers addresses =
    let
        verification =
            case options.verification of
                Socket.Tls.SystemCertificates ->
                    ( 0, "" )

                Socket.Tls.TrustedCertificates pem ->
                    ( 1, pem )

                Socket.Tls.NoVerification ->
                    ( 2, "" )
    in
    kDial
        ( addresses, url.port_, Socket.Internal.connectTimeoutMs options.timeout )
        ( ( url.secure, Handshake.serverName url ), verification, ( options.http2 && url.secure, False ) )
        ( url.target, headers )
        |> Task.mapError Socket.Internal.toError
        |> Task.andThen
            (\( hsId, ( status, isH2 ), responseHeaders ) ->
                let
                    -- `isH2` says which HTTP the kernel used: HTTP/2 answers 2xx, HTTP/1.1 101.
                    checked =
                        Handshake.checkResponse
                            { expectedAccept = expectedAccept, protocols = options.protocols, isH2 = isH2 }
                            status
                            (flatten responseHeaders)
                            |> Result.mapError (\( st, text ) -> Internal.handshakeError st text)
                            |> Result.andThen
                                (\r ->
                                    Handshake.negotiateClient (offeredCompression options) r.extensions
                                        |> Result.map (\negotiated -> ( r.protocol, negotiated ))
                                        |> Result.mapError (Internal.handshakeError Nothing)
                                )
                in
                case checked of
                    Err error ->
                        -- The kernel still holds the connection: release it.
                        kAbandon hsId
                            |> Task.mapError never
                            |> Task.andThen (\_ -> Task.fail error)

                    Ok ( chosen, negotiated ) ->
                        kOpen hsId
                            ( 0, [] )
                            (openParams 0
                                mode
                                options.maxMessageSize
                                options.heartbeat
                                negotiated
                                (options.compression |> Maybe.map .threshold |> Maybe.withDefault 0)
                            )
                            decode
                            toWire
                            |> Task.map (Internal.toWebSocket chosen negotiated)
                            |> Task.mapError Socket.Internal.toError
                            |> Task.onError
                                (\error ->
                                    kAbandon hsId
                                        |> Task.mapError never
                                        |> Task.andThen (\_ -> Task.fail error)
                                )
            )


{-| Builds the parameters `kOpen` takes, for role `role` (0 client, 1 server) and kernel mode
`mode` (1 whole, 2 streamed): `( ( role, mode, maxMessageSize ), ( interval, timeout,
closeTimeout ), ( threshold, ( ourNoContextTakeover, ourBits ), ( peerNoContextTakeover,
peerBits ) ) )`, where "our" is this end's compressor and "peer" the peer's.

No heartbeat is sent as an interval and timeout of 0, and the close timeout is always 30
seconds. With negotiated settings, a negative `threshold` is sent as 0. Without them the
threshold is -1, which tells the kernel that messages are not compressed, and the two pairs
after it do not matter.

-}
openParams : Int -> Int -> Int -> Maybe Heartbeat -> Maybe Negotiated -> Int -> ( ( Int, Int, Int ), ( Int, Int, Int ), ( Int, ( Bool, Int ), ( Bool, Int ) ) )
openParams role mode maxMessageSize heartbeat negotiated threshold =
    let
        ( interval, timeout ) =
            case heartbeat of
                Just hb ->
                    ( hb.interval, hb.timeout )

                Nothing ->
                    ( 0, 0 )

        deflate =
            case negotiated of
                Just n ->
                    if role == 0 then
                        ( max 0 threshold, ( n.clientNoContextTakeover, n.clientMaxWindowBits ), ( n.serverNoContextTakeover, n.serverMaxWindowBits ) )

                    else
                        ( max 0 threshold, ( n.serverNoContextTakeover, n.serverMaxWindowBits ), ( n.clientNoContextTakeover, n.clientMaxWindowBits ) )

                Nothing ->
                    ( -1, ( False, 15 ), ( False, 15 ) )
    in
    ( ( role, mode, maxMessageSize ), ( interval, timeout, 30000 ), deflate )


{-| Flattens the kernel's response headers into one `( name, value )` pair per value, with the
name lower-cased, keeping their order.
-}
flatten : List ( String, List String ) -> List ( String, String )
flatten headers =
    List.concatMap (\( name, values ) -> List.map (\v -> ( String.toLower name, v )) values) headers


{-| Builds an `EINVAL` error whose message is `text`.
-}
einval : String -> Socket.Error
einval text =
    Socket.Internal.error "EINVAL" text



-- SERVERS


{-| A client's opening request that a server has received.

One is obtained from [`receiveUpgrade`](#receiveUpgrade) or `Http.Server.upgradeRequest`, read
with the `upgrade` functions below, and answered with [`accept`](#accept),
[`acceptStreamed`](#acceptStreamed) or [`reject`](#reject).

-}
type alias Upgrade =
    Internal.Upgrade


{-| Reads a client's opening request from `connection`, a connection a server accepted, such as
one from a `Socket.Tcp.listen` or `Socket.Tls.listen` listener.

The connection is taken over: from then on its streams fail with `Stream.Failed`, which
[`Socket.fromStreamFailure`](Socket#fromStreamFailure) reads as kind
[`Socket.ConnectionTakenOver`](Socket#ErrorKind), and bytes the client sent right behind its
request are kept for the WebSocket. The request is only read as HTTP here; whether it is a valid
opening request is checked by [`accept`](#accept).

Fails with [`SocketError`](#Error) of kind [`Socket.Busy`](Socket#ErrorKind) while a read or
write is waiting on the connection's streams or when the connection has already been taken over,
and of kind [`Socket.Cancelled`](Socket#ErrorKind) when the connection, or its writable, has been
closed; these leave the connection as it is. Otherwise it fails with `SocketError` of kind
[`Socket.TimedOut`](Socket#ErrorKind) when the request has not arrived within 30 seconds; with
[`HandshakeFailed`](#Error) when what the client sends is not an HTTP request or has a head over
64 KiB (both answered with 400), or the client closes the connection before sending a request;
and with `SocketError` or [`TlsError`](#Error) when reading fails. After any of these
the connection is closed.

-}
receiveUpgrade : Socket.Connection -> Task Error Upgrade
receiveUpgrade (Socket.Internal.Connection c) =
    kReadUpgrade c.id 30000
        |> Task.map (Internal.toUpgrade kAcceptFor)
        |> Task.mapError (Socket.Internal.toError >> fromSocketError)


{-| Returns the request target as the client sent it, normally the path and the query, for example
`"/chat?room=1"`.
-}
upgradeTarget : Upgrade -> String
upgradeTarget (Internal.Upgrade up) =
    up.target


{-| Returns the request headers in the order they were received, with lower-case names. A repeated
header can have several entries.
-}
upgradeHeaders : Upgrade -> List ( String, String )
upgradeHeaders (Internal.Upgrade up) =
    up.headers


{-| Returns the subprotocols the client offers, in the order it lists them: the comma-separated
elements of every `Sec-WebSocket-Protocol` header, trimmed, with empty ones dropped.
-}
upgradeProtocols : Upgrade -> List String
upgradeProtocols (Internal.Upgrade up) =
    Handshake.headerValues "sec-websocket-protocol" up.headers
        |> List.concatMap (String.split ",")
        |> List.map String.trim
        |> List.filter ((/=) "")


{-| Returns the value of the first `Origin` header, or `Nothing` when the request has none.
-}
upgradeOrigin : Upgrade -> Maybe String
upgradeOrigin (Internal.Upgrade up) =
    List.head (Handshake.headerValues "origin" up.headers)


{-| Returns the client's end of the connection.
-}
upgradeRemote : Upgrade -> Endpoint
upgradeRemote (Internal.Upgrade up) =
    up.remote


{-| How a server accepts an opening request.

  - `protocol`: the subprotocol to use, which must be one the client offers
    ([`upgradeProtocols`](#upgradeProtocols)), or `Nothing` for none.
  - `headers`: extra response headers, refused by the same rules as the `headers` of
    [`ConnectOptions`](#ConnectOptions).
  - `maxMessageSize`, `heartbeat`: as in [`ConnectOptions`](#ConnectOptions).
  - `compression`: the server's permessage-deflate policy, or `Nothing` to decline every offer.

-}
type alias AcceptOptions =
    { protocol : Maybe String
    , headers : List ( String, String )
    , maxMessageSize : Int
    , heartbeat : Maybe Heartbeat
    , compression : Maybe ServerCompression
    }


{-| What a server agrees to for permessage-deflate. The first of the client's offers that is
valid is accepted under it.

  - `maxWindowBits`: the largest window the server agrees to for what it sends, in window bits (as
    [`ClientCompression`](#ClientCompression) explains them, clamped to 8 to 15). The client's
    limit is used instead when it is smaller.
  - `contextTakeover`: `False` answers with `server_no_context_takeover` and
    `client_no_context_takeover`, so that both ends compress their messages independently of one
    another. `True` keeps context takeover for each end whose no-context-takeover parameter the
    client did not send.
  - `threshold`: a message written to [`writable`](#writable) that is shorter than this many
    bytes is sent uncompressed.

-}
type alias ServerCompression =
    { maxWindowBits : Int
    , contextTakeover : Bool
    , threshold : Int
    }


{-| The default options for accepting: no subprotocol, no extra headers, messages up to 16 MiB,
the default heartbeat (as in [`defaultConnectOptions`](#defaultConnectOptions)), and
permessage-deflate accepted without context takeover, with a 15-bit window and a threshold of 64
bytes.
-}
defaultAcceptOptions : AcceptOptions
defaultAcceptOptions =
    { protocol = Nothing
    , headers = []
    , maxMessageSize = 16 * 1024 * 1024
    , heartbeat = Just defaultHeartbeat
    , compression = Just { maxWindowBits = 15, contextTakeover = False, threshold = 64 }
    }


{-| Accepts an opening request in the whole mode: checks it, agrees on the subprotocol and the
compression, answers it (101 over HTTP/1.1, 200 over HTTP/2), and opens the connection.

The request must be a valid opening request. Over HTTP/1.1 it is a `GET` of HTTP/1.1 or later
with a `Host` header, `Upgrade: websocket`, `Connection: Upgrade`, `Sec-WebSocket-Version: 13`
and a valid `Sec-WebSocket-Key`; over HTTP/2 an extended `CONNECT` with
`Sec-WebSocket-Version: 13`. Its subprotocols must be HTTP tokens and its extensions well
formed. The checks are made in that order, and the first that fails decides the answer: 426,
with `Sec-WebSocket-Version: 13`, for the version, and 400 for any other. The task then fails
with [`HandshakeFailed`](#Error).

A `protocol` the client did not offer, or a refused header in `headers`, fails with
[`SocketError`](#Error) of kind [`Socket.InvalidInput`](Socket#ErrorKind) and leaves the request
unanswered. Accepting an `Upgrade` that has already been answered fails, and so does accepting one
whose connection is known to have gone away.

-}
accept : AcceptOptions -> Upgrade -> Task Error (WebSocket Whole)
accept options upgrade =
    acceptWith 1 fromWire options upgrade
        |> Task.mapError fromSocketError


{-| Accepts an opening request in the streamed mode; everything else is as for
[`accept`](#accept).
-}
acceptStreamed : AcceptOptions -> Upgrade -> Task Error (WebSocket Streamed)
acceptStreamed options upgrade =
    acceptWith 2 fromWireStreamed options upgrade
        |> Task.mapError fromSocketError


{-| Accepts `upgrade` in kernel mode `mode` (1 whole, 2 streamed), where `decode` turns a
received message's kernel tuple into a value of the readable, as [`accept`](#accept) describes.
-}
acceptWith : Int -> (( Int, String, Bytes ) -> a) -> AcceptOptions -> Upgrade -> Task Socket.Error (WebSocket mode)
acceptWith mode decode options ((Internal.Upgrade up) as upgrade) =
    case Handshake.checkRequest { method = up.method, version = up.version, headers = up.headers, isH2 = up.isH2 } of
        Err ( status, text ) ->
            let
                extra =
                    if status == 426 then
                        [ ( "Sec-WebSocket-Version", "13" ) ]

                    else
                        []
            in
            reject status extra text upgrade
                |> Task.andThen (\_ -> Task.fail (Internal.handshakeError Nothing text))

        Ok request ->
            let
                protocolOk =
                    case options.protocol of
                        Just p ->
                            List.member p request.protocols

                        Nothing ->
                            True

                negotiated =
                    Handshake.negotiateServer options.compression request.extensions
            in
            if not protocolOk then
                Task.fail (einval "accept: the client did not offer this protocol")

            else
                case
                    Handshake.responseHeaders
                        { accept = up.expectedAccept
                        , protocol = options.protocol
                        , extensions = Maybe.map Tuple.second negotiated
                        , headers = options.headers
                        , isH2 = up.isH2
                        }
                of
                    Err text ->
                        Task.fail (einval text)

                    Ok headers ->
                        kOpen up.id
                            ( if up.isH2 then
                                200

                              else
                                101
                            , headers
                            )
                            (openParams 1
                                mode
                                options.maxMessageSize
                                options.heartbeat
                                (Maybe.map Tuple.first negotiated)
                                (options.compression |> Maybe.map .threshold |> Maybe.withDefault 0)
                            )
                            decode
                            toWire
                            |> Task.map (Internal.toWebSocket options.protocol (Maybe.map Tuple.first negotiated))
                            |> Task.mapError Socket.Internal.toError


{-| Refuses an opening request with an HTTP `status`, extra `headers` and a `body`, for example
`reject 403 [] "Forbidden"`, and succeeds once the answer has been written or cannot be, because
the connection has gone away. Over HTTP/1.1 the connection is closed afterwards; over HTTP/2 the
request's stream is ended.

A `status` outside 100 to 999 is sent as 400, and over HTTP/2 one from 100 to 199 is sent as 500.
A `Content-Length`, `Transfer-Encoding` or `Connection` in `headers` is left out. An `Upgrade`
that has already been answered is left as it is.

-}
reject : Int -> List ( String, String ) -> String -> Upgrade -> Task x ()
reject status headers body (Internal.Upgrade up) =
    kReject up.id ( status, headers, body )
        |> Task.mapError never



-- ERRORS


-- WIRE VALUES
-- Messages cross the kernel boundary as ( tag, text, bytes ) tuples: the values of the
-- connection's readable and writable are mapped from and to them.


{-| Returns the `Message` for a received message's kernel tuple `( tag, text, bytes )`: tag 2 is
binary, carried in `bytes`, and any other tag is text, carried in `text`.
-}
fromWire : ( Int, String, Bytes ) -> Message
fromWire ( tag, text, bytes ) =
    if tag == 2 then
        Binary bytes

    else
        Text text


{-| Returns the `StreamedMessage` for a received streamed message's kernel tuple: tag 4 is
binary and any other tag text, and the text slot is the decimal id of the stream pair that
carries the message's content, read as 0, no stream, if it is not a number.
-}
fromWireStreamed : ( Int, String, Bytes ) -> StreamedMessage
fromWireStreamed ( tag, bodyId, _ ) =
    let
        id =
            String.toInt bodyId |> Maybe.withDefault 0
    in
    if tag == 4 then
        StreamedBinary (Stream.Internal.Readable id)

    else
        StreamedText (Stream.Internal.Readable id)


{-| Returns the kernel tuple `( tag, text, bytes )` for a message to send: tag 1 with the text,
or tag 2 with the bytes.
-}
toWire : Message -> ( Int, String, Bytes )
toWire message =
    case message of
        Text text ->
            ( 1, text, emptyBytes )

        Binary bytes ->
            ( 2, "", bytes )


{-| An empty `Bytes`, the unused bytes slot of a text message's kernel tuple.
-}
emptyBytes : Bytes
emptyBytes =
    Bytes.Encode.encode (Bytes.Encode.sequence [])



-- EFFECT MANAGER
--
-- The native backend runs the C++ manager registered as "WebSocket"
-- (src/eco-system/WebSocket/WsManager.{hpp,cpp}), and the JVM backend its Java counterpart
-- (jvm/src/eco/kernel/system/io/ws/WsManager.java); both ignore the Elm functions below. They
-- rely on the constructors of MySub and their fields: keep them in sync. The JavaScript backend
-- runs these functions: every connection with message subscriptions keeps one message-listener
-- process, and every connection with close subscriptions one close-listener process (kernel
-- bindings that never complete, killed when the last subscription of their kind goes away),
-- which notify the manager through `Platform.sendToSelf`; the manager hands each event to every
-- tagger of its kind. A close event that arrives after the last close subscription went away
-- goes back to the kernel (`kHoldClose`) for the next subscriber, while a message the listener
-- had already sent to the manager by then is dropped.


{-| A subscription to one connection, named by its WebSocket id: `OnMessage` to its messages,
whose tagger takes a `MessageArg`, and `OnClose` to its end, whose tagger takes a `CloseArg`.
-}
type MySub msg
    = OnMessage Int (( Int, String, Bytes ) -> msg)
    | OnClose Int (( Int, String, Bool ) -> msg)


{-| The kernel's tuple for a received message, `( tag, text, bytes )`, as `fromWire` reads it.
-}
type alias MessageArg =
    ( Int, String, Bytes )


{-| The kernel's tuple for how a connection ended, `( code, reason, clean )`.
-}
type alias CloseArg =
    ( Int, String, Bool )


{-| Applies `f` to whatever a subscription's tagger produces.
-}
subMap : (a -> b) -> MySub a -> MySub b
subMap f sub =
    case sub of
        OnMessage id tagger ->
            OnMessage id (tagger >> f)

        OnClose id tagger ->
            OnClose id (tagger >> f)


{-| The manager's state: for each WebSocket id that has a listener running, its subscriptions
and listeners.
-}
type alias State msg =
    Dict Int (Subs msg)


{-| One connection's subscriptions, its taggers of each kind in subscription order, and the
processes running its kernel listeners.
-}
type alias Subs msg =
    { messages : List (MessageArg -> msg)
    , closes : List (CloseArg -> msg)
    , messageListener : Maybe Process.Id
    , closeListener : Maybe Process.Id
    }


{-| What a kernel listener reports: a message received on, or the end of, the connection with the
given WebSocket id.
-}
type Event
    = GotMessage Int MessageArg
    | GotClose Int CloseArg


{-| The manager's initial state, with no subscriptions.
-}
init : Task Never (State msg)
init =
    Task.succeed Dict.empty


{-| Brings the listeners in line with the current subscriptions: for every connection, starts
the message and close listeners it now needs and kills those it no longer needs. The new state
keeps only the connections with a listener running.
-}
onEffects : Platform.Router msg Event -> List (MySub msg) -> State msg -> Task Never (State msg)
onEffects router subs state =
    let
        empty =
            { messages = [], closes = [], messageListener = Nothing, closeListener = Nothing }

        -- Effects arrive in reverse order of declaration.
        grouped =
            List.foldr
                (\sub dict ->
                    case sub of
                        OnMessage id tagger ->
                            Dict.update id (\old -> Just (Maybe.withDefault empty old |> (\s -> { s | messages = tagger :: s.messages }))) dict

                        OnClose id tagger ->
                            Dict.update id (\old -> Just (Maybe.withDefault empty old |> (\s -> { s | closes = tagger :: s.closes }))) dict
                )
                Dict.empty
                (List.reverse subs)

        ids =
            Dict.keys (Dict.union grouped state)

        reconcile id =
            let
                wanted =
                    Dict.get id grouped |> Maybe.withDefault empty

                old =
                    Dict.get id state |> Maybe.withDefault empty
            in
            Task.map2
                (\ml cl -> ( id, { wanted | messageListener = ml, closeListener = cl } ))
                (listener (not (List.isEmpty wanted.messages))
                    old.messageListener
                    (kAttachMessageListener id (\arg -> Platform.sendToSelf router (GotMessage id arg)))
                )
                (listener (not (List.isEmpty wanted.closes))
                    old.closeListener
                    (kAttachCloseListener id (\arg -> Platform.sendToSelf router (GotClose id arg)))
                )
    in
    List.map reconcile ids
        |> Task.sequence
        |> Task.map
            (List.filter (\( _, s ) -> s.messageListener /= Nothing || s.closeListener /= Nothing)
                >> Dict.fromList
            )


{-| Returns the listener process to keep, given whether one is wanted and the `old` one: `old`
when one is wanted and runs, a newly spawned `attach` when one is wanted and none runs, and
`Nothing`, after killing `old`, when none is wanted.
-}
listener : Bool -> Maybe Process.Id -> Task Never () -> Task Never (Maybe Process.Id)
listener want old attach =
    case ( want, old ) of
        ( True, Just pid ) ->
            Task.succeed (Just pid)

        ( True, Nothing ) ->
            Process.spawn attach |> Task.map Just

        ( False, Just pid ) ->
            Process.kill pid |> Task.map (\_ -> Nothing)

        ( False, Nothing ) ->
            Task.succeed Nothing


{-| Hands a listener's event to every tagger of its kind for its connection. A message with no
tagger left is dropped; a close with none goes back to the kernel, which holds it for the next
close subscription.
-}
onSelfMsg : Platform.Router msg Event -> Event -> State msg -> Task Never (State msg)
onSelfMsg router event state =
    case event of
        GotMessage id arg ->
            Dict.get id state
                |> Maybe.map .messages
                |> Maybe.withDefault []
                |> List.map (\tagger -> Platform.sendToApp router (tagger arg))
                |> Task.sequence
                |> Task.map (\_ -> state)

        GotClose id arg ->
            case Dict.get id state |> Maybe.map .closes |> Maybe.withDefault [] of
                [] ->
                    kHoldClose id arg
                        |> Task.map (\_ -> state)

                taggers ->
                    taggers
                        |> List.map (\tagger -> Platform.sendToApp router (tagger arg))
                        |> Task.sequence
                        |> Task.map (\_ -> state)



-- KERNELS
-- The annotations fix the kernel ABI: the C++, Java and JavaScript kernels rely on exactly these
-- argument and result shapes.


{-| A task giving a new random `Sec-WebSocket-Key` and the `Sec-WebSocket-Accept` value it calls
for.
-}
kHandshakeKey : Task Never ( String, String )
kHandshakeKey =
    Eco.Kernel.WebSocket.handshakeKey


{-| Returns the `Sec-WebSocket-Accept` value a `Sec-WebSocket-Key` calls for.
-}
kAcceptFor : String -> String
kAcceptFor =
    Eco.Kernel.WebSocket.acceptFor


{-| Tries the addresses in order until a connection is made, its TLS included, does the HTTP
exchange, and gives the handshake id, the status and whether HTTP/2 was used, and the response
headers.

It takes `( addresses, port, timeout )`, `( ( tls, serverName ), ( verification, pem ),
( http2, _ ) )` and `( target, headers )`, where `verification` is 0 for the system's
certificates, 1 for those in `pem` and 2 for none, and the last `Bool` is unused.

-}
kDial :
    ( List String, Int, Int )
    -> ( ( Bool, String ), ( Int, String ), ( Bool, Bool ) )
    -> ( String, List ( String, String ) )
    -> Task ( String, String ) ( Int, ( Int, Bool ), List ( String, List String ) )
kDial =
    Eco.Kernel.WebSocket.dial


{-| Takes over the connection with the given id and reads an opening request from it within the
given number of milliseconds.
-}
kReadUpgrade : Int -> Int -> Task ( String, String ) Internal.UpgradeArg
kReadUpgrade =
    Eco.Kernel.WebSocket.readUpgrade


{-| Answers a handshake, on a server with the given status and headers (a client sends nothing),
and opens the WebSocket with `openParams`' parameters, the two functions mapping the values of
its readable and its writable from and to the kernel's tuples.
-}
kOpen :
    Int
    -> ( Int, List ( String, String ) )
    -> ( ( Int, Int, Int ), ( Int, Int, Int ), ( Int, ( Bool, Int ), ( Bool, Int ) ) )
    -> (( Int, String, Bytes ) -> a)
    -> (b -> ( Int, String, Bytes ))
    -> Task ( String, String ) Internal.OpenArg
kOpen =
    Eco.Kernel.WebSocket.open


{-| Answers a handshake with a status, headers and a body, and ends it; does nothing for a
handshake that has already been answered.
-}
kReject : Int -> ( Int, List ( String, String ), String ) -> Task Never ()
kReject =
    Eco.Kernel.WebSocket.reject


{-| Releases a handshake id nobody will answer, such as a client handshake whose response Elm
refused; the kernel closes its connection.
-}
kAbandon : Int -> Task Never ()
kAbandon =
    Eco.Kernel.WebSocket.abandon


{-| Starts the closing handshake of a WebSocket with a code and a reason, succeeding once the
Close frame has been written or the connection has ended.
-}
kClose : Int -> Int -> String -> Task Never ()
kClose =
    Eco.Kernel.WebSocket.close


{-| Waits for a WebSocket to end and gives its `( code, reason, clean )`.
-}
kClosed : Int -> Task Never ( Int, String, Bool )
kClosed =
    Eco.Kernel.WebSocket.closed


{-| Pings a WebSocket and gives the round trip time in milliseconds.
-}
kPing : Int -> Task ( String, String ) Int
kPing =
    Eco.Kernel.WebSocket.ping


{-| Opens the stream of one outgoing message of a WebSocket, of kind 1 text or 2 binary, and
gives the stream-pair id of its writable.
-}
kOpenOutgoing : Int -> Int -> Task ( String, String ) Int
kOpenOutgoing =
    Eco.Kernel.WebSocket.openOutgoing



-- JavaScript-only kernels, for the effect-manager bodies. The native and JVM backends ignore
-- those bodies, so these have no C++ or Java counterpart.


{-| Hands every message of a WebSocket to the given function while it runs, as a task that never
completes; killing its process detaches it.
-}
kAttachMessageListener : Int -> (MessageArg -> Task Never ()) -> Task Never ()
kAttachMessageListener =
    Eco.Kernel.WebSocket.attachMessageListener


{-| Hands the end of a WebSocket to the given function once, at once when the kernel holds it,
as a task that never completes.
-}
kAttachCloseListener : Int -> (CloseArg -> Task Never ()) -> Task Never ()
kAttachCloseListener =
    Eco.Kernel.WebSocket.attachCloseListener


{-| Gives a close event back to the kernel, which holds it for the next close listener.
-}
kHoldClose : Int -> CloseArg -> Task Never ()
kHoldClose =
    Eco.Kernel.WebSocket.holdClose
