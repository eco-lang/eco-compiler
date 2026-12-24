module NullableSpareWordTest exposing (main)

{-| `Nothing` stays different from `Just` of an empty value, and from `Just Nothing`.

The program uses `Maybe` and a user type `Opt` of the same shape, with payloads that include `""`,
`[]`, `()`, `{}` and further `Maybe`s. Every kind of value is printed or described by a `case`. The
`Maybe String` values are also mapped, defaulted, compared with `==` and kept in a `Dict`, and three
nested levels of `Maybe String` are compared too. Some values come from a function, one from a
top-level constant, and some from `List.map (always Nothing)`.


## eco

These types can be nullable: `Just x` is `x` itself, and `Nothing` is a constant word that `x`
cannot be. When the payload can be the constant that `Nothing` would otherwise be, `Nothing` is a
_spare word_ (`Mono.NullWord`) one level above those the payload can be. So in
`Maybe (Maybe String)`, `Nothing`, `Just Nothing` and `Just (Just "")` are three different words.
`Opt Bool` and `Opt String` need no spare word and are here beside `Opt Color`, which does.

-}

-- CHECK: strings: ["N","J \"\"","J \"a\""]
-- CHECK: lists: ["N","J 0","J 2"]
-- CHECK: units: [Nothing,Just ()]
-- CHECK: emptyRecs: [Nothing,Just {}]
-- CHECK: nested: ["0","1","2","3:","3:x"]
-- CHECK: nestedEq: [True,False,False,True,False]
-- CHECK: maybeRec: [Nothing,Just Nothing,Just (Just { n = 1 })]
-- CHECK: optBool: [None,Some True,Some False]
-- CHECK: optColor: [None,Some Red,Some Blue]
-- CHECK: optString: [None,Some "",Some "s"]
-- CHECK: maybeOpt: [Nothing,Just None,Just (Some ""),Just (Some "t")]
-- CHECK: defaults: ["d","","a"]
-- CHECK: mapped: [Nothing,Just 0,Just 1]
-- CHECK: dict: [(1,Nothing),(2,Just ""),(3,Just "x")]
-- CHECK: dictGet: [Just Nothing,Just (Just ""),Nothing]
-- CHECK: eqEmpty: [False,True,False]
-- CHECK: always: [Nothing,Nothing]
-- CHECK: topLevel: Just Nothing

import Dict
import Html exposing (text)


{-| A user type with the shape of `Maybe`.
-}
type Opt a
    = None
    | Some a


{-| An enum, whose values are constant words like that of `None`.
-}
type Color
    = Red
    | Blue


{-| A `Just Nothing` from a top-level constant.
-}
topLevel : Maybe (Maybe String)
topLevel =
    Just Nothing


{-| Returns `Nothing` for `"none"`, and `Just s` for any other String, the empty one included.
-}
emptyOrNot : String -> Maybe String
emptyOrNot s =
    if s == "none" then
        Nothing

    else
        Just s


{-| Returns `"N"` for `Nothing`, and otherwise `"J "` and the String in quotes.
-}
showString : Maybe String -> String
showString m =
    case m of
        Nothing ->
            "N"

        Just s ->
            "J " ++ Debug.toString s


{-| Returns `"N"` for `Nothing`, and otherwise `"J "` and the length of the list.
-}
showList : Maybe (List Int) -> String
showList m =
    case m of
        Nothing ->
            "N"

        Just xs ->
            "J " ++ String.fromInt (List.length xs)


{-| Returns the number of `Just`s around the `Nothing`, or `"3:"` and the String when there is one.
-}
showNested : Maybe (Maybe (Maybe String)) -> String
showNested m =
    case m of
        Nothing ->
            "0"

        Just Nothing ->
            "1"

        Just (Just Nothing) ->
            "2"

        Just (Just (Just s)) ->
            "3:" ++ s


main =
    let
        strings =
            [ emptyOrNot "none", emptyOrNot "", emptyOrNot "a" ]

        a0 : Maybe (Maybe (Maybe String))
        a0 =
            Nothing

        a1 : Maybe (Maybe (Maybe String))
        a1 =
            Just Nothing

        a2 : Maybe (Maybe (Maybe String))
        a2 =
            Just (Just Nothing)

        a3 : Maybe (Maybe (Maybe String))
        a3 =
            Just (Just (Just ""))

        nested =
            [ a0, a1, a2, a3, Just (Just (Just "x")) ]

        alwaysNothing : List (Maybe String)
        alwaysNothing =
            List.map (always Nothing) [ Just "", Just "y" ]

        _ =
            Debug.log "strings" (List.map showString strings)

        _ =
            Debug.log "lists" (List.map showList [ Nothing, Just [], Just [ 1, 2 ] ])

        _ =
            Debug.log "units" [ Nothing, Just () ]

        _ =
            Debug.log "emptyRecs" [ Nothing, Just {} ]

        _ =
            Debug.log "nested" (List.map showNested nested)

        _ =
            Debug.log "nestedEq"
                [ a2 == Just (Just Nothing)
                , a0 == a1
                , a1 == a3
                , a3 == Just (Just (Just ""))
                , a3 == a2
                ]

        _ =
            Debug.log "maybeRec" [ Nothing, Just Nothing, Just (Just { n = 1 }) ]

        _ =
            Debug.log "optBool" [ None, Some True, Some False ]

        _ =
            Debug.log "optColor" [ None, Some Red, Some Blue ]

        _ =
            Debug.log "optString" [ None, Some "", Some "s" ]

        _ =
            Debug.log "maybeOpt" [ Nothing, Just None, Just (Some ""), Just (Some "t") ]

        _ =
            Debug.log "defaults" (List.map (Maybe.withDefault "d") strings)

        _ =
            Debug.log "mapped" (List.map (Maybe.map String.length) strings)

        d =
            Dict.fromList [ ( 1, Nothing ), ( 2, Just "" ), ( 3, Just "x" ) ]

        _ =
            Debug.log "dict" (Dict.toList d)

        _ =
            Debug.log "dictGet" [ Dict.get 1 d, Dict.get 2 d, Dict.get 4 d ]

        _ =
            Debug.log "eqEmpty" [ emptyOrNot "none" == Just "", emptyOrNot "" == Just "", Just "" == Nothing ]

        _ =
            Debug.log "always" alwaysNothing

        _ =
            Debug.log "topLevel" topLevel
    in
    text "done"
