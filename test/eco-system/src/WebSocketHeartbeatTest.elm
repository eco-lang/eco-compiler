module WebSocketHeartbeatTest exposing (main)

{-| A WebSocket's heartbeat must fail a connection whose peer has gone silent, and must not fail one
that is merely slow or that the program is not reading. `WebSocket.Heartbeat` states the rules.

The four cases run one after the other over one listener. All but `pingCase` have a peer written by
hand over a raw TCP connection.

  - `silentPeer`: a peer that never answers gets a ping, then a Close 1001. The client's reads fail
    with "heartbeat ETIMEDOUT" and its close is reported as `Abnormal`.
  - `pingCase`: `WebSocket.ping` gives a round trip time, and is `Cancelled` once the connection is
    closed.
  - `trickle`: a frame that arrives in pieces for longer than interval + timeout keeps the
    connection alive, because any byte received counts, not only a whole frame.
  - `backpressure`: a client that reads nothing for 3.5 s while more than 1,024 messages wait, which
    makes the connection stop reading, does not time out.

The heartbeat, as interval / timeout, is 100 ms / 200 ms (`fast`) in `silentPeer` and `trickle`, and
1 s / 2 s (`slow`) in `backpressure`; `pingCase` keeps the default one. With the short one, draining
the 1,100 messages of `backpressure` on a loaded host could outlast the 300 ms window. The 3.5 s
pause still outlasts interval + timeout.

-}

-- CHECK: silent peer: Failed: heartbeat ETIMEDOUT | Abnormal "" clean False | raw ping 8 | close 1001 ""
-- CHECK: ping: rtt ok True | after close err SocketError Cancelled
-- CHECK: trickle: Binary 12000 bytes | Normal "" clean True
-- CHECK: backpressure: read 1100 | raw heartbeat close False | Normal "" clean True
-- EXIT: 0

import Bytes exposing (Bytes)
import Process
import Socket
import SocketTestHelp as H
import System
import Task exposing (Task)
import WebSocket
import WebSocketSha1 exposing (acceptFor)
import WebSocketTestHelp as W


main : Platform.Program System.Environment () ()
main =
    H.program run


{-| Sets a heartbeat short enough to time out quickly.
-}
fast : WebSocket.ConnectOptions -> WebSocket.ConnectOptions
fast o =
    { o | heartbeat = Just { interval = 100, timeout = 200 } }


{-| Sets the longer heartbeat of `backpressure`, for the reason the module documentation gives.
-}
slow : WebSocket.ConnectOptions -> WebSocket.ConnectOptions
slow o =
    { o | heartbeat = Just { interval = 1000, timeout = 2000 } }


{-| Connects to a raw server that accepts the upgrade and then only reads. Reports how the client's
reads ended, its close information, and the frames the server received.
-}
silentPeer : Socket.Listener -> Task String String
silentPeer listener =
    H.async
        (W.rawUpgradeClient listener (\key -> W.switching acceptFor key [])
            |> Task.andThen (\( conn, _ ) -> W.rawReadAll conn |> Task.andThen (\r -> H.socketErr (Socket.close conn) |> Task.map (\_ -> r)))
        )
        |> Task.andThen
            (\serverDone ->
                W.connectWith fast listener
                    |> Task.andThen
                        (\ws ->
                            W.readAll ws
                                |> Task.andThen
                                    (\( _, end ) ->
                                        WebSocket.awaitClose ws
                                            |> Task.andThen
                                                (\info ->
                                                    serverDone
                                                        |> Task.map
                                                            (\received ->
                                                                "silent peer: " ++ end ++ " | " ++ W.closeInfoString info ++ " | raw " ++ W.framesString (W.parseFrames received)
                                                            )
                                                )
                                    )
                        )
            )


{-| Pings an echo server, closes the connection and pings again. Reports whether the first round
trip took less than 5 seconds, and how the second ping failed.
-}
pingCase : Socket.Listener -> Task String String
pingCase listener =
    H.async (W.acceptOne listener |> Task.andThen W.echo)
        |> Task.andThen
            (\serverDone ->
                W.connect listener
                    |> Task.andThen
                        (\ws ->
                            WebSocket.ping ws
                                |> Task.mapError W.wsErr
                                |> Task.andThen
                                    (\rtt ->
                                        WebSocket.close WebSocket.Normal "" ws
                                            |> Task.mapError W.wsErr
                                            |> Task.andThen (\_ -> WebSocket.awaitClose ws)
                                            |> Task.andThen (\_ -> W.describe (WebSocket.ping ws))
                                            |> Task.andThen (\after -> serverDone |> Task.map (\_ -> after))
                                            |> Task.map (\after -> "ping: rtt ok " ++ H.boolString (rtt >= 0 && rtt < 5000) ++ " | after close " ++ after)
                                    )
                        )
            )


{-| Connects to a raw server that sends one 12,000 byte message in pieces of 1,000 bytes, 50 ms
apart, then a Close. Reports the messages the client read and its close information.
-}
trickle : Socket.Listener -> Task String String
trickle listener =
    let
        payload =
            W.bytesOfList (List.repeat 12000 9)

        whole =
            W.frame True 0 2 payload

        pieces =
            chunk 1000 (W.listOfBytes whole)
    in
    H.async
        (W.rawUpgradeClient listener (\key -> W.switching acceptFor key [])
            |> Task.andThen
                (\( conn, _ ) ->
                    pieces
                        |> List.map (\p -> Process.sleep 50 |> Task.andThen (\_ -> W.rawWrite (W.bytesOfList p) conn))
                        |> List.foldl (\t acc -> acc |> Task.andThen (\_ -> t)) (Task.succeed ())
                        |> Task.andThen (\_ -> W.rawWrite (W.frame True 0 8 (W.closePayload 1000 "")) conn)
                        |> Task.andThen (\_ -> W.rawRead conn)
                        |> Task.andThen (\_ -> H.socketErr (Socket.close conn))
                )
        )
        |> Task.andThen
            (\serverDone ->
                W.connectWith fast listener
                    |> Task.andThen
                        (\ws ->
                            W.readAll ws
                                |> Task.andThen
                                    (\( got, _ ) ->
                                        serverDone
                                            |> Task.andThen (\_ -> WebSocket.awaitClose ws)
                                            |> Task.map (\info -> "trickle: " ++ String.join " | " (List.map W.messageString got) ++ " | " ++ W.closeInfoString info)
                                    )
                        )
            )


{-| Splits `list` into lists of `n` elements, the last of which may be shorter.
-}
chunk : Int -> List a -> List (List a)
chunk n list =
    if List.isEmpty list then
        []

    else
        List.take n list :: chunk n (List.drop n list)


{-| Connects to a raw server that sends 1,100 messages at once, and reads them only after 3.5 s.
Reports how many were read, whether the server received a Close 1001, and the close information.
-}
backpressure : Socket.Listener -> Task String String
backpressure listener =
    let
        flood =
            List.foldl (\b acc -> W.concatBytes acc b) (W.bytesOfList []) (List.repeat 1100 (W.frame True 0 2 (W.bytesOfList [ 1, 2, 3 ])))
    in
    H.async
        (W.rawUpgradeClient listener (\key -> W.concatBytes (W.switching acceptFor key []) flood)
            |> Task.andThen (\( conn, _ ) -> W.rawUntilClose conn)
        )
        |> Task.andThen
            (\serverDone ->
                W.connectWith slow listener
                    |> Task.andThen
                        (\ws ->
                            Process.sleep 3500
                                |> Task.andThen (\_ -> W.readMessages 1100 ws)
                                |> Task.andThen
                                    (\got ->
                                        WebSocket.close WebSocket.Normal "" ws
                                            |> Task.mapError W.wsErr
                                            |> Task.andThen (\_ -> serverDone)
                                            |> Task.andThen
                                                (\frames ->
                                                    WebSocket.awaitClose ws
                                                        |> Task.map
                                                            (\info ->
                                                                "backpressure: read "
                                                                    ++ String.fromInt (List.length got)
                                                                    ++ " | raw heartbeat close "
                                                                    ++ H.boolString (List.any (\( op, p ) -> op == 8 && List.take 2 p == [ 3, 233 ]) frames)
                                                                    ++ " | "
                                                                    ++ W.closeInfoString info
                                                            )
                                                )
                                    )
                        )
            )


{-| Runs the four cases in order over one listener and returns their lines.
-}
run : a -> Task String (List String)
run _ =
    H.socketErr H.listenLocal
        |> Task.andThen
            (\listener ->
                [ silentPeer listener, pingCase listener, trickle listener, backpressure listener ]
                    |> sequence
                    |> Task.andThen (\lines -> H.socketErr (Socket.closeListener listener) |> Task.map (\_ -> lines))
            )


{-| Runs the tasks one after the other and returns their results in order, stopping at the first
failure.
-}
sequence : List (Task String String) -> Task String (List String)
sequence tasks =
    case tasks of
        [] ->
            Task.succeed []

        t :: rest ->
            t |> Task.andThen (\x -> sequence rest |> Task.map ((::) x))
