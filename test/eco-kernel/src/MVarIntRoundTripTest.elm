module MVarIntRoundTripTest exposing (main)

{-| Put, read and take of Int, Float and Char values in MVars
(plans/primitive-boxing-elimination.md step 6b): `MVar.put_Int` and its kin
keep the value raw in the MVar, and read and take hand it back raw. A take
parked before the put, and allocation between, exercise the wake path and the
scanner (a raw value is not a pointer). Nothing is boxed.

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


type Msg
    = Done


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
