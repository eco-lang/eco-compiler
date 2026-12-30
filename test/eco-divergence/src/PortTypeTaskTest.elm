port module PortTypeTaskTest exposing (main)

{-| On the typed path (native and JVM output) a port may carry custom types and other named types,
but not a type whose values hold functions, such as `Task`. The check made while a module is
compiled lets this payload through, so without the later one, on the monomorphized program
(`Compiler.Monomorphize.PortTypes`), the port would be accepted.
The later check exists because whether a named type is made of data is known only once its
constructors are, which is at monomorphization. It also rejects a function, a `Cmd` or a `Sub`
anywhere in a payload.

The build must fail with a PORT TYPE error that names the port.

-}

-- DIVERGENCE: Elm 0.19.1 rejects the same port earlier, with a PORT ERROR
-- COMPILE-ERROR: PORT TYPE, a Task in a port payload
-- CHECK: PORT TYPE
-- CHECK: PortTypeTaskTest.jobs

import Platform
import Task exposing (Task)


{-| The rejected port. Its payload holds a `Task` inside a list.
-}
port jobs : List (Task Never Int) -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( (), jobs [ Task.succeed 1 ] )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
