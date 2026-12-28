module Effects exposing (Eff(..), chain, perform)

import Json.Encode as E
import Ports
import Task exposing (Task)


type Eff
    = Later Int
    | Fail String
    | Both Eff Eff


chain : Int -> Task String Int
chain n =
    Task.succeed n
        |> Task.map (\k -> k * 2)
        |> Task.andThen
            (\k ->
                if k > 100 then
                    Task.fail "big"

                else
                    Task.succeed (k + 1)
            )


perform : (Result String Int -> msg) -> Eff -> Cmd msg
perform f e =
    case e of
        Later n ->
            Task.attempt f (chain n)

        Fail s ->
            Cmd.batch [ Ports.sendVal (E.string s), Ports.sendRec { a = 1, b = [ s ] } ]

        Both a b ->
            Cmd.batch [ perform f a, perform f b ]
