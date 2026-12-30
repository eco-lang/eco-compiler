module EraseWrapperFunctionTest exposing (main)

{-| Parser libraries and other monadic code wrap a function in a type, as in `type
Parser a = Parser (String -> Maybe ( a, String ))`.
`Compiler.MonoOpt.EraseWrappers` can represent such a value as the closure
itself, and running it must still call that closure.

The program combines parsers with `map`, `andThen` and the recursive `many`, uses
the constructor as a first-class function, and logs what the parsers return.

-}

-- CHECK: digit: Just (7,"x")
-- CHECK: two: Just (35,"")
-- CHECK: fail: Nothing
-- CHECK: many: Just ([1,2,3],"!")
-- CHECK: mapped: Just ("8","y")

import Html exposing (text)


{-| A wrapper of a function from the input to a result and the rest of the input.
-}
type Parser a
    = Parser (String -> Maybe ( a, String ))


{-| Applies the function in a parser to `s`.
-}
run : Parser a -> String -> Maybe ( a, String )
run (Parser p) s =
    p s


{-| A parser for one decimal digit, giving its value.
-}
digit : Parser Int
digit =
    Parser
        (\s ->
            case String.uncons s of
                Just ( c, rest ) ->
                    if Char.isDigit c then
                        Just ( Char.toCode c - 48, rest )

                    else
                        Nothing

                Nothing ->
                    Nothing
        )


{-| Creates a parser that applies `f` to the result of another.
-}
map : (a -> b) -> Parser a -> Parser b
map f (Parser p) =
    Parser (\s -> Maybe.map (\( a, r ) -> ( f a, r )) (p s))


{-| Creates a parser that runs one parser and then the one `f` makes from its result.
-}
andThen : (a -> Parser b) -> Parser a -> Parser b
andThen f (Parser p) =
    Parser
        (\s ->
            case p s of
                Just ( a, r ) ->
                    run (f a) r

                Nothing ->
                    Nothing
        )


{-| Creates a parser that gives `a` and consumes nothing. The program does not use it.
-}
succeed : a -> Parser a
succeed a =
    Parser (\s -> Just ( a, s ))


{-| Creates a parser that runs `p` until it fails and gives the results as a list.
-}
many : Parser a -> Parser (List a)
many p =
    Parser
        (\s ->
            case run p s of
                Just ( a, r ) ->
                    Maybe.map (\( rest, r2 ) -> ( a :: rest, r2 )) (run (many p) r)

                Nothing ->
                    Just ( [], s )
        )


main =
    let
        _ =
            Debug.log "digit" (run digit "7x")

        _ =
            Debug.log "two" (run (digit |> andThen (\a -> map (\b -> a * 10 + b) digit)) "35")

        _ =
            Debug.log "fail" (run digit "x")

        _ =
            Debug.log "many" (run (many digit) "123!")

        wrap =
            List.map Parser [ \s -> Just ( 8, s ) ]

        _ =
            Debug.log "mapped" (List.head wrap |> Maybe.andThen (\p -> run (map String.fromInt p) "y"))
    in
    text "done"
