module Compiler.GenerateMlir.StableNamesLocalityTest exposing (suite)

{-| If adding a function to a module renamed the code of the others, output that did not otherwise
change could not be recognised and reused, although the program would still run correctly. These
tests compile two variants of a module to MLIR and compare the names in them. The naming rules are
those of `Compiler.IR.Mono.StableNames`; a _spec_ is one global at one type, and a spec symbol ends
in the hash of the spec's global and type.

There are three pairs of variants, and then one function with several edits. In each pair, the second variant defines one more function, before the
others, and its `testValue` calls that function too.

The first pair has local tail-recursive functions:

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

The second variant adds `g`, which has a local tail-recursive function `loop`, and has
`testValue y = f y + g y`. `f` is called first there on purpose: if both calls are inlined into
`testValue`, `go` is to be numbered before `loop`.

The second pair has closures:

    fs : Int -> List (Int -> Int)
    fs k =
        [ \x -> x + k, \x -> x * k ]

    testValue : Int -> Int
    testValue y =
        List.length (fs y)

The second variant adds `hs m = [ \z -> z - m ]`, and has
`testValue y = List.length (fs y) + List.length (hs y)`. `hs` is defined before `fs`, so that a
counter running over the whole module would shift the numbers of `fs`'s closures.

The third pair has types that a kernel call needs a type id for:

    dp : Int -> String
    dp n =
        Elm.Kernel.Debug.toString ( n, "a" )

    testValue : Int -> String
    testValue y =
        dp y

The second variant adds `dq m = Elm.Kernel.Debug.toString [ m ]`, at the type `List Int`, and has
`testValue y = dq y ++ dp y`. The new type is put first, so that ids given out in the order of first
use would shift.

The function with the edits is `k`:

    apply : (Int -> Int) -> Int -> Int
    apply h n =
        if n <= 0 then 0 else h n + apply h (n - 1)

    k : Int -> Int
    k n =
        let
            p i = i + n
            q i = i * n
        in
        apply (\x -> p (q x)) n

    testValue : Int -> Int
    testValue y =
        k y

What the tests establish, under `Config.default` where no setting is named:

  - "adding an unrelated function before f leaves f's tail symbols unchanged": the `_tail_` symbols
    other than `loop`'s are the same in both variants, and there is at least one.
  - "adding an unrelated function leaves the other spec symbols unchanged": every spec symbol of
    the first variant is one of the second, at least one is of `TestMod` (not `f`'s in particular,
    which inlining may remove), and a spec symbol that only the second has is `g`'s or that of a
    global the first has no spec of, such as one that only `g` reaches.
  - "adding an unrelated function leaves the other lambda symbols unchanged": the first variant
    has a `TestMod` closure, the `TestMod` closures of both variants are named
    `TestMod_<name>_$_<digits>_lambda_<digits>`, or end in a counter as
    `StableNames.lambdaSymbols` describes, and those of the first are all in the second.
  - "an edit of k leaves the symbols of apply unchanged": the specs of `apply`, of which there is
    at least one, have the same symbols when `p` is renamed, when `p` and `q` swap their names,
    when the call of `apply` is put in a `let`, and when `k` gets another parameter. This shows that
    the lambda in the key of `apply` is named without the names and types around it. When the call
    is moved into a local function, which is a part of the lambda's name, the symbols differ.
  - "adding an unrelated type leaves the other type keys unchanged": with `names.typeDescs` off, the
    first variant has an `arith.constant` marked `eco.type_key`, the marked values of both variants
    are at least 2^32, those of the first are all in the second, and the second has at least one
    more.
  - "names.typeDescs: adding an unrelated type changes no function and no other descriptor": the
    top-level ops of the first variant other than `testValue`'s spec are in the second with the
    same text. The first has an `eco.type_desc` and an `eco.type_id`, and the second has more
    descriptors. An op that only the second has is a descriptor, a spec of `testValue` or `dq`, or
    private. Neither variant contains `eco.type_table`, `type_keys` or `eco.type_key`.
  - "names.stable alone: adding an unrelated type changes the type table": with `names.typeDescs`
    off, the first variant has one `eco.type_table`, and the second's differs from it.
  - "names.stable off writes no type keys": with the switch off, the second variant of the third
    pair contains `eco.type_table` and neither `eco.type_key` nor `type_keys`.
  - "names.stable off keeps the legacy lambda symbol": with the switch off, each `TestMod` closure
    is `TestMod_lambda_<digits>`.
  - "names.stable off keeps the legacy tail symbol": with the switch off, each `_tail_` symbol of
    `go` ends in `_<digits>`, or in that and `$cap`, and has no other `$`.

Among what is not tested: the names of `VirtualDom.lazy` thunks and of hoisted constants.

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


{-| The tests listed in the module docstring.
-}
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
        , test "an edit of k leaves the symbols of apply unchanged" <|
            \_ ->
                let
                    applySymbols modul =
                        Pipeline.runToMlirWith Config.default modul
                            |> Result.map (.mlirOutput >> specSymbols >> Set.toList >> List.filter (String.startsWith "TestMod_apply_$_"))

                    base =
                        applySymbols (withK [] "p" "q" identity)
                in
                Expect.all
                    [ \_ -> Expect.equal (Ok False) (Result.map List.isEmpty base)
                    , \_ -> applySymbols (withK [] "z" "q" identity) |> Expect.equal base
                    , \_ -> applySymbols (withK [] "q" "p" identity) |> Expect.equal base
                    , \_ -> applySymbols (withK [] "p" "q" (\call -> letExpr [ define "r" [] call ] (varExpr "r"))) |> Expect.equal base
                    , \_ -> applySymbols (withK [ "m" ] "p" "q" identity) |> Expect.equal base
                    , \_ ->
                        applySymbols (withK [] "p" "q" (\call -> letExpr [ define "r" [ pVar "u" ] call ] (callExpr (varExpr "r") [ intExpr 0 ])))
                            |> Expect.notEqual base
                    ]
                    ()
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


{-| `Config.default` with `names.stable` and `names.typeDescs` off, so that names are numbered
over the whole run.
-}
namesOff : Config.EcoConfig
namesOff =
    let
        d =
            Config.default
    in
    { d | names = { stable = False, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, facts = Config.FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = Config.defaultCacheLimits } }


{-| `names.stable` on and `names.typeDescs` off: type keys and one type table.
-}
stableOnly : Config.EcoConfig
stableOnly =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, facts = Config.FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = Config.defaultCacheLimits } }


{-| `names.typeDescs` on, as it is by default; spelled out so that the test
does not depend on the default.
-}
typeDescsOn : Config.EcoConfig
typeDescsOn =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = True, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, facts = Config.FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = Config.defaultCacheLimits } }


{-| Returns the text of each top-level op of the module text `mlir`. An op starts on a line indented
by exactly two spaces, other than a closing `}` or a block label, and runs to the next such line or
the module's closing brace.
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


{-| Returns whether `sym`, which the caller knows to start with `_tail_go`, ends in `_` and digits
as the legacy name does. A final `$cap` is ignored, and any other `$` gives `False`.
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


{-| Returns the symbols of the `TestMod` closures defined in `mlir`: the `sym_name`s that start with
`TestMod_` and hold `_lambda_`, with a final `$cap` dropped.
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
`TestMod_<name>_$_<digits>_lambda_<digits>`, with `_` and digits after it for a copy, or
`TestMod_<name>_$_<digits>_lambda_w<digits>`.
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
                    String.startsWith "TestMod_" base && allDigits hash && (List.all allDigits (String.split "_" k) || (String.startsWith "w" k && allDigits (String.dropLeft 1 k)))

                _ ->
                    False

        _ ->
            False


{-| Returns the letters, digits, `_` and `$` that `s` starts with, looking at no more than 400
characters.
-}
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


{-| The type `Int`.
-}
int : Src.Type
int =
    tType "Int" []


{-| `f`, whose local tail-recursive function `go` adds `n` to a sum `n` times.
-}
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


{-| `g`, whose local tail-recursive function `loop` multiplies a product by `m`, `m` times.
-}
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


{-| The first variant of the first pair: `f`, and `testValue y = f y`.
-}
programA : Src.Module
programA =
    makeModuleWithTypedDefs "TestMod"
        [ f
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = callExpr (varExpr "f") [ varExpr "y" ] }
        ]


{-| The second variant of the first pair: `g`, `f`, and `testValue y = f y + g y`.
-}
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


{-| The type `Int -> Int`.
-}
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


{-| Returns the module with `apply` and `k` that the module docstring shows. `more` are the names of
more `Int` parameters of `k`, before its own, `p` and `q` the names of its local functions,
and `wrap` is applied to its call of `apply`.
-}
withK : List String -> String -> String -> (Src.Expr -> Src.Expr) -> Src.Module
withK more p q wrap =
    let
        local name op =
            define name [ pVar "i" ] (binopsExpr [ ( varExpr "i", op ) ] (varExpr "n"))
    in
    makeModuleWithTypedDefs "TestMod"
        [ { name = "apply"
          , args = [ pVar "h", pVar "n" ]
          , tipe = tLambda intToInt intToInt
          , body =
                ifExpr (binopsExpr [ ( varExpr "n", "<=" ) ] (intExpr 0))
                    (intExpr 0)
                    (binopsExpr [ ( callExpr (varExpr "h") [ varExpr "n" ], "+" ) ]
                        (callExpr (varExpr "apply") [ varExpr "h", binopsExpr [ ( varExpr "n", "-" ) ] (intExpr 1) ])
                    )
          }
        , { name = "k"
          , args = List.map pVar more ++ [ pVar "n" ]
          , tipe = List.foldl (\_ t -> tLambda int t) intToInt more
          , body =
                letExpr [ local p "+", local q "*" ]
                    (wrap (callExpr (varExpr "apply") [ lambdaExpr [ pVar "x" ] (callExpr (varExpr p) [ callExpr (varExpr q) [ varExpr "x" ] ]), varExpr "n" ]))
          }
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = intToInt
          , body = callExpr (varExpr "k") (List.map (\_ -> intExpr 1) more ++ [ varExpr "y" ])
          }
        ]


{-| `hs m = [ \z -> z - m ]`.
-}
hs : TypedDef
hs =
    { name = "hs"
    , args = [ pVar "m" ]
    , tipe = tLambda int (tType "List" [ intToInt ])
    , body = listExpr [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "-" ) ] (varExpr "m")) ]
    }


{-| Builds `List.length (name y)`.
-}
lengthOf : String -> Src.Expr
lengthOf name =
    callExpr (qualVarExpr "List" "length") [ callExpr (varExpr name) [ varExpr "y" ] ]


{-| The first variant of the second pair: `fs`, and `testValue y = List.length (fs y)`.
-}
lambdasA : Src.Module
lambdasA =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = lengthOf "fs" }
        ]


{-| The second variant of the second pair: `hs`, `fs`, and a `testValue` that adds the lengths of
both lists.
-}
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


{-| Returns the digits that `chars` starts with.
-}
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


{-| The type `String`.
-}
str : Src.Type
str =
    tType "String" []


{-| `dp n = Elm.Kernel.Debug.toString ( n, "a" )`.
-}
dp : TypedDef
dp =
    { name = "dp"
    , args = [ pVar "n" ]
    , tipe = tLambda int str
    , body = callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ tupleExpr (varExpr "n") (strExpr "a") ]
    }


{-| `dq m = Elm.Kernel.Debug.toString [ m ]`.
-}
dq : TypedDef
dq =
    { name = "dq"
    , args = [ pVar "m" ]
    , tipe = tLambda int str
    , body = callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ listExpr [ varExpr "m" ] ]
    }


{-| The first variant of the third pair: `dp`, and `testValue y = dp y`.
-}
typesA : Src.Module
typesA =
    makeModuleWithTypedDefs "TestMod"
        [ dp
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int str, body = callExpr (varExpr "dp") [ varExpr "y" ] }
        ]


{-| The second variant of the third pair: `dq`, `dp`, and `testValue y = dq y ++ dp y`.
-}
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
