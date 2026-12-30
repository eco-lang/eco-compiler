module MVarIntRoundTripTest exposing (main)

{-| Int, Float and Char values put into an MVar and taken out again. The native kernel keeps such a
value raw, together with its kind, so it must hand back the same bits and the garbage collector must
not follow them as a pointer.

An Int is put, read and then taken; a Float and a Char are put and taken. For `parked`, the put
comes from a spawned process that first sleeps and sums a list, so that the take is already waiting
when the value arrives. The CHECK lines give each value, and the `BOXES` line allows no boxed Int,
Float or Char.

-}

-- BOXES: 0
-- CHECK: int: 42
-- CHECK: read: 42
-- CHECK: float: 2.5
-- CHECK: char: 'q'
-- CHECK: churn: 5050
-- CHECK: parked: 7

import Bytes exposing (Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Eco.MVar as MVar
import Process
import Task


{-| The message sent when `run` ends, whether it succeeded or failed.
-}
type Msg
    = Done


{-| The four round trips, one after another, each logging what it got back.
-}
run : Task.Task String ()
run =
    MVar.new
        |> Task.andThen
            (\mi ->
                MVar.put (E.signedInt32 BE) mi 42
                    |> Task.andThen (\_ -> MVar.read (D.signedInt32 BE) mi)
                    |> Task.andThen (\r -> let _ = Debug.log "read" r in MVar.take (D.signedInt32 BE) mi)
                    |> Task.map (\v -> Debug.log "int" v)
            )
        |> Task.andThen
            (\_ ->
                MVar.new
                    |> Task.andThen (\mf -> MVar.put (E.float64 BE) mf 2.5 |> Task.andThen (\_ -> MVar.take (D.float64 BE) mf))
                    |> Task.map (\f -> Debug.log "float" f)
            )
        |> Task.andThen
            (\_ ->
                MVar.new
                    |> Task.andThen (\mc -> MVar.put (\_ -> E.unsignedInt8 0) mc 'q' |> Task.andThen (\_ -> MVar.take (D.succeed ' ') mc))
                    |> Task.map (\c -> Debug.log "char" c)
            )
        |> Task.andThen
            (\_ ->
                MVar.new
                    |> Task.andThen
                        (\mp ->
                            -- The take parks first; the spawned process allocates, then puts.
                            Process.spawn
                                (Process.sleep 1
                                    |> Task.andThen (\_ -> Task.succeed (Debug.log "churn" (List.sum (List.range 1 100))))
                                    |> Task.andThen (\_ -> MVar.put (E.signedInt32 BE) mp 7)
                                )
                                |> Task.andThen (\_ -> MVar.take (D.signedInt32 BE) mp)
                        )
                    |> Task.map (\v -> Debug.log "parked" v)
            )
        |> Task.map (\_ -> ())
        |> Task.mapError (\_ -> "mvar error")


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.attempt (\_ -> Done) run )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
