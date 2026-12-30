module BankT exposing (..)


type alias Account =
    { owner : String, balance : Int, log : List Entry }


type alias Entry =
    { amount : Int, note : Maybe String }


type alias Named a =
    { a | owner : String }


empty : Account
empty =
    { owner = "nobody", balance = 0, log = [] }


rename : String -> Named a -> Named a
rename s r =
    { r | owner = s }


label : Named a -> String
label r =
    "<" ++ r.owner ++ ">"
