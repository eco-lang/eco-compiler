port module PortTypeTaskTest exposing (main)

{-| PORT TYPE (native only): a port whose payload type holds a `Task`.

Native ports carry any value whose type is made of data (plans/native-port-values.md);
whether a named type is data is known only once its constructors are, at
monomorphization, which rejects a function, a `Task`, a `Cmd` or a `Sub`
anywhere in a payload with a PORT TYPE error naming the port and the part.

-}

-- DIVERGENCE: Elm 0.19.1 rejects the same port earlier, with a PORT ERROR
-- COMPILE-ERROR: PORT TYPE, a Task in a port payload
-- CHECK: PORT TYPE
-- CHECK: PortTypeTaskTest.jobs

import Platform
import Task exposing (Task)


port jobs : List (Task Never Int) -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( (), jobs [ Task.succeed 1 ] )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
