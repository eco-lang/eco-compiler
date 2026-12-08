port module Orders exposing (main)

{-| The program `orders.cpp` hosts (plans/native-port-values.md, Appendix A): it sends each order out as a
record, and the host answers each with a `Verdict`, a custom type, built in C++. Once every order has its
verdict, the program sends the number accepted on `finished`.

-}

import Platform


type alias Line =
    { sku : String, quantity : Int, unitPrice : Float }


type alias Order =
    { id : Int, customer : String, lines : List Line, coupon : Maybe String }


type Reason
    = OutOfStock String
    | OverLimit Float


type Verdict
    = Accepted { orderId : Int, total : Float }
    | Rejected Int Reason
    | Held Int (List String)


port submitOrder : Order -> Cmd msg


port orderVerdict : (Verdict -> msg) -> Sub msg


port finished : Int -> Cmd msg


type alias Model =
    { pending : Int, accepted : Int }


type Msg
    = GotVerdict Verdict


orders : List Order
orders =
    [ { id = 1, customer = "ada", lines = [ { sku = "apple", quantity = 3, unitPrice = 0.5 } ], coupon = Nothing }
    , { id = 2, customer = "bob", lines = [ { sku = "pear", quantity = 1, unitPrice = 2.0 } ], coupon = Nothing }
    , { id = 3, customer = "cy", lines = [ { sku = "plum", quantity = 2, unitPrice = 400.0 } ], coupon = Nothing }
    , { id = 4, customer = "dee", lines = [ { sku = "apple", quantity = 1, unitPrice = 0.5 } ], coupon = Just "VIP10" }
    ]


main : Program () Model Msg
main =
    Platform.worker
        { init = \() -> ( { pending = List.length orders, accepted = 0 }, Cmd.batch (List.map submitOrder orders) )
        , update = update
        , subscriptions = \_ -> orderVerdict GotVerdict
        }


update : Msg -> Model -> ( Model, Cmd Msg )
update (GotVerdict verdict) model =
    let
        _ =
            Debug.log "verdict" verdict

        next =
            { pending = model.pending - 1
            , accepted =
                case verdict of
                    Accepted _ ->
                        model.accepted + 1

                    _ ->
                        model.accepted
            }
    in
    ( next
    , if next.pending == 0 then
        finished next.accepted

      else
        Cmd.none
    )
