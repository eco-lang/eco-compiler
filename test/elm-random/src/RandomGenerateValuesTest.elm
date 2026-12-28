module RandomGenerateValuesTest exposing (main)

{-| A generated value reaches the program as it is, whatever its type.

`Random.constant` gives a value that does not depend on the seed. Each value is
given to a constructor of `Msg`, so the runtime moves it inside a message.

-}

-- CHECK: got: Text (Just "x")
-- CHECK: got: Text (Just "")
-- CHECK: got: Text Nothing
-- CHECK: got: Point { name = "p", x = 1, y = 2.5 }
-- CHECK: got: Letter 'q'
-- CHECK: got: Number 42
-- CHECK: got: Ratio 0.25
-- CHECK: got: Shape (Square { a = "s" })
-- CHECK: got: Pair (7,'z')

import Platform
import Random


type Shape
    = Dot
    | Square { a : String }


type Msg
    = Text (Maybe String)
    | Point { x : Int, y : Float, name : String }
    | Letter Char
    | Number Int
    | Ratio Float
    | Shape Shape
    | Pair ( Int, Char )


steps : List (Cmd Msg)
steps =
    [ Random.generate Text (Random.constant (Just "x"))
    , Random.generate Text (Random.constant (Just ""))
    , Random.generate Text (Random.constant Nothing)
    , Random.generate Point (Random.constant { x = 1, y = 2.5, name = "p" })
    , Random.generate Letter (Random.constant 'q')
    , Random.generate Number (Random.constant 42)
    , Random.generate Ratio (Random.constant 0.25)
    , Random.generate Shape (Random.constant (Square { a = "s" }))
    , Random.generate Pair (Random.constant ( 7, 'z' ))
    ]


next : List (Cmd Msg) -> ( List (Cmd Msg), Cmd Msg )
next cmds =
    case cmds of
        [] ->
            ( [], Cmd.none )

        cmd :: rest ->
            ( rest, cmd )


main : Program () (List (Cmd Msg)) Msg
main =
    Platform.worker
        { init = \_ -> next steps
        , update =
            \msg model ->
                let
                    _ =
                        Debug.log "got" msg
                in
                next model
        , subscriptions = \_ -> Sub.none
        }
