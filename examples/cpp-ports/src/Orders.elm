port module Orders exposing (main)

{-| An example of C++ reading an Elm record from a port and answering with a value of an Elm custom
type. The C++ half is `orders.cpp`.

The program sends each order out on `submitOrder` when it starts. The host decides about each one
and sends a `Verdict` back on `orderVerdict`. Once there have been as many verdicts as orders, the
program sends the number accepted on `finished`.

The types that the ports carry are part of the interface between the two halves. `orders.cpp` refers
to the constructors of `Verdict` and `Reason`, and to the fields it uses, by name, in strings such
as `"OutOfStock"` and `"unitPrice"`. A name that it uses must be changed in both files together.

-}

import Platform


{-| One product in an order. `sku` is the code that identifies the product, and `unitPrice` is the
price of one item, not of the whole line.
-}
type alias Line =
    { sku : String, quantity : Int, unitPrice : Float }


{-| An order for the host to decide about. `coupon` is `Nothing` when the customer gave no coupon
code.
-}
type alias Order =
    { id : Int, customer : String, lines : List Line, coupon : Maybe String }


{-| The reason the host rejected an order.

`OutOfStock` carries the `sku` of a product there is too little of.

`OverLimit` carries the order's total, not the limit that it exceeds.

-}
type Reason
    = OutOfStock String
    | OverLimit Float


{-| The host's decision about one order.

`Accepted` carries the order's `id` and what its lines cost in all.

`Rejected` carries the order's `id` and the reason.

`Held` is an order that is neither accepted nor rejected yet. It carries the order's `id` and notes
on what it is waiting for.

-}
type Verdict
    = Accepted { orderId : Int, total : Float }
    | Rejected Int Reason
    | Held Int (List String)


{-| Sends an order to the host, which answers on `orderVerdict`.
-}
port submitOrder : Order -> Cmd msg


{-| Subscribes to the host's verdicts. The host must send one for each order, because the program
finishes by counting them.
-}
port orderVerdict : (Verdict -> msg) -> Sub msg


{-| Tells the host that the verdicts are in, and how many orders were accepted.
-}
port finished : Int -> Cmd msg


{-| The progress of the run: how many orders still wait for a verdict, and how many have been
accepted.
-}
type alias Model =
    { pending : Int, accepted : Int }


{-| The one message there is, a verdict from the host.
-}
type Msg
    = GotVerdict Verdict


{-| The orders to send. They are chosen so that `orders.cpp` accepts the first, rejects the second
as out of stock and the third as over the limit, and holds the fourth because of its coupon.
-}
orders : List Order
orders =
    [ { id = 1, customer = "ada", lines = [ { sku = "apple", quantity = 3, unitPrice = 0.5 } ], coupon = Nothing }
    , { id = 2, customer = "bob", lines = [ { sku = "pear", quantity = 1, unitPrice = 2.0 } ], coupon = Nothing }
    , { id = 3, customer = "cy", lines = [ { sku = "plum", quantity = 2, unitPrice = 400.0 } ], coupon = Nothing }
    , { id = 4, customer = "dee", lines = [ { sku = "apple", quantity = 1, unitPrice = 0.5 } ], coupon = Just "VIP10" }
    ]


{-| A program that sends the orders when it starts and then waits for the verdicts.
-}
main : Program () Model Msg
main =
    Platform.worker
        { init = \() -> ( { pending = List.length orders, accepted = 0 }, Cmd.batch (List.map submitOrder orders) )
        , update = update
        , subscriptions = \_ -> orderVerdict GotVerdict
        }


{-| Logs a verdict and counts it, and sends `finished` when it was the last one awaited. A held
order counts as answered but not as accepted.
-}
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
