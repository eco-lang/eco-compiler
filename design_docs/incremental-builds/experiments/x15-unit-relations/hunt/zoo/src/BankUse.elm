module BankUse exposing (results)

import BankOps
import BankT exposing (Account)


people : List Account
people =
    [ BankT.rename "ann" BankT.empty, BankT.rename "bob" BankT.empty ]


results : Int -> List String
results n =
    let
        a =
            BankOps.deposit (n * 10) BankT.empty

        shown r =
            case r of
                Ok ( x, y ) ->
                    BankT.label x ++ String.fromInt (x.balance - y.balance)

                Err e ->
                    e
    in
    [ shown (BankOps.transfer n a BankT.empty)
    , shown (BankOps.transfer 1000 a BankT.empty)
    , String.join "/" (List.map BankT.label people)
    , BankT.label { owner = "tmp", extra = n }
    , String.fromInt (List.sum (BankOps.history a))
    ]
