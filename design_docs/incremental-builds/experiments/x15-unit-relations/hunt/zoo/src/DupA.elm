module DupA exposing (results)


type Msg
    = Go Int
    | Stop


type alias Model =
    { count : Int, last : Msg }


update : Msg -> Model -> Model
update msg model =
    case msg of
        Go n ->
            { model | count = model.count + n, last = msg }

        Stop ->
            { model | last = Stop }


show : Msg -> String
show msg =
    case msg of
        Go n ->
            "go" ++ String.fromInt n

        Stop ->
            "stop"


helper : List a -> Int -> Int
helper xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            helper rest (acc + 1)


results : Int -> List String
results n =
    let
        m =
            List.foldl update { count = 0, last = Stop } [ Go n, Go 2, Stop, Go 1 ]
    in
    [ String.fromInt m.count, show m.last, String.fromInt (helper [ Go 1, Stop ] n) ]
