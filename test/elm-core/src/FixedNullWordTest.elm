module FixedNullWordTest exposing (main)

{-| `Nothing` stays different from every `Just`, whatever type the `Just` holds, and two `Maybe`s are
equal exactly when their contents are.

The contents are of types whose values are themselves told apart by marks in the value's word: a type
of several constructors with one field each, one with 40 constructors, a type of the shape of `Maybe`
in which the constructor without fields comes first, and `Maybe`s of these. Among the values is `""`,
once written as a literal and once cut from another String. Every value is printed, taken apart with
`case` and compared with every other of its list. Some are kept in a `Dict`, some in a record and some
are given to functions that know nothing of their type.

The expected output is that of `elm make` and node.


## eco

`Maybe Shape` and `Opt Shape` are _nullable_ (`Compiler.MonoOpt.NullableMaybe`): `Just x` is `x`
itself, and `Nothing` a constant word with a number above those of any constructor. `Shape` is a
_tagged union_ (`Compiler.MonoOpt.TaggedUnions`), whose words hold the number of the constructor.
`Label ""` is the word of `""` with the number 1, so it differs from the word of `Nothing` only in
the number.

-}

-- CHECK: maybes: [Nothing,Just (Name ""),Just (Name ""),Just (Name "a"),Just (Label ""),Just (Label "a"),Just (Sizes []),Just (Sizes [1,2]),Just (On True),Just (On False),Just (Point { x = 1, y = 2 }),Just Away]
-- CHECK: maybesShown: ["-","J name ","J name ","J name a","J label ","J label a","J sizes 0","J sizes 3","J on","J off","J point 3","J away"]
-- CHECK: maybesEqual: ["=...........",".==.........",".==.........","...=........","....=.......",".....=......","......=.....",".......=....","........=...",".........=..","..........=.","...........="]
-- CHECK: opts: [None,Some (Name ""),Some (Name ""),Some (Name "a"),Some (Label ""),Some (Label "a"),Some (Sizes []),Some (Sizes [1,2]),Some (On True),Some (On False),Some (Point { x = 1, y = 2 }),Some Away]
-- CHECK: optsShown: ["-","S name ","S name ","S name a","S label ","S label a","S sizes 0","S sizes 3","S on","S off","S point 3","S away"]
-- CHECK: optsEqual: ["=...........",".==.........",".==.........","...=........","....=.......",".....=......","......=.....",".......=....","........=...",".........=..","..........=.","...........="]
-- CHECK: nested: [Nothing,Just Nothing,Just (Just Away),Just (Just (Name "")),Just (Just (Name "")),Just (Just (Label ""))]
-- CHECK: nestedShown: ["-","J -","J J gone","J J nameless","J J nameless","J J label "]
-- CHECK: nestedEqual: ["=.....",".=....","..=...","...==.","...==.",".....="]
-- CHECK: mixed: [Nothing,Just None,Just (Some Nothing),Just (Some (Just Away)),Just (Some (Just (Label "")))]
-- CHECK: mixedEqual: ["=....",".=...","..=..","...=.","....="]
-- CHECK: many: [Nothing,Just (M0 ""),Just M1,Just M38,Just (M39 ""),Just (M39 "x")]
-- CHECK: manyEqual: ["=.....",".=....","..=...","...=..","....=.",".....="]
-- CHECK: dict: [Just "-",Just "J name ",Just "J label ",Just "J away",Nothing]
-- CHECK: dictEqual: (True,False)
-- CHECK: records: True
-- CHECK: defaults: True
-- CHECK: member: (True,False,False)

import Dict exposing (Dict)
import Html exposing (text)


{-| A type of which every constructor has one field or none.
-}
type Shape
    = Name String
    | Label String
    | Sizes (List Int)
    | On Bool
    | Point { x : Int, y : Int }
    | Away


{-| A type of the shape of `Maybe`, with the constructor without fields first.
-}
type Opt a
    = None
    | Some a


{-| A type of 40 constructors.
-}
type Many
    = M0 String
    | M1
    | M2
    | M3
    | M4
    | M5
    | M6
    | M7
    | M8
    | M9
    | M10
    | M11
    | M12
    | M13
    | M14
    | M15
    | M16
    | M17
    | M18
    | M19
    | M20
    | M21
    | M22
    | M23
    | M24
    | M25
    | M26
    | M27
    | M28
    | M29
    | M30
    | M31
    | M32
    | M33
    | M34
    | M35
    | M36
    | M37
    | M38
    | M39 String


{-| Returns `""`, cut from a longer String.
-}
cut : String -> String
cut s =
    String.left 0 s


{-| The shapes that the test puts in other types.
-}
shapes : List Shape
shapes =
    [ Name "", Name (cut "abc"), Name "a", Label "", Label "a", Sizes [], Sizes [ 1, 2 ], On True, On False, Point { x = 1, y = 2 }, Away ]


{-| Returns a String that is different for each of `shapes` that is not equal to another.
-}
showShape : Shape -> String
showShape shape =
    case shape of
        Name s ->
            "name " ++ s

        Label s ->
            "label " ++ s

        Sizes xs ->
            "sizes " ++ String.fromInt (List.sum xs)

        On b ->
            if b then
                "on"

            else
                "off"

        Point p ->
            "point " ++ String.fromInt (p.x + p.y)

        Away ->
            "away"


{-| Returns `"-"` for `Nothing`, and otherwise what `show` returns for the content.
-}
showMaybe : (a -> String) -> Maybe a -> String
showMaybe show m =
    case m of
        Nothing ->
            "-"

        Just x ->
            "J " ++ show x


{-| Returns `"-"` for `None`, and otherwise what `show` returns for the content.
-}
showOpt : (a -> String) -> Opt a -> String
showOpt show o =
    case o of
        None ->
            "-"

        Some x ->
            "S " ++ show x


{-| Returns, for each element, the elements that are equal to it, as a row of `=` and `.`.
-}
table : List a -> List String
table xs =
    List.map (\x -> String.concat (List.map (\y -> if x == y then "=" else ".") xs)) xs


{-| Returns the content of a `Maybe (Maybe Shape)` without a function that takes any type.
-}
showNested : Maybe (Maybe Shape) -> String
showNested m =
    case m of
        Nothing ->
            "-"

        Just Nothing ->
            "J -"

        Just (Just Away) ->
            "J J gone"

        Just (Just (Name "")) ->
            "J J nameless"

        Just (Just shape) ->
            "J J " ++ showShape shape


main =
    let
        maybes : List (Maybe Shape)
        maybes =
            Nothing :: List.map Just shapes

        opts : List (Opt Shape)
        opts =
            None :: List.map Some shapes

        nested : List (Maybe (Maybe Shape))
        nested =
            [ Nothing, Just Nothing, Just (Just Away), Just (Just (Name "")), Just (Just (Name (cut "x"))), Just (Just (Label "")) ]

        mixed : List (Maybe (Opt (Maybe Shape)))
        mixed =
            [ Nothing, Just None, Just (Some Nothing), Just (Some (Just Away)), Just (Some (Just (Label ""))) ]

        many : List (Maybe Many)
        many =
            [ Nothing, Just (M0 ""), Just M1, Just M38, Just (M39 ""), Just (M39 "x") ]

        dict : Dict Int (Maybe Shape)
        dict =
            Dict.fromList (List.indexedMap Tuple.pair maybes)

        _ =
            Debug.log "maybes" maybes

        _ =
            Debug.log "maybesShown" (List.map (showMaybe showShape) maybes)

        _ =
            Debug.log "maybesEqual" (table maybes)

        _ =
            Debug.log "opts" opts

        _ =
            Debug.log "optsShown" (List.map (showOpt showShape) opts)

        _ =
            Debug.log "optsEqual" (table opts)

        _ =
            Debug.log "nested" nested

        _ =
            Debug.log "nestedShown" (List.map showNested nested)

        _ =
            Debug.log "nestedEqual" (table nested)

        _ =
            Debug.log "mixed" mixed

        _ =
            Debug.log "mixedEqual" (table mixed)

        _ =
            Debug.log "many" many

        _ =
            Debug.log "manyEqual" (table many)

        _ =
            Debug.log "dict" (List.map (\i -> Maybe.map (showMaybe showShape) (Dict.get i dict)) [ 0, 1, 4, 11, 12 ])

        _ =
            Debug.log "dictEqual" ( dict == Dict.map (\_ v -> v) dict, dict == Dict.insert 0 (Just (Name "")) dict )

        _ =
            Debug.log "records" (table (List.map (\m -> { held = m, n = 1 }) maybes) == table maybes)

        _ =
            Debug.log "defaults" (List.map (Maybe.withDefault Away) maybes == (Away :: shapes))

        _ =
            Debug.log "member" ( List.member (Just (Label "")) maybes, List.member (Just (Label "b")) maybes, List.member Nothing (List.drop 1 maybes) )
    in
    text "done"
