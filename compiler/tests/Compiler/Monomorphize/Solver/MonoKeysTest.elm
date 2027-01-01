module Compiler.Monomorphize.Solver.MonoKeysTest exposing (suite)

{-| Tests of the experimental stable monomorphization keys, which `names.monoKeys`
turns on (`Compiler.Monomorphize.Solver.MonoKeys`), and of the two-lane hash they are
made of, `Wide` in `Compiler.Core.StableHash`. The keys are for recognising the
same definition, specialization (_spec_) or lambda-set member in two builds. They
change nothing that is emitted, so a key that took in a number of the run, or a
source position, would go unnoticed without these tests.

A definition's key is its _body hash_. A spec has a _filing key_, made from its
global and the type it was created at, and a _record hash_, made from its
translated node.

What the tests establish:

  - "wide hash": the hash gives the numbers written here, which were computed
    outside Elm by a transcription of its four parts. They cover the empty
    state, the empty string, a name, a string with a character above U+FFFF
    (hashed by code point), the integers -5 and 5, and `"ab"`, `"c"` against
    `"a"`, `"bc"`. Four of the hashes are checked to be in [0, 2^52).
  - "census": on a program with lambdas, the graph's `nameCensus` counts no
    collision, no fallback and no member cycle, at least one definition, member
    and record, and no fewer specs than records.
  - "requires stable names": `names.monoKeys` with `names.stable` off is an
    error that names `names.stable`.
  - "dump": the dump has as many definitions, and as many specs, as the census
    counts definitions and records.
  - "definition hash ignores other definitions": adding a definition (with a
    lambda) before `fs` leaves `fs`'s body hash and position hash as they were,
    though `fs`'s lambdas and type variables get other run-wide ids. (Programs
    built by `SourceBuilder` have no regions, so this does not test regions.)
  - "filing keys survive an unrelated edit": after the same edit, the filing key
    of every spec dumped for the first program is still there, including those of
    `fs`, whose lambdas got new run-wide ids.
  - "record hash survives an unrelated edit": `fs`'s specs keep their filing keys
    and record hashes when another definition is added after `fs`.
  - "keys ignore source positions": a program parsed from text, and the same text
    with its positions moved by `shiftPositions`, give the same body hashes,
    filing keys and record hashes, though the position hashes in the dump differ
    (so the positions did move).

Among what is not tested: the member keys in the dump, and record hashes when
the added definition comes before `fs`.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , intExpr
        , lambdaExpr
        , listExpr
        , makeModuleWithTypedDefs
        , pVar
        , qualVarExpr
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Config as Config
import Compiler.Core.StableHash as SH
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.Solver.MonoKeys"
        [ wideHash
        , test "census" <|
            \_ ->
                case Pipeline.runSolverMonoKeys keysOn lambdasA of
                    Err err ->
                        Expect.fail err

                    Ok ( Mono.MonoGraph g, _ ) ->
                        let
                            get k =
                                Dict.get k g.nameCensus |> Maybe.withDefault -1
                        in
                        Expect.all
                            [ \_ -> ( get "mkCollisions", get "mkFallbacks", get "mkMemberCycles" ) |> Expect.equal ( 0, 0, 0 )
                            , \_ -> get "mkDefFallbacks" |> Expect.equal 0
                            , \_ -> get "mkDefs" |> Expect.greaterThan 0
                            , \_ -> get "mkSpecs" |> Expect.atLeast (get "mkRecords")
                            , \_ -> get "mkRecords" |> Expect.greaterThan 0
                            , \_ -> get "mkMembers" |> Expect.greaterThan 0
                            ]
                            ()
        , test "requires stable names" <|
            \_ ->
                case Pipeline.runSolverMonoKeys { keysOn | stable = False } lambdasA of
                    Err err ->
                        String.contains "names.stable" err |> Expect.equal True

                    Ok _ ->
                        Expect.fail "names.monoKeys without names.stable was accepted"
        , test "dump" <|
            \_ ->
                case ( dumpOf lambdasA, Pipeline.runSolverMonoKeys keysOn lambdasA ) of
                    ( Ok d, Ok ( Mono.MonoGraph g, _ ) ) ->
                        ( Dict.size d.defs, Dict.size d.specs )
                            |> Expect.equal
                                ( Dict.get "mkDefs" g.nameCensus |> Maybe.withDefault -1
                                , Dict.get "mkRecords" g.nameCensus |> Maybe.withDefault -1
                                )

                    _ ->
                        Expect.fail "no dump"
        , test "definition hash ignores other definitions" <|
            \_ ->
                case ( dumpOf lambdasA, dumpOf lambdasB ) of
                    ( Ok a, Ok b ) ->
                        let
                            fsOf d =
                                Dict.get "eco/example/TestMod.fs" d.defs
                        in
                        case ( fsOf a, fsOf b ) of
                            ( Just ( ra, pa ), Just ( rb, pb ) ) ->
                                ( rb, pb ) |> Expect.equal ( ra, pa )

                            _ ->
                                Expect.fail "fs not dumped"

                    _ ->
                        Expect.fail "no dump"
        , test "filing keys survive an unrelated edit" <|
            \_ ->
                case ( dumpOf lambdasA, dumpOf lambdasB ) of
                    ( Ok a, Ok b ) ->
                        let
                            keys d =
                                Dict.values d.specs |> List.map (\r -> r.global ++ " " ++ r.key) |> Set.fromList
                        in
                        Set.diff (keys a) (keys b) |> Set.toList |> Expect.equal []

                    _ ->
                        Expect.fail "no dump"
        , test "record hash survives an unrelated edit" <|
            \_ ->
                case ( dumpOf lambdasA, dumpOf lambdasC ) of
                    ( Ok a, Ok c ) ->
                        let
                            fsRecords d =
                                Dict.values d.specs
                                    |> List.filter (\r -> r.global == "eco/example/TestMod.fs")
                                    |> List.map (\r -> ( r.key, r.hash ))
                        in
                        Expect.all
                            [ \_ -> fsRecords c |> Expect.equal (fsRecords a)
                            , \_ -> fsRecords a |> List.isEmpty |> Expect.equal False
                            ]
                            ()

                    _ ->
                        Expect.fail "no dump"
        , test "keys ignore source positions" <|
            \_ ->
                case ( parseSource positionsSource |> Result.andThen dumpOf, parseSource (shiftPositions positionsSource) |> Result.andThen dumpOf ) of
                    ( Ok a, Ok b ) ->
                        let
                            hashes d =
                                Dict.map (\_ ( h, _ ) -> h) d.defs

                            positions d =
                                Dict.map (\_ ( _, p ) -> p) d.defs

                            records d =
                                Dict.map (\_ r -> r.hash) d.specs
                        in
                        Expect.all
                            [ \_ -> hashes b |> Expect.equal (hashes a)
                            , \_ -> records b |> Expect.equal (records a)
                            , \_ -> Dict.keys b.specs |> Expect.equal (Dict.keys a.specs)
                            , \_ -> Dict.size a.specs |> Expect.greaterThan 3
                            , \_ -> (positions a == positions b) |> Expect.equal False
                            ]
                            ()

                    ( Err e, _ ) ->
                        Expect.fail e

                    ( _, Err e ) ->
                        Expect.fail e
        ]


{-| Parses a test program from text, as a module of elm/core so that the test
interfaces resolve its imports: such a module gets no default imports, and the
test interfaces lack some of those.
-}
parseSource : String -> Result String Src.Module
parseSource text =
    Parse.fromByteString (Parse.Package Pkg.core) text
        |> Result.mapError (\_ -> "fixture does not parse")


{-| Returns `text` with comment and blank lines inserted after its first line and
every indented line indented four more columns. Everything after the header moves
down, and what is on an indented line moves right too; the program stays the same.
-}
shiftPositions : String -> String
shiftPositions text =
    case String.lines text of
        header :: rest ->
            String.join "\n"
                (header
                    :: "-- An edit above every definition."
                    :: ""
                    :: "{- It moves them all. -}"
                    :: ""
                    :: List.map
                        (\line ->
                            if String.startsWith " " line then
                                "    " ++ line

                            else
                                line
                        )
                        rest
                )

        [] ->
            text


{-| A program with records, lambdas (one capturing), a case, a tuple, a
let-bound function and calls of `List` functions, chosen as forms that carry
regions through monomorphization.
-}
positionsSource : String
positionsSource =
    """module Test exposing (..)

import Basics exposing (..)
import List
import Maybe exposing (Maybe(..))


type alias Point =
    { x : Int, y : Int }


move : Int -> Point -> Point
move d p =
    { p | x = p.x + d }


scale : Int -> List Int -> List Int
scale k xs =
    List.map (\\x -> x * k) xs


pick : Maybe Int -> Int
pick m =
    case m of
        Just n ->
            n

        Nothing ->
            0


pair : Int -> ( Int, Int )
pair n =
    let
        f a =
            a + n
    in
    ( f 1, f 2 )


testValue : Int
testValue =
    let
        p =
            move 3 { x = 1, y = 2 }

        ( a, b ) =
            pair p.x
    in
    List.length (scale a [ 1, 2, b ]) + pick (Just p.y) + List.foldl (+) 0 (List.map .x [ p ])
"""


{-| The tests of the two-lane hash, `StableHash.Wide`, against numbers computed
outside Elm.
-}
wideHash : Test
wideHash =
    let
        fin =
            SH.finishW

        str s =
            SH.stringW s SH.initW
    in
    describe "wide hash"
        [ test "init" <| \_ -> fin SH.initW |> Expect.equal ( 67108871, 201326603 )
        , test "empty string" <| \_ -> fin (str "") |> Expect.equal ( 1266664509559682, 2674013355671696 )
        , test "name" <| \_ -> fin (str "Basics.add") |> Expect.equal ( 3640964581204485, 2202162041291545 )
        , test "astral characters" <| \_ -> fin (str "\u{03BB}\u{1F600}") |> Expect.equal ( 26753857822026, 4272006533478361 )
        , test "integers" <|
            \_ ->
                ( fin (SH.intW -5 SH.initW), fin (SH.intW 5 SH.initW) )
                    |> Expect.equal ( ( 2998925506634213, 2910286266094531 ), ( 1125927287542662, 2533276133654676 ) )
        , test "separator" <|
            \_ ->
                ( fin (SH.stringW "c" (str "ab")), fin (SH.stringW "bc" (str "a")) )
                    |> Expect.equal ( ( 636464680764311, 1069311514330153 ), ( 1495471607532671, 160692732160686 ) )
        , test "range" <|
            \_ ->
                [ fin SH.initW, fin (str ""), fin (str "Basics.add"), fin (SH.intW -5 SH.initW) ]
                    |> List.all (\( a, b ) -> a >= 0 && a < 4503599627370496 && b >= 0 && b < 4503599627370496)
                    |> Expect.equal True
        ]



-- ====== THE DUMP ======


{-| What the tests read of a keys dump. `defs` holds, by definition name, the body
hash and the position hash. `specs` holds the specs by their global and filing
key joined by a space, and `hash` is the record hash.
-}
type alias Dump =
    { defs : Dict.Dict String ( String, String )
    , specs : Dict.Dict String { global : String, key : String, hash : String }
    }


{-| The settings under test: `names.monoKeys` with all three of its parts, on
stable names. The dump's file name only has to be non-empty, since the test
pipeline returns the text and writes no file.
-}
keysOn : Config.NamesConfig
keysOn =
    { stable = True, typeDescs = False, monoKeys = True, monoKeysDump = "dump", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, facts = Config.FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = Config.defaultCacheLimits }


{-| Monomorphizes a program under `keysOn` and returns its keys dump.
-}
dumpOf : Src.Module -> Result String Dump
dumpOf m =
    Pipeline.runSolverMonoKeys keysOn m
        |> Result.andThen (\( _, d ) -> Result.fromMaybe "no dump" d)
        |> Result.map parseDump


{-| Reads the `def` and `spec` lines of a dump, whose columns are separated by
tabs. Other lines, such as those of the members, are skipped.
-}
parseDump : String -> Dump
parseDump text =
    List.foldl
        (\line d ->
            case String.split "\t" line of
                [ "def", name, hash, positions ] ->
                    { d | defs = Dict.insert name ( hash, positions ) d.defs }

                [ "spec", global, key, hash, _, _ ] ->
                    { d | specs = Dict.insert (global ++ " " ++ key) { global = global, key = key, hash = hash } d.specs }

                _ ->
                    d
        )
        { defs = Dict.empty, specs = Dict.empty }
        (String.lines text)



-- ====== PROGRAMS ======


{-| The source type `Int`.
-}
int : Src.Type
int =
    tType "Int" []


{-| The source type `Int -> Int`.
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


{-| Builds `List.length (List.map (\h -> h 1) (name y))`.
-}
applyAll : String -> Src.Expr
applyAll name =
    callExpr (qualVarExpr "List" "length")
        [ callExpr (qualVarExpr "List" "map") [ lambdaExpr [ pVar "h" ] (callExpr (varExpr "h") [ intExpr 1 ]), callExpr (varExpr name) [ varExpr "y" ] ] ]


{-| A program of `fs` and a `testValue` that uses its list of functions twice, once
for its length and once to call each function.
-}
lambdasA : Src.Module
lambdasA =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = intToInt, body = binopsExpr [ ( lengthOf "fs", "+" ) ] (applyAll "fs") }
        ]


{-| `lambdasA` with `hs` added before `fs`: `fs`'s lambdas get new run-wide
ids.
-}
lambdasB : Src.Module
lambdasB =
    makeModuleWithTypedDefs "TestMod"
        [ hs
        , fs
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = intToInt
          , body = binopsExpr [ ( binopsExpr [ ( lengthOf "fs", "+" ) ] (applyAll "fs"), "+" ) ] (lengthOf "hs")
          }
        ]


{-| `lambdasA` with `hs` added after `fs`.
-}
lambdasC : Src.Module
lambdasC =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , hs
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = intToInt
          , body = binopsExpr [ ( binopsExpr [ ( lengthOf "fs", "+" ) ] (applyAll "fs"), "+" ) ] (lengthOf "hs")
          }
        ]
