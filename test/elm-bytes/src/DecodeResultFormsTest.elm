module DecodeResultFormsTest exposing (main)

{-| `Bytes.decode` returns a `Maybe` of any type, and the compiler holds some of those types without the `Just`. Each decode
here is of a type with another form, some by a decoder that the compiler turns into direct reads and some by the kernel, and
each result is shown and, where that can differ, read by a `case`.
-}

-- CHECK: string: [Just "ab",Just "",Nothing]
-- CHECK: string read: ["<ab>","<>","-"]
-- CHECK: record: [Just { a = "a", b = Just "b" },Nothing]
-- CHECK: record by the kernel: [Just { a = "a", b = Nothing },Nothing]
-- CHECK: nested: [Just (Just "a"),Just Nothing,Nothing]
-- CHECK: nested read: ["just just a","just nothing","nothing"]
-- CHECK: int: [Just 97,Nothing]
-- CHECK: maybe int: [Just (Just 97),Just Nothing,Nothing]
-- CHECK: shape: [Just (Circle "a"),Just (Square "b"),Just Dot,Nothing]
-- CHECK: shape read: ["circle a","square b","dot","none"]
-- CHECK: list: [Just [97,98],Just [],Nothing]
-- CHECK: bool: [Just True,Just False,Nothing]
-- CHECK: float: Just 1.5
-- CHECK: wrapped: [Just (Wrapped "a"),Just (Wrapped ""),Nothing]
-- CHECK: failed: Nothing
-- CHECK: in a generic function: (Just "a",Just { a = "a", b = Nothing })

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


type Shape
    = Circle String
    | Square String
    | Dot


type Wrapped
    = Wrapped String


type alias Rec =
    { a : String, b : Maybe String }


bytes : String -> Bytes
bytes s =
    E.encode (E.string s)


show : Maybe String -> String
show m =
    case m of
        Just s ->
            "<" ++ s ++ ">"

        Nothing ->
            "-"


showNested : Maybe (Maybe String) -> String
showNested m =
    case m of
        Just (Just s) ->
            "just just " ++ s

        Just Nothing ->
            "just nothing"

        Nothing ->
            "nothing"


showShape : Maybe Shape -> String
showShape m =
    case m of
        Just (Circle s) ->
            "circle " ++ s

        Just (Square s) ->
            "square " ++ s

        Just Dot ->
            "dot"

        Nothing ->
            "none"


{-| Decodes a first byte `n` and then a value of the kind that `kinds` has at `n`.
-}
tagged : List (D.Decoder a) -> D.Decoder a
tagged kinds =
    D.unsignedInt8
        |> D.andThen (\n -> List.head (List.drop n kinds) |> Maybe.withDefault D.fail)


maybeString : D.Decoder (Maybe String)
maybeString =
    tagged [ D.succeed Nothing, D.map Just (D.string 1) ]


maybeInt : D.Decoder (Maybe Int)
maybeInt =
    tagged [ D.succeed Nothing, D.map Just D.unsignedInt8 ]


shape : D.Decoder Shape
shape =
    tagged [ D.succeed Dot, D.map Circle (D.string 1), D.map Square (D.string 1) ]


bool : D.Decoder Bool
bool =
    tagged [ D.succeed False, D.succeed True ]


list : D.Decoder (List Int)
list =
    D.unsignedInt8 |> D.andThen (\n -> D.loop ( n, [] ) listStep)


listStep : ( Int, List Int ) -> D.Decoder (D.Step ( Int, List Int ) (List Int))
listStep ( n, xs ) =
    if n <= 0 then
        D.succeed (D.Done (List.reverse xs))

    else
        D.map (\x -> D.Loop ( n - 1, x :: xs )) D.unsignedInt8


{-| Runs a decoder on the byte `n` followed by the text `s`.
-}
run : D.Decoder a -> ( Int, String ) -> Maybe a
run decoder ( n, s ) =
    D.decode decoder (E.encode (E.sequence [ E.unsignedInt8 n, E.string s ]))


both : D.Decoder a -> D.Decoder b -> Bytes -> ( Maybe a, Maybe b )
both x y b =
    ( D.decode x b, D.decode y b )


fused : D.Decoder Rec
fused =
    D.map2 (\a b -> Rec a (Just b)) (D.string 1) (D.string 1)


byTheKernel : D.Decoder Rec
byTheKernel =
    D.string 1 |> D.andThen (\a -> D.succeed (Rec a Nothing))


main =
    let
        strings =
            [ D.decode (D.string 2) (bytes "abc"), D.decode (D.string 0) (bytes "abc"), D.decode (D.string 4) (bytes "abc") ]

        _ =
            Debug.log "string" strings

        _ =
            Debug.log "string read" (List.map show strings)

        _ =
            Debug.log "record" [ D.decode fused (bytes "ab"), D.decode fused (bytes "a") ]

        _ =
            Debug.log "record by the kernel" [ D.decode byTheKernel (bytes "ab"), D.decode byTheKernel (bytes "") ]

        nested =
            List.map (run maybeString) [ ( 1, "a" ), ( 0, "" ), ( 7, "" ) ]

        _ =
            Debug.log "nested" nested

        _ =
            Debug.log "nested read" (List.map showNested nested)

        _ =
            Debug.log "int" [ D.decode D.unsignedInt8 (bytes "a"), D.decode D.unsignedInt8 (bytes "") ]

        _ =
            Debug.log "maybe int" (List.map (run maybeInt) [ ( 1, "a" ), ( 0, "" ), ( 7, "" ) ])

        shapes =
            List.map (run shape) [ ( 1, "a" ), ( 2, "b" ), ( 0, "" ), ( 7, "" ) ]

        _ =
            Debug.log "shape" shapes

        _ =
            Debug.log "shape read" (List.map showShape shapes)

        _ =
            Debug.log "list" (List.map (run list) [ ( 2, "ab" ), ( 0, "" ), ( 9, "a" ) ])

        _ =
            Debug.log "bool" (List.map (run bool) [ ( 1, "" ), ( 0, "" ), ( 7, "" ) ])

        _ =
            Debug.log "float" (D.decode (D.float64 Bytes.LE) (E.encode (E.float64 Bytes.LE 1.5)))

        _ =
            Debug.log "wrapped" (List.map (\n -> D.decode (D.map Wrapped (D.string n)) (bytes "a")) [ 1, 0, 2 ])

        _ =
            Debug.log "failed" (D.decode (D.fail |> D.map (\s -> s ++ "x")) (bytes "a"))

        _ =
            Debug.log "in a generic function" (both (D.string 1) byTheKernel (bytes "a"))
    in
    text "done"
