module BankOps exposing (deposit, history, transfer)

import BankT exposing (Account, Entry)


deposit : Int -> Account -> Account
deposit n acc =
    { acc | balance = acc.balance + n, log = { amount = n, note = Nothing } :: acc.log }


withdraw : Int -> Account -> Result String Account
withdraw n acc =
    if n > acc.balance then
        Err ("short by " ++ String.fromInt (n - acc.balance))

    else
        Ok { acc | balance = acc.balance - n, log = { amount = negate n, note = Just "out" } :: acc.log }


transfer : Int -> Account -> Account -> Result String ( Account, Account )
transfer n a b =
    withdraw n a
        |> Result.map (\a2 -> ( a2, deposit n b ))


history : Account -> List Int
history acc =
    List.map .amount acc.log
