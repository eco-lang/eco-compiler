module EraseWrapperBasicTest exposing (main)

{-| A _wrapper_ is a type with one constructor of one field.
`Compiler.MonoOpt.EraseWrappers` can represent its values as the field itself,
which changes how they are built, read and passed around. A place it missed
would read a value in the wrong representation.

The program logs results that pass through these places: a saturated
constructor call, the constructor as a first-class function (`List.map Name`),
unwrapping in a function parameter, in a `let` and in a `case`, a wrapper
returned from a function that is meant not to be inlined, a wrapper inside a
record, a tuple, a `Maybe` and a list, and `==` on wrapped values.

-}

-- CHECK: names: ["ada","bob"]
-- CHECK: greet: "hello ada"
-- CHECK: lengths: [3,3]
-- CHECK: total: 6
-- CHECK: rec: "bob"
-- CHECK: pair: "ada-bob"
-- CHECK: maybe: "ada"
-- CHECK: eq: True
-- CHECK: neq: True
-- CHECK: folded: "abc"

import Html exposing (text)


{-| A wrapper of a String.
-}
type Name
    = Name String


{-| A wrapper of a list.
-}
type Score
    = Score (List Int)


{-| Returns the String of a name, unwrapped in the parameter.
-}
unName : Name -> String
unName (Name s) =
    s


{-| Returns a greeting for `name`, which it unwraps in a `let`.
-}
greet : Name -> String
greet name =
    let
        (Name s) =
            name
    in
    "hello " ++ s


{-| Returns the name `s` in lower case. It is recursive so that it is not inlined.
-}
makeName : Int -> String -> Name
makeName n s =
    if n > 100 then
        makeName (n - 1) s

    else
        Name (String.toLower s)


{-| Returns the sum of a score, unwrapped in a `case`.
-}
scoreTotal : Score -> Int
scoreTotal score =
    case score of
        Score xs ->
            List.sum xs


{-| A record with a wrapper in a field.
-}
type alias Rec =
    { who : Name, n : Int }


{-| Joins two names, unwrapping both and wrapping the result.
-}
append : Name -> Name -> Name
append (Name a) (Name b) =
    Name (a ++ b)


main =
    let
        names =
            List.map Name [ "ada", "bob" ]

        _ =
            Debug.log "names" (List.map unName names)

        _ =
            Debug.log "greet" (greet (makeName 1 "ADA"))

        _ =
            Debug.log "lengths" (List.map (unName >> String.length) names)

        _ =
            Debug.log "total" (scoreTotal (Score [ 1, 2, 3 ]))

        rec =
            { who = Name "bob", n = 1 }

        _ =
            Debug.log "rec" (unName rec.who)

        ( Name a, Name b ) =
            ( Name "ada", Name "bob" )

        _ =
            Debug.log "pair" (a ++ "-" ++ b)

        _ =
            Debug.log "maybe" (Maybe.map unName (List.head names) |> Maybe.withDefault "")

        _ =
            Debug.log "eq" (Name "x" == Name "x")

        _ =
            Debug.log "neq" (Name "x" /= Name "y")

        _ =
            Debug.log "folded" (unName (List.foldl (\s acc -> append acc s) (Name "") (List.map Name [ "a", "b", "c" ])))
    in
    text "done"
