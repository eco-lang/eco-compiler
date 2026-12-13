module RdEqTest exposing (main)

import Html exposing (text)


type Tok
    = Ident String
    | Num Int
    | Sym Char


type alias Pos =
    { row : Int, col : Int }


eqStr : String -> String -> Bool
eqStr a b =
    a == b


eqTok : Tok -> Tok -> Bool
eqTok a b =
    a == b


eqPos : Pos -> Pos -> Bool
eqPos a b =
    a == b


eqList : List Int -> List Int -> Bool
eqList a b =
    a == b


eqMaybe : Maybe String -> Maybe String -> Bool
eqMaybe a b =
    a /= b


eqPoly : a -> a -> Bool
eqPoly a b =
    a == b


cmpStr : String -> String -> Order
cmpStr a b =
    compare a b


ltStr : String -> String -> Bool
ltStr a b =
    a < b


cmpTup : ( Int, String ) -> ( Int, String ) -> Order
cmpTup a b =
    compare a b


main : Html.Html msg
main =
    let
        _ =
            Debug.log "r"
                ( ( eqStr "ab" "ab", eqTok (Ident "x") (Ident "x"), eqPos { row = 1, col = 2 } { row = 1, col = 2 } )
                , ( eqList [ 1 ] [ 1 ], eqMaybe (Just "a") Nothing, eqPoly 3 4 )
                , ( cmpStr "a" "b", ltStr "a" "b", cmpTup ( 1, "a" ) ( 1, "b" ) )
                )
    in
    text "done"
