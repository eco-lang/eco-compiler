module Compiler.IR.Mono.RegistryUnfiledTest exposing (suite)

{-| A specialization of the state file whose type a build has not read is told from one that the program does not have (`Registry.Entry`, MONO_073): by the
registry itself and by the table of the specializations of a global (`Compiler.IR.Mono.Reads`). With nothing left out the answers are
those of the plain registry.

What asks for such a type without a table (`Registry.lookupSpecKey`, `Registry.foldlLive`) stops the compiler, and is not tested: a crash ends the test run.

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.IR.Mono.Registry, types that are not filed"
        [ test "the registry" <|
            \_ ->
                Expect.equal
                    [ Registry.Filed f Mono.MInt, Registry.Unfiled f, Registry.Filed g Mono.MBool, Registry.NoSpec, Registry.Unfiled h, Registry.NoSpec ]
                    (List.map (\specId -> Registry.entryAt specId some) (List.range 0 5))
        , test "what is known of every specialization" <|
            \_ ->
                Expect.equal
                    ( ( Registry.globals whole, StableNames.symbolsOf whole ), List.map (\specId -> Registry.has specId whole) ids )
                    ( ( Registry.globals some, StableNames.symbolsOf some ), List.map (\specId -> Registry.has specId some) ids )
        , test "code generation misses no type that is not filed" <|
            \_ ->
                Expect.equal
                    [ "known", "known", "known", "absent", "known", "absent" ]
                    (List.map (\specId -> said (Reads.ofSpec specId (TablesRun.ofRegistry some).globals)) (List.range 0 5))
        , test "the specializations of a global" <|
            \_ ->
                Expect.equal
                    [ [ "known", "known", "known", "absent" ], [ "not loaded: candidates 1", "known", "not loaded: candidates 4", "absent" ] ]
                    (List.map (\registry -> List.map (\name -> said (Reads.ofGlobal home name (candidates registry))) [ "f", "g", "h", "k" ]) [ whole, some ])
        , test "all specializations of a global that are not filed are named" <|
            \_ ->
                Expect.equal "not loaded: candidates 1, candidates 0"
                    (said (Reads.ofGlobal home "f" (candidates (without [ 0, 1 ]))))
        , test "the order of the specializations of a global" <|
            \_ ->
                case Reads.ofGlobal home "f" (candidates whole) of
                    Reads.Known found ->
                        Expect.equal [ ( 1, Mono.MFloat ), ( 0, Mono.MInt ) ] found

                    Reads.Absent ->
                        Expect.fail "absent"

                    Reads.NotLoaded miss ->
                        Expect.fail (said (Reads.NotLoaded miss))
        , test "a registry with the specializations that were dropped has the same ones when some are not filed" <|
            \_ ->
                let
                    -- As after pruning with 0 and 1 dropped, and with one more that a later step made.
                    after : Mono.SpecializationRegistry -> Mono.SpecializationRegistry
                    after registry =
                        { registry
                            | reverseMapping = Array.push (Just ( h, Mono.MInt )) (Array.set 0 Nothing (Array.set 1 Nothing registry.reverseMapping))
                            , unfiled = Array.set 0 Nothing (Array.set 1 Nothing registry.unfiled)
                        }

                    entriesOf : List Mono.SpecId -> List Registry.Entry
                    entriesOf unfiled =
                        List.map (\specId -> Registry.entryAt specId (Registry.withDropped (without unfiled) (after (without unfiled)))) (List.range 0 6)
                in
                Expect.equal
                    [ [ Registry.Filed f Mono.MInt, Registry.Filed f Mono.MFloat, Registry.Filed g Mono.MBool, Registry.NoSpec, Registry.Filed h Mono.MChar, Registry.Filed h Mono.MInt, Registry.NoSpec ]
                    , [ Registry.Filed f Mono.MInt, Registry.Unfiled f, Registry.Filed g Mono.MBool, Registry.NoSpec, Registry.Unfiled h, Registry.Filed h Mono.MInt, Registry.NoSpec ]
                    ]
                    [ entriesOf [], entriesOf [ 1, 4 ] ]
        , test "the types that another registry has" <|
            \_ ->
                let
                    -- The registry of a step: 1 and 4 are not filed, 4 is not in the program any more, and the type of 0 is another one by now.
                    later : Mono.SpecializationRegistry
                    later =
                        { some | unfiled = Array.set 4 Nothing some.unfiled, reverseMapping = Array.set 0 (Just ( f, Mono.MString )) some.reverseMapping }

                    entriesOf : List Mono.SpecId -> List Registry.Entry
                    entriesOf wanted =
                        List.map (\specId -> Registry.entryAt specId (Registry.withTypesOf identity whole wanted later)) ids
                in
                Expect.equal
                    [ [ Registry.Filed f Mono.MString, Registry.Filed f Mono.MFloat, Registry.Filed g Mono.MBool, Registry.NoSpec, Registry.NoSpec, Registry.NoSpec ]
                    , [ Registry.Filed f Mono.MString, Registry.Unfiled f, Registry.Filed g Mono.MBool, Registry.NoSpec, Registry.NoSpec, Registry.NoSpec ]
                    ]
                    [ entriesOf [ 0, 1, 3, 4, 5 ], entriesOf [ 0, 4 ] ]
        , test "a type that another registry has is changed as those that are there were" <|
            \_ ->
                let
                    change : Mono.MonoType -> Mono.MonoType
                    change tipe =
                        if tipe == Mono.MFloat then
                            Mono.MString

                        else
                            Mono.MUnit

                    entries : List Registry.Entry
                    entries =
                        List.map (\specId -> Registry.entryAt specId (Registry.withTypesOf change whole ids some)) [ 0, 1 ]
                in
                Expect.equal [ Registry.Filed f Mono.MInt, Registry.Filed f Mono.MString ] entries
        ]


ids : List Mono.SpecId
ids =
    List.range 0 5


candidates : Mono.SpecializationRegistry -> Reads.GlobalTable (List ( Mono.SpecId, Mono.MonoType ))
candidates =
    Reads.candidatesOf "candidates" Tuple.pair


said : Reads.Read a -> String
said answer =
    case answer of
        Reads.Known _ ->
            "known"

        Reads.Absent ->
            "absent"

        Reads.NotLoaded miss ->
            "not loaded: "
                ++ String.join ", "
                    (List.map
                        (\asked ->
                            case asked of
                                Reads.OfSpec table specId ->
                                    table ++ " " ++ String.fromInt specId

                                _ ->
                                    Reads.askedText asked
                        )
                        (Reads.missed miss)
                    )


{-| The registry with everything filed. The program has no specialization 3.
-}
whole : Mono.SpecializationRegistry
whole =
    without []


{-| The same with 1 and 4 not filed.
-}
some : Mono.SpecializationRegistry
some =
    without [ 1, 4 ]


without : List Mono.SpecId -> Mono.SpecializationRegistry
without unfiled =
    let
        empty : Mono.SpecializationRegistry
        empty =
            Registry.emptyRegistry

        entries : Array (Maybe ( Mono.Global, Mono.MonoType ))
        entries =
            Array.fromList [ Just ( f, Mono.MInt ), Just ( f, Mono.MFloat ), Just ( g, Mono.MBool ), Nothing, Just ( h, Mono.MChar ) ]
    in
    { empty
        | nextId = 5
        , reverseMapping =
            Array.indexedMap
                (\specId entry ->
                    if List.member specId unfiled then
                        Nothing

                    else
                        entry
                )
                entries
        , unfiled =
            if List.isEmpty unfiled then
                Array.empty

            else
                Array.indexedMap
                    (\specId entry ->
                        if List.member specId unfiled then
                            Maybe.map Tuple.first entry

                        else
                            Nothing
                    )
                    entries
        , symbols = Array.fromList [ "", "sym1", "", "", "" ]
    }


f : Mono.Global
f =
    Mono.Global home "f"


g : Mono.Global
g =
    Mono.Global home "g"


h : Mono.Global
h =
    Mono.Global home "h"


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "Main"
