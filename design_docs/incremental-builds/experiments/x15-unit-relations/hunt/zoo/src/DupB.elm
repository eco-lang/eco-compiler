module DupB exposing (results)


type Msg
    = Go String
    | Wait Int Int
    | Stop


type alias Model =
    { count : Int, last : List Msg }


update : Msg -> Model -> Model
update msg model =
    case msg of
        Go _ ->
            { model | count = model.count + 1, last = msg :: model.last }

        Wait a b ->
            { model | count = model.count + a * b }

        Stop ->
            { model | last = [] }


show : Msg -> String
show msg =
    case msg of
        Go s ->
            "go " ++ s

        Wait _ _ ->
            "wait"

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
            List.foldl update { count = 0, last = [] } [ Go "a", Wait n 2, Go "b" ]
    in
    [ String.fromInt m.count, String.join "," (List.map show m.last), String.fromInt (helper m.last 10) ]
