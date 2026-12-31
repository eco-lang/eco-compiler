module PatternVariableNamedLikeSiblingParameterTest exposing (main)

{-| A pattern variable, and a lambda parameter of the same name in another part of the function. The two are different variables: the type
of the pattern variable, `Float` here, says nothing about the parameter, whose type is an open number. The compiler refused each of these
functions, because it still had the pattern variable's type when it came to the lambda.
-}

-- CHECK: t: 2
-- CHECK: u: 2
-- CHECK: w: 5

import Html


type Shape
    = Dot
    | Box Int Float


t : Shape -> Int
t s =
    (case s of
        Dot ->
            1

        Box v1 v2 ->
            v1
    )
        + List.length (List.map (\v2 -> v2 + 1) [ 1 ])


u : List a -> Int
u items =
    (case List.head items of
        Just v ->
            List.length [ v ]

        Nothing ->
            0
    )
        + List.length (List.map (\v -> v + 1) [ 1 ])


w : Shape -> Int
w s =
    (case s of
        Dot ->
            1

        Box v1 v2 ->
            round v2
    )
        + List.length (List.filterMap (\v2 -> Just v2) [ 1, 2 ])


main : Html.Html msg
main =
    let
        _ =
            Debug.log "t" (t Dot)

        _ =
            Debug.log "u" (u [ 1.5 ])

        _ =
            Debug.log "w" (w (Box 1 2.6))
    in
    Html.text ""
