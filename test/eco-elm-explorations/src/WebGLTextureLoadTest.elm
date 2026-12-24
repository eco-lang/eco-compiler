module WebGLTextureLoadTest exposing (main)

{-| `WebGL.Texture.load` and `loadWith` fail with `LoadError` natively and on the JVM, and the
program goes on.

These hosts have no image decoder, and the kernel fails the task without reading anything, so the
files named here need not exist. The two loads are parts of one task, and the message that carries
both results is what logs `after`.

-}

-- SKIP-JS: the package's Texture.js creates an Image, which is undefined under node, so the task throws a ReferenceError instead of failing
-- CHECK: load a.png: "Err LoadError"
-- CHECK-NEXT: loadWith b.png: "Err LoadError"
-- CHECK-NEXT: after: True
-- EXIT: 0

import Task
import WebGL.Texture as Texture exposing (Texture)


{-| The one message of the program, with the results of `load` and `loadWith`, in that order.
-}
type Msg
    = Loaded ( Result Texture.Error Texture, Result Texture.Error Texture )


{-| Turns a task into one that succeeds with its outcome, so a failed load
does not stop the sequence.
-}
attempt : Task.Task Texture.Error Texture -> Task.Task Never (Result Texture.Error Texture)
attempt task =
    Task.map Ok task |> Task.onError (Err >> Task.succeed)


{-| Returns a result as text for the log, with the texture itself left out.
-}
describe : Result Texture.Error Texture -> String
describe result =
    case result of
        Ok _ ->
            "Ok <texture>"

        Err Texture.LoadError ->
            "Err LoadError"

        Err (Texture.SizeError w h) ->
            "Err (SizeError " ++ String.fromInt w ++ " " ++ String.fromInt h ++ ")"


main : Program () () Msg
main =
    Platform.worker
        { init =
            \_ ->
                ( ()
                , Task.perform Loaded
                    (Task.map2 Tuple.pair
                        (attempt (Texture.load "a.png"))
                        (attempt (Texture.loadWith Texture.nonPowerOfTwoOptions "b.png"))
                    )
                )
        , update =
            \(Loaded ( a, b )) model ->
                let
                    _ =
                        Debug.log "load a.png" (describe a)

                    _ =
                        Debug.log "loadWith b.png" (describe b)

                    _ =
                        Debug.log "after" True
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
