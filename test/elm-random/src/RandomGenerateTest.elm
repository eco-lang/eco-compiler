module RandomGenerateTest exposing (main)

{-| `Random.generate` runs its generator and sends the program what it gives.

The runtime starts from the clock, so only what holds for every seed is checked:
the range of each number, that two draws of one batch differ, and that a later
draw differs from the first, because the seed is kept between batches. (Two of
these 32-bit numbers are equal once in four thousand million runs.)

-}

-- CHECK: int in range: True
-- CHECK: float in range: True
-- CHECK: list in range: (20,True)
-- CHECK: all different: True

import Platform
import Random


type Msg
    = GotInt Int
    | GotFloat Float
    | GotList (List Int)
    | GotWide Int


type alias Model =
    { got : Int, wide : List Int }


wide : Cmd Msg
wide =
    Random.generate GotWide (Random.int Random.minInt Random.maxInt)


init : () -> ( Model, Cmd Msg )
init _ =
    ( { got = 0, wide = [] }, Random.generate GotInt (Random.int 3 7) )


{-| Each message starts the next draw, so the lines come in one order.
-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        GotInt n ->
            let
                _ =
                    Debug.log "int in range" (n >= 3 && n <= 7)
            in
            ( model, Random.generate GotFloat (Random.float 0.5 1.5) )

        GotFloat f ->
            let
                _ =
                    Debug.log "float in range" (f >= 0.5 && f <= 1.5)
            in
            ( model, Random.generate GotList (Random.list 20 (Random.int 1 6)) )

        GotList ns ->
            let
                _ =
                    Debug.log "list in range" ( List.length ns, List.all (\n -> n >= 1 && n <= 6) ns )
            in
            ( model, Cmd.batch [ wide, wide ] )

        GotWide n ->
            let
                model2 =
                    { got = model.got + 1, wide = n :: model.wide }
            in
            if model2.got == 2 then
                ( model2, wide )

            else if model2.got == 3 then
                let
                    _ =
                        Debug.log "all different" (allDifferent model2.wide)
                in
                ( model2, Cmd.none )

            else
                ( model2, Cmd.none )


allDifferent : List Int -> Bool
allDifferent ns =
    case ns of
        [] ->
            True

        n :: rest ->
            not (List.member n rest) && allDifferent rest


main : Program () Model Msg
main =
    Platform.worker { init = init, update = update, subscriptions = \_ -> Sub.none }
