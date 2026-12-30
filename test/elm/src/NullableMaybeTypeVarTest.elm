module NullableMaybeTypeVarTest exposing (main)

{-| `Maybe` values keep their meaning when code handles them as a type variable or through a
function value.

The representation of a `Maybe` is chosen by its type, so code written for any type has to agree
with code that takes the `Maybe` apart. The program uses `Debug.toString` as a value, `apply`,
`twice`, a function that returns `Nothing` for any argument, a record with a type parameter, a list
of functions from `Maybe String` to `Maybe String`, `List.repeat`, `List.foldl` and pairs.

The expected output is that of `elm make` and node.

-}

-- CHECK: show: ["Nothing","Just \"\"","Just \"a\""]
-- CHECK: apply: ["N","J","Ja"]
-- CHECK: twice: ["N","J++","Ja++"]
-- CHECK: nothingOf: ("N",2)
-- CHECK: holders: ([{ label = "N", value = Nothing },{ label = "J", value = Just "" },{ label = "Ja", value = Just "a" }],["N","J","Ja"])
-- CHECK: fs: ["N","J","Ja","N","N","N","N","J!","Ja!","N","J","Ja"]
-- CHECK: repeat: ["N","N","Jx"]
-- CHECK: fold: "JaJN"
-- CHECK: pairs: ["NJa","JJ","JaN"]

import Html exposing (text)


{-| The shape of the records on the `holders` line, where `value` is a `Maybe String`. The alias
itself is not used.
-}
type alias Holder a =
    { value : a, label : String }


{-| Returns `"N"` for `Nothing`, and `"J"` followed by the String for a `Just`.
-}
describe : Maybe String -> String
describe m =
    case m of
        Nothing ->
            "N"

        Just s ->
            "J" ++ s


{-| Returns `f x`.
-}
apply : (a -> b) -> a -> b
apply f x =
    f x


{-| Returns the function that applies `f` two times.
-}
twice : (a -> a) -> a -> a
twice f =
    f >> f


{-| Returns `Nothing`, at a payload type that the argument does not fix.
-}
nothingOf : a -> Maybe b
nothingOf _ =
    Nothing


main =
    let
        strs =
            [ Nothing, Just "", Just "a" ]

        show =
            Debug.toString

        holders =
            List.map (\m -> { value = m, label = describe m }) strs

        fs : List (Maybe String -> Maybe String)
        fs =
            [ identity, always Nothing, Maybe.map (\s -> s ++ "!"), \m -> Maybe.andThen (\_ -> m) m ]

        _ =
            Debug.log "show" (List.map show strs)

        _ =
            Debug.log "apply" (List.map (apply describe) strs)

        _ =
            Debug.log "twice" (List.map (twice (Maybe.map (\s -> s ++ "+")) >> describe) strs)

        _ =
            Debug.log "nothingOf" ( describe (nothingOf 1), List.length [ nothingOf "x", Nothing ] )

        _ =
            Debug.log "holders" ( holders, List.map (.value >> describe) holders )

        _ =
            Debug.log "fs" (List.concatMap (\f -> List.map (f >> describe) strs) fs)

        _ =
            Debug.log "repeat" (List.map describe (List.repeat 2 Nothing ++ [ Just "x" ]))

        _ =
            Debug.log "fold" (List.foldl (\m acc -> describe m ++ acc) "" strs)

        _ =
            Debug.log "pairs" (List.map2 Tuple.pair strs (List.reverse strs) |> List.map (\( a, b ) -> describe a ++ describe b))
    in
    text ""
