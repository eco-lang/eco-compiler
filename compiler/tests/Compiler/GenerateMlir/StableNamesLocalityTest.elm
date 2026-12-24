module Compiler.GenerateMlir.StableNamesLocalityTest exposing (suite)

{-| Tests that the names code generation mints are local (NAME\_001): adding an
unrelated function to a module leaves the names minted for the other functions
unchanged.

So far this covers the specializations (`<Mod>_<name>_$_<H>`), the closures
(`<owner>_lambda_<k>`), the local tail-recursive functions (`_tail_`) and the
type keys written in function bodies (`2^32 + H(layout key)`, CGEN\_099). Two
variants of one module are compiled to MLIR with `Pipeline.runToMlirWith`:

    f : Int -> Int
    f n =
        let
            go i s =
                if i <= 0 then s else go (i - 1) (s + n)
        in
        go n 0

    testValue : Int -> Int
    testValue y =
        f y

and the same with `g`, which has a local tail-recursive function `loop` of its
own, defined before `f`, and `testValue y = f y + g y`. `f` is used first, so
`go` is minted before `loop` even when both are inlined into `testValue`.

A spec symbol ends in the hash of the spec's key, its global and its type, so
it does not change when another function is added, even though the new function
shifts every SpecId after it; and `testValue`'s symbol does not change although
its body does.

Closures are checked on a second pair of variants:

    fs : Int -> List (Int -> Int)
    fs k =
        [ \x -> x + k, \x -> x * k ]

    testValue : Int -> Int
    testValue y =
        List.length (fs y)

and the same with `hs m = [ \z -> z - m ]` defined before `fs`, and
`testValue y = List.length (fs y) + List.length (hs y)`. A closure is named
after the specialization whose final body holds it and its ordinal there, so
`hs`'s closure, minted first in the second variant, renames none of `fs`'s.

Type keys are checked on a third pair of variants:

    dp : Int -> String
    dp n =
        Debug.toString ( n, "a" )

    testValue : Int -> String
    testValue y =
        dp y

and the same with `dq m = Debug.toString [ m ]`, whose `List Int` the first
variant never registers, defined before `dp`, and `testValue y = dq y ++ dp y`.
With dense first-use ids the new type would shift the id of `( Int, String )`;
a type key depends only on its own type.

What the tests establish:

  - "adding an unrelated function before f leaves f's tail symbols unchanged":
    with `names.stable` on, the `_tail_` symbols other than `loop`'s are the
    same in both variants, and there is at least one.
  - "adding an unrelated function leaves the other spec symbols unchanged":
    with `names.stable` on, every spec symbol of the first variant is a spec
    symbol of the second, the first has one of `TestMod` (inlining may remove
    `f`'s), and every spec symbol only the second has is `g`'s
    (`TestMod_g_$_<H>`) or one of a global the first has no spec of (one only
    `g` reaches, such as `Basics_mul`): no spec of the first changed its
    symbol.
  - "adding an unrelated function leaves the other lambda symbols unchanged":
    with `names.stable` on, the first lambda variant has a `TestMod` closure,
    every one has the form `<owner>_lambda_<digits>` with `<owner>` a
    `TestMod` spec symbol (`TestMod_<name>_$_<digits>`), and each is a lambda
    symbol of the second variant too.
  - "adding an unrelated type leaves the other type keys unchanged": with
    `names.stable` on and `names.typeDescs` off, the first type variant has an `arith.constant` marked
    `eco.type_key`, every marked value is at least 2^32, and every one of the
    first variant is one of the second, which has at least one more.
  - "names.typeDescs: adding an unrelated type changes no function and no other
    descriptor": with `names.typeDescs` on (CGEN\_109), every top-level op
    of the first type variant other than `testValue`'s spec (the function the
    edit changes) is in the second variant with the same text: every function
    and every type descriptor; the first has at least one `eco.type_desc` and
    one `eco.type_id`, the second has more descriptors, every op it adds is a
    descriptor, a function (`dq`'s spec) or a declaration, and neither has an
    `eco.type_table`, `type_keys` or `eco.type_key`. Under `names.stable`
    alone (`names.typeDescs` off) the same edit changes the `eco.type_table`
    op (the ranks shift).
  - "names.stable off writes no type keys": with the switch off, the output
    has neither `eco.type_key` nor `type_keys`.
  - "names.stable off keeps the legacy tail symbol": with the switch off, each
    `_tail_` symbol of `go` is `_tail_<name>_<digits>`, optionally with `$cap`.
  - "names.stable off keeps the legacy lambda symbol": with the switch off,
    each `TestMod` closure is `TestMod_lambda_<digits>`.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , define
        , ifExpr
        , intExpr
        , lambdaExpr
        , letExpr
        , listExpr
        , makeModuleWithTypedDefs
        , pVar
        , qualVarExpr
        , strExpr
        , tLambda
        , tType
        , tupleExpr
        , varExpr
        )
import Compiler.Config as Config
import Compiler.IR.Source as Src
import Expect
import Set
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


suite : Test
suite =
    describe "Compiler.GenerateMlir stable names: locality"
        [ test "adding an unrelated function before f leaves f's tail symbols unchanged" <|
            \_ ->
                case ( Pipeline.runToMlirWith Config.default programA, Pipeline.runToMlirWith Config.default programB ) of
                    ( Ok a, Ok b ) ->
                        let
                            tailsA =
                                tailSymbols a.mlirOutput

                            tailsB =
                                tailSymbols b.mlirOutput
                                    |> List.filter (\s -> not (String.startsWith "_tail_loop" s))
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] tailsA
                            , \_ -> Expect.equal tailsA tailsB
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "adding an unrelated function leaves the other spec symbols unchanged" <|
            \_ ->
                case ( Pipeline.runToMlirWith Config.default programA, Pipeline.runToMlirWith Config.default programB ) of
                    ( Ok a, Ok b ) ->
                        let
                            specsA =
                                specSymbols a.mlirOutput

                            specsB =
                                specSymbols b.mlirOutput

                            basesA =
                                Set.map specBase specsA
                        in
                        Expect.all
                            [ \_ -> Expect.equal [] (List.filter (\sym -> not (Set.member sym specsB)) (Set.toList specsA))
                            , \_ -> Expect.equal True (List.any (String.startsWith "TestMod_") (Set.toList specsA))
                            , \_ ->
                                Expect.equal []
                                    (List.filter
                                        (\sym -> Set.member (specBase sym) basesA && not (String.startsWith "TestMod_g_$_" sym))
                                        (Set.toList (Set.diff specsB specsA))
                                    )
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "adding an unrelated function leaves the other lambda symbols unchanged" <|
            \_ ->
                case ( Pipeline.runToMlirWith Config.default lambdasA, Pipeline.runToMlirWith Config.default lambdasB ) of
                    ( Ok a, Ok b ) ->
                        let
                            lambdasOfA =
                                lambdaSymbols a.mlirOutput

                            lambdasOfB =
                                lambdaSymbols b.mlirOutput
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] (Set.toList lambdasOfA)
                            , \_ -> Expect.equal [] (List.filter (not << isStableLambda) (Set.toList (Set.union lambdasOfA lambdasOfB)))
                            , \_ -> Expect.equal [] (Set.toList (Set.diff lambdasOfA lambdasOfB))
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "adding an unrelated type leaves the other type keys unchanged" <|
            \_ ->
                case ( Pipeline.runToMlirWith stableOnly typesA, Pipeline.runToMlirWith stableOnly typesB ) of
                    ( Ok a, Ok b ) ->
                        let
                            keysA =
                                typeKeyConstants a.mlirOutput

                            keysB =
                                typeKeyConstants b.mlirOutput
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] (Set.toList keysA)
                            , \_ -> Expect.equal [] (List.filter (\k -> k < 4294967296) (Set.toList (Set.union keysA keysB)))
                            , \_ -> Expect.equal [] (Set.toList (Set.diff keysA keysB))
                            , \_ -> Expect.notEqual [] (Set.toList (Set.diff keysB keysA))
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "names.typeDescs: adding an unrelated type changes no function and no other descriptor" <|
            \_ ->
                case ( Pipeline.runToMlirWith typeDescsOn typesA, Pipeline.runToMlirWith typeDescsOn typesB ) of
                    ( Ok a, Ok b ) ->
                        let
                            opsA =
                                topLevelOps a.mlirOutput

                            opsB =
                                topLevelOps b.mlirOutput

                            textsB =
                                Set.fromList opsB

                            textsA =
                                Set.fromList opsA

                            edited text =
                                String.contains "sym_name = \"TestMod_testValue_$_" text

                            isDesc =
                                String.contains "\"eco.type_desc\""

                            descCount =
                                List.length << List.filter isDesc
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual 0 (descCount opsA)
                            , \_ -> Expect.equal True (String.contains "\"eco.type_id\"" a.mlirOutput)
                            , \_ -> Expect.equal [] (List.filter (\t -> not (edited t) && not (Set.member t textsB)) opsA)
                            , \_ -> Expect.equal True (descCount opsB > descCount opsA)
                            , \_ ->
                                Expect.equal []
                                    (List.filter
                                        (\t ->
                                            not (Set.member t textsA)
                                                && not (isDesc t)
                                                && not (edited t)
                                                && not (String.contains "sym_name = \"TestMod_dq_$_" t)
                                                && not (String.contains "sym_visibility = \"private\"" t)
                                        )
                                        opsB
                                    )
                            , \_ ->
                                Expect.equal [ False, False, False ]
                                    (List.map (\marker -> String.contains marker (a.mlirOutput ++ b.mlirOutput))
                                        [ "eco.type_table", "type_keys", "eco.type_key" ]
                                    )
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "names.stable alone: adding an unrelated type changes the type table" <|
            \_ ->
                case ( Pipeline.runToMlirWith stableOnly typesA, Pipeline.runToMlirWith stableOnly typesB ) of
                    ( Ok a, Ok b ) ->
                        let
                            tableOf m =
                                List.filter (String.contains "\"eco.type_table\"") (topLevelOps m)
                        in
                        Expect.all
                            [ \_ -> Expect.equal 1 (List.length (tableOf a.mlirOutput))
                            , \_ -> Expect.notEqual (tableOf a.mlirOutput) (tableOf b.mlirOutput)
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first variant failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second variant failed: " ++ msg)
        , test "names.stable off writes no type keys" <|
            \_ ->
                case Pipeline.runToMlirWith namesOff typesB of
                    Ok b ->
                        Expect.all
                            [ \m -> Expect.equal False (String.contains "eco.type_key" m)
                            , \m -> Expect.equal False (String.contains "type_keys" m)
                            , \m -> Expect.equal True (String.contains "eco.type_table" m)
                            ]
                            b.mlirOutput

                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)
        , test "names.stable off keeps the legacy lambda symbol" <|
            \_ ->
                case Pipeline.runToMlirWith namesOff lambdasA of
                    Ok a ->
                        let
                            lambdas =
                                Set.toList (lambdaSymbols a.mlirOutput)
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] lambdas
                            , \_ ->
                                Expect.equal []
                                    (List.filter
                                        (\sym ->
                                            let
                                                rest =
                                                    String.dropLeft (String.length "TestMod_lambda_") sym
                                            in
                                            not (String.startsWith "TestMod_lambda_" sym && rest /= "" && String.all Char.isDigit rest)
                                        )
                                        lambdas
                                    )
                            ]
                            ()

                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)
        , test "names.stable off keeps the legacy tail symbol" <|
            \_ ->
                case Pipeline.runToMlirWith namesOff programA of
                    Ok a ->
                        let
                            goTails =
                                tailSymbols a.mlirOutput
                                    |> List.filter (String.startsWith "_tail_go")
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] goTails
                            , \_ -> Expect.equal [] (List.filter (not << isLegacyGoTail) goTails)
                            ]
                            ()

                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)
        ]


namesOff : Config.EcoConfig
namesOff =
    let
        d =
            Config.default
    in
    { d | names = { stable = False, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff } }


{-| `names.stable` on and `names.typeDescs` off: type keys and one type table.
-}
stableOnly : Config.EcoConfig
stableOnly =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff } }


{-| `names.typeDescs` on, as it is by default; spelled out so that the test
does not depend on the default.
-}
typeDescsOn : Config.EcoConfig
typeDescsOn =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = True, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff } }


{-| The text of each top-level op of the module text `mlir`: each starts on a
line indented by exactly two spaces and runs to the next such line (or the
module's closing brace).
-}
topLevelOps : String -> List String
topLevelOps mlir =
    let
        isStart line =
            String.startsWith "  " line && not (String.startsWith "   " line) && not (String.startsWith "  }" line) && not (String.startsWith "  ^" line)

        step line ( current, acc ) =
            if isStart line then
                ( [ line ], flush current acc )

            else if line == "}" then
                ( [], flush current acc )

            else
                ( if List.isEmpty current then
                    []

                  else
                    line :: current
                , acc
                )

        flush current acc =
            if List.isEmpty current then
                acc

            else
                String.join "\n" (List.reverse current) :: acc
    in
    String.lines mlir
        |> List.foldl step ( [], [] )
        |> (\( current, acc ) -> flush current acc)
        |> List.reverse


{-| Whether `sym` has the legacy form `_tail_<name>_<digits>`, optionally
followed by `$cap`: no `$` other than that suffix, and digits after the last `_`.
-}
isLegacyGoTail : String -> Bool
isLegacyGoTail sym =
    let
        body =
            if String.endsWith "$cap" sym then
                String.dropRight 4 sym

            else
                sym

        lastPart =
            String.split "_" body |> List.reverse |> List.head |> Maybe.withDefault ""
    in
    not (String.contains "$" body) && lastPart /= "" && String.all Char.isDigit lastPart


{-| The distinct `_tail_` symbols in `mlir`, sorted.
-}
tailSymbols : String -> List String
tailSymbols mlir =
    String.indexes "_tail_" mlir
        |> List.map (\i -> takeIdent (String.dropLeft i mlir))
        |> Set.fromList
        |> Set.toList


{-| The spec symbols defined in `mlir`: the `sym_name`s holding `_$_` that are
not lambdas (`_lambda_`), local functions (`_tail_`, `_lazy`) or workers (a
`$` suffix such as `$cap` or `$sret`).
-}
specSymbols : String -> Set.Set String
specSymbols mlir =
    String.indexes "sym_name = \"" mlir
        |> List.map (\i -> takeIdent (String.dropLeft (i + 12) mlir))
        |> List.filter
            (\sym ->
                String.contains "_$_" sym
                    && not (String.contains "_lambda_" sym)
                    && not (String.startsWith "_tail_" sym)
                    && not (String.startsWith "_lazy" sym)
                    && not (String.contains "$" (String.replace "_$_" "" sym))
            )
        |> Set.fromList


{-| The `TestMod` closures defined in `mlir`: the `sym_name`s starting with
`TestMod_` that hold `_lambda_`, without a `$cap` suffix.
-}
lambdaSymbols : String -> Set.Set String
lambdaSymbols mlir =
    String.indexes "sym_name = \"" mlir
        |> List.map (\i -> takeIdent (String.dropLeft (i + 12) mlir))
        |> List.filter (\sym -> String.startsWith "TestMod_" sym && String.contains "_lambda_" sym)
        |> List.map
            (\sym ->
                if String.endsWith "$cap" sym then
                    String.dropRight 4 sym

                else
                    sym
            )
        |> Set.fromList


{-| Whether `sym` is a stable lambda symbol of a `TestMod` spec:
`TestMod_<name>_$_<digits>_lambda_<digits>`.
-}
isStableLambda : String -> Bool
isStableLambda sym =
    let
        allDigits part =
            part /= "" && String.all Char.isDigit part
    in
    case String.split "_lambda_" sym of
        [ owner, k ] ->
            case String.split "_$_" owner of
                [ base, hash ] ->
                    String.startsWith "TestMod_" base && allDigits hash && allDigits k

                _ ->
                    False

        _ ->
            False


takeIdent : String -> String
takeIdent s =
    let
        go chars acc =
            case chars of
                c :: rest ->
                    if Char.isAlphaNum c || c == '_' || c == '$' then
                        go rest (c :: acc)

                    else
                        acc

                [] ->
                    acc
    in
    String.fromList (List.reverse (go (String.toList (String.left 400 s)) []))


int : Src.Type
int =
    tType "Int" []


f : TypedDef
f =
    { name = "f"
    , args = [ pVar "n" ]
    , tipe = tLambda int int
    , body =
        letExpr
            [ define "go"
                [ pVar "i", pVar "s" ]
                (ifExpr (binopsExpr [ ( varExpr "i", "<=" ) ] (intExpr 0))
                    (varExpr "s")
                    (callExpr (varExpr "go")
                        [ binopsExpr [ ( varExpr "i", "-" ) ] (intExpr 1)
                        , binopsExpr [ ( varExpr "s", "+" ) ] (varExpr "n")
                        ]
                    )
                )
            ]
            (callExpr (varExpr "go") [ varExpr "n", intExpr 0 ])
    }


g : TypedDef
g =
    { name = "g"
    , args = [ pVar "m" ]
    , tipe = tLambda int int
    , body =
        letExpr
            [ define "loop"
                [ pVar "j", pVar "t" ]
                (ifExpr (binopsExpr [ ( varExpr "j", "<=" ) ] (intExpr 0))
                    (varExpr "t")
                    (callExpr (varExpr "loop")
                        [ binopsExpr [ ( varExpr "j", "-" ) ] (intExpr 1)
                        , binopsExpr [ ( varExpr "t", "*" ) ] (varExpr "m")
                        ]
                    )
                )
            ]
            (callExpr (varExpr "loop") [ varExpr "m", intExpr 1 ])
    }


programA : Src.Module
programA =
    makeModuleWithTypedDefs "TestMod"
        [ f
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = callExpr (varExpr "f") [ varExpr "y" ] }
        ]


programB : Src.Module
programB =
    makeModuleWithTypedDefs "TestMod"
        [ g
        , f
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = binopsExpr [ ( callExpr (varExpr "f") [ varExpr "y" ], "+" ) ] (callExpr (varExpr "g") [ varExpr "y" ])
          }
        ]


intToInt : Src.Type
intToInt =
    tLambda int int


{-| `fs k = [ \x -> x + k, \x -> x * k ]`.
-}
fs : TypedDef
fs =
    { name = "fs"
    , args = [ pVar "k" ]
    , tipe = tLambda int (tType "List" [ intToInt ])
    , body =
        listExpr
            [ lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "k"))
            , lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "*" ) ] (varExpr "k"))
            ]
    }


{-| `hs m = [ \z -> z - m ]`.
-}
hs : TypedDef
hs =
    { name = "hs"
    , args = [ pVar "m" ]
    , tipe = tLambda int (tType "List" [ intToInt ])
    , body = listExpr [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "-" ) ] (varExpr "m")) ]
    }


lengthOf : String -> Src.Expr
lengthOf name =
    callExpr (qualVarExpr "List" "length") [ callExpr (varExpr name) [ varExpr "y" ] ]


lambdasA : Src.Module
lambdasA =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = lengthOf "fs" }
        ]


lambdasB : Src.Module
lambdasB =
    makeModuleWithTypedDefs "TestMod"
        [ hs
        , fs
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = binopsExpr [ ( lengthOf "fs", "+" ) ] (lengthOf "hs")
          }
        ]


{-| The values of the `arith.constant`s marked `eco.type_key` in `mlir`: the
number after `value = ` on each line holding the marker.
-}
typeKeyConstants : String -> Set.Set Int
typeKeyConstants mlir =
    String.lines mlir
        |> List.filter (String.contains "eco.type_key")
        |> List.filterMap
            (\line ->
                case String.indexes "value = " line of
                    i :: _ ->
                        String.dropLeft (i + 8) line
                            |> String.toList
                            |> takeWhileDigit
                            |> String.fromList
                            |> String.toInt

                    [] ->
                        Nothing
            )
        |> Set.fromList


takeWhileDigit : List Char -> List Char
takeWhileDigit chars =
    case chars of
        c :: rest ->
            if Char.isDigit c then
                c :: takeWhileDigit rest

            else
                []

        [] ->
            []


str : Src.Type
str =
    tType "String" []


{-| `dp n = Debug.toString ( n, "a" )`.
-}
dp : TypedDef
dp =
    { name = "dp"
    , args = [ pVar "n" ]
    , tipe = tLambda int str
    , body = callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ tupleExpr (varExpr "n") (strExpr "a") ]
    }


{-| `dq m = Debug.toString [ m ]`.
-}
dq : TypedDef
dq =
    { name = "dq"
    , args = [ pVar "m" ]
    , tipe = tLambda int str
    , body = callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ listExpr [ varExpr "m" ] ]
    }


typesA : Src.Module
typesA =
    makeModuleWithTypedDefs "TestMod"
        [ dp
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int str, body = callExpr (varExpr "dp") [ varExpr "y" ] }
        ]


typesB : Src.Module
typesB =
    makeModuleWithTypedDefs "TestMod"
        [ dq
        , dp
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int str
          , body = binopsExpr [ ( callExpr (varExpr "dq") [ varExpr "y" ], "++" ) ] (callExpr (varExpr "dp") [ varExpr "y" ])
          }
        ]


{-| A spec symbol without its `_$_<H>` suffix: the sanitized global.
-}
specBase : String -> String
specBase sym =
    List.head (String.split "_$_" sym) |> Maybe.withDefault sym
