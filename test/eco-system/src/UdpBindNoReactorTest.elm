module UdpBindNoReactorTest exposing (main)

{-| A UDP bind must fail when the runtime has no event loop for sockets. If it succeeded, nothing
would ever watch the socket and a `receive` on it would wait forever.

`ECO_IOR_FAIL_INIT_FOR_TEST=1` is a test hook of the native runtime's `IoReactor`
(system-kernel/src/eco-system/Core/IoReactor.cpp), compiled only into builds with test hooks. It
makes the reactor's construction fail as though the event loop could not be created, for the life
of the process. The bind must then fail at once with ENOSYS, and the program exits with status 0.

If the bind succeeds instead, the program logs that, sends itself a datagram and waits for it. A
watchdog ends a wait of 2 seconds with "receive parked" and status 3.

-}

-- LINUX-ONLY: the reactor hook is POSIX-only (on Windows the UDP bind already fails with ENOTSUP)
-- SKIP-JS: the IoReactor init-failure hook exists only in the native runtime
-- ENV: ECO_IOR_FAIL_INIT_FOR_TEST=1
-- CHECK: UdpBindNoReactorTest: bind failed: ENOSYS
-- CHECK-NOT: UdpBindNoReactorTest: bind ok
-- CHECK-NOT: receive parked
-- EXIT: 0

import Process
import Socket
import Socket.Udp as Udp
import Stream
import SocketUdpTestHelp as U
import System
import Task


{-| The steps of the program.

`Bound` is the answer to the bind; an `Err` is the expected one.

`Received` is the text of the datagram the socket sent to itself, or why sending or receiving
failed.

`Watchdog` arrives 2 seconds after a bind that succeeded.

`Exit` ends the program with its code, once the last line has been logged.

-}
type Msg
    = Bound (Result Socket.Error Udp.Socket)
    | Received (Result String String)
    | Watchdog
    | Exit Int


main : Platform.Program System.Environment System.Environment Msg
main =
    Platform.worker
        { init = \env -> ( env, Task.attempt Bound U.bindLocal )
        , update =
            \msg env ->
                let
                    log line next =
                        Task.perform (\_ -> next) (Stream.logLine ("UdpBindNoReactorTest: " ++ line) env.stdout)
                in
                case msg of
                    Bound (Err e) ->
                        ( env, log ("bind failed: " ++ Socket.errorToString e) (Exit 0) )

                    Bound (Ok s) ->
                        ( env
                        , Cmd.batch
                            [ Stream.logLine "UdpBindNoReactorTest: bind ok" env.stdout
                                |> Task.andThen (\_ -> U.sendText (Udp.localEndpoint s) "ping" s)
                                |> Task.andThen (\_ -> U.receiveText s)
                                |> Task.map Tuple.first
                                |> Task.attempt Received
                            , Task.perform (\_ -> Watchdog) (Process.sleep 2000)
                            ]
                        )

                    Received (Ok text) ->
                        ( env, log ("received " ++ text) (Exit 0) )

                    Received (Err e) ->
                        ( env, log ("send/receive failed: " ++ e) (Exit 0) )

                    Watchdog ->
                        ( env, log "receive parked after 2 s" (Exit 3) )

                    Exit code ->
                        ( env, System.exitWithCode code )
        , subscriptions = \_ -> Sub.none
        }
