module KernelValueHoldsFunctionTest exposing (main)

{-| A list whose elements hold a function of two arguments goes through `List.foldr`, which hands them to
a kernel function. The compiler's check of the forms of values (`ECO_VALIDATE_REPR`) wrote the type of
that function in one stage where the program has two, took the two for different types and refused the
program.

The expected values are recorded from Elm on node.

-}

-- CHECK: one: (2,Good (P (E 1) (E 2)))
-- CHECK: none: (0,Bad ["no operator"])

import Html exposing (text)


type Res e a
    = Good a
    | Bad e
    | Other


type E
    = E Int
    | P E E


type alias Parser a =
    Int -> ( Int, Res (List String) a )


andThen : (a -> Parser b) -> Parser a -> Parser b
andThen f p n =
    case p n of
        ( m, Good a ) ->
            f a m

        ( m, Bad e ) ->
            ( m, Bad e )

        ( m, Other ) ->
            ( m, Other )


succeed : a -> Parser a
succeed a n =
    ( n + 1, Good a )


fail : String -> Parser a
fail s n =
    ( n, Bad [ s ] )


or : Parser a -> Parser a -> Parser a
or a b n =
    case a n of
        ( m, Good x ) ->
            ( m, Good x )

        _ ->
            b n


parse : List (Parser (E -> E -> E)) -> Parser E
parse operators =
    andThen (\f -> succeed (f (E 1) (E 2))) (List.foldr or (fail "no operator") operators)


main =
    let
        _ =
            Debug.log "one" (parse [ fail "x", succeed P ] 0)

        _ =
            Debug.log "none" (parse [ fail "x" ] 0)
    in
    text "done"
