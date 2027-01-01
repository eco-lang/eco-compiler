module Compiler.Monomorphize.Solver.MemberNamesTest exposing (suite)

{-| The symbol of a specialization has a hash of its type. If the hash followed the declared type of
the function, or a name in the code that asks for the specialization, an edit there would give the
code of another module a new name. If it left out too much, two specializations would get one symbol.
These tests check `Compiler.Monomorphize.Solver.MemberNames` on programs built by hand, without
the solver. A _spec_ is one global at one type.

`G.each` has the declared type `(a -> b) -> List a -> List b`. Its lambda set is written with the
source lambda 5, which `B.go` holds, or 6, which `C.run` holds.

What the tests establish:

  - "the declared type is not in the name": `each` at `Int` and `String` keeps its symbol when its
    declared type gets a first parameter `Int` and the spec's type gets one too. It gets another
    symbol when a type variable stands for another type, and when the lambda set is another one.

  - "every type of one global has its own name": several types of one global that differ in one
    part each, among them a later place of a type variable, a record's other fields and the
    argument of an alias, have symbols that all differ.

  - "a declared type that does not fit": a spec whose type is no instance of the declared one is
    named, and otherwise than one of another such type.

  - "the unit of a spec": a spec of `each` for a lambda of `B` goes to `B` if `B` imports `G`,
    directly or through `C`, and stays with `G` if not. One for lambdas of `B` and `C` goes to the
    one that imports the other, and to `C`, the last by name, if neither does. One of `B.go`
    for a lambda of `B` has no entry.

  - "the captures of a lambda are told apart by where they are bound": with a member table, a
    lambda that captures `x` and `y`, bound in that order, has one name when the two get other
    names, and other names when what is known of one becomes known of the other. When the lambda is
    in what a `let` binds, a signature about `x` alone and one about `y` alone get different names
    too: the lambda can be translated at two types in one spec, and both have the instance tag 0.

Among what is not tested here: the other kinds of members.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Data.BitSet as BitSet
import Data.Map
import Data.Set as EverySet
import Dict exposing (Dict)
import Expect
import Kv
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.Solver.MemberNames"
        [ test "the declared type is not in the name" <|
            \_ ->
                let
                    named declared t =
                        symbols [ ( "each", declared ) ] [ ( each, t ) ]

                    base =
                        named eachType (eachAt [ 5 ] Mono.MInt Mono.MString)
                in
                Expect.all
                    [ \_ -> named (Can.tLambda canInt eachType) (fn [] Mono.MInt (eachAt [ 5 ] Mono.MInt Mono.MString)) |> Expect.equal base
                    , \_ -> named eachType (eachAt [ 5 ] Mono.MInt Mono.MInt) |> Expect.notEqual base
                    , \_ -> named eachType (eachAt [ 6 ] Mono.MInt Mono.MString) |> Expect.notEqual base
                    , \_ -> named eachType (eachAt [] Mono.MInt Mono.MString) |> Expect.notEqual base
                    ]
                    ()
        , test "every type of one global has its own name" <|
            \_ ->
                let
                    -- a -> { r | x : a } -> Pair a (Int -> Int) -> Int, where Pair p q = ( p, q )
                    declared =
                        Can.tLambda (Can.TVar varA)
                            (Can.tLambda (Can.TRecord (Dict.singleton "x" (Can.FieldType 0 (Can.TVar varA))) (Just varR))
                                (Can.tLambda
                                    (Can.TAlias (modu "G") "Pair" [ ( varP, Can.TVar varA ), ( varQ, Can.tLambda canInt canInt ) ] (Can.Holey (Can.TTuple (Can.TVar varP) (Can.TVar varQ) Nothing)))
                                    canInt
                                )
                            )

                    at first second others inPair own =
                        fn own first (fn [] (Mono.mRecord (Dict.insert "x" second others)) (fn [] (Mono.mTuple (Mono.T2 first (fn inPair Mono.MInt Mono.MInt))) Mono.MInt))

                    f members =
                        fn members Mono.MInt Mono.MInt

                    types =
                        [ at Mono.MInt Mono.MInt Dict.empty [] []
                        , at Mono.MString Mono.MString Dict.empty [] []
                        , at Mono.MInt Mono.MInt (Dict.singleton "y" Mono.MInt) [] []
                        , at Mono.MInt Mono.MInt (Dict.singleton "z" Mono.MInt) [] []
                        , at Mono.MInt Mono.MInt Dict.empty [ 5 ] []
                        , at Mono.MInt Mono.MInt Dict.empty [ 5, 6 ] []
                        , at Mono.MInt Mono.MInt Dict.empty [] [ 5 ]
                        , at (f [ 5 ]) (f [ 5 ]) Dict.empty [] []
                        , at (f [ 5 ]) (f [ 6 ]) Dict.empty [] []
                        , at (f [ 5 ]) (f []) Dict.empty [] []
                        , at (f [ 6 ]) (f [ 5 ]) Dict.empty [] []
                        ]
                in
                symbols [ ( "each", declared ) ] (List.map (Tuple.pair each) types)
                    |> Expect.all
                        [ \syms -> Expect.equal (List.length types) (List.length syms)
                        , \syms -> Expect.equal (List.length types) (Set.size (Set.fromList syms))
                        , \syms -> Expect.equal [] (List.filter (String.endsWith "_1") syms)
                        ]
        , test "a declared type that does not fit" <|
            \_ ->
                symbols [ ( "each", Can.tLambda canInt canInt ) ]
                    [ ( each, eachAt [ 5 ] Mono.MInt Mono.MString ), ( each, eachAt [ 5 ] Mono.MInt Mono.MInt ), ( each, fn [] Mono.MInt Mono.MInt ) ]
                    |> Set.fromList
                    |> Set.size
                    |> Expect.equal 3
        , test "the captures of a lambda are told apart by where they are bound" <|
            \_ ->
                Expect.all
                    [ \_ -> captureName ( "x", "y" ) False "x=[5];y=?" |> Expect.equal (captureName ( "b", "a" ) False "a=?;b=[5]")
                    , \_ -> captureName ( "x", "y" ) False "x=[5];y=?" |> Expect.notEqual (captureName ( "x", "y" ) False "x=?;y=[5]")
                    , \_ -> captureName ( "x", "y" ) True "x=[5]" |> Expect.equal (captureName ( "b", "a" ) True "b=[5]")
                    , \_ -> captureName ( "x", "y" ) True "x=[5]" |> Expect.notEqual (captureName ( "x", "y" ) True "y=[5]")
                    ]
                    ()
        , test "the unit of a spec" <|
            \_ ->
                let
                    unitsOf imports members =
                        registryOf imports [ ( "each", eachType ) ] [ ( each, eachAt members Mono.MInt Mono.MString ) ]
                            |> .unitModules
                            |> Dict.toList

                    b =
                        [ ( 0, modu "B" ) ]

                    c =
                        [ ( 0, modu "C" ) ]
                in
                Expect.all
                    [ \_ -> unitsOf [ ( "B", [ "G" ] ) ] [ 5 ] |> Expect.equal b
                    , \_ -> unitsOf [ ( "B", [ "C" ] ), ( "C", [ "G" ] ) ] [ 5 ] |> Expect.equal b
                    , \_ -> unitsOf [ ( "B", [] ), ( "C", [ "B", "G" ] ) ] [ 5 ] |> Expect.equal []
                    , \_ -> unitsOf [ ( "B", [ "C", "G" ] ), ( "C", [ "G" ] ) ] [ 5, 6 ] |> Expect.equal b
                    , \_ -> unitsOf [ ( "B", [ "G" ] ), ( "C", [ "G" ] ) ] [ 5, 6 ] |> Expect.equal c
                    , \_ -> unitsOf [ ( "B", [ "G" ] ), ( "C", [] ) ] [ 5, 6 ] |> Expect.equal b
                    , \_ -> unitsOf [ ( "B", [ "G" ] ) ] [] |> Expect.equal []
                    , \_ ->
                        registryOf [ ( "B", [ "G" ] ) ] [] [ ( Mono.Global (modu "B") "go", eachAt [ 5 ] Mono.MInt Mono.MString ) ]
                            |> .unitModules
                            |> Expect.equal Dict.empty
                    ]
                    ()
        ]



-- ====== FIXTURE ======


{-| Returns the symbols of `specs`, in order, in a program where the globals of `G` have the types
`declared`.
-}
symbols : List ( String, Can.Type TypeIds.MVarId ) -> List ( Mono.Global, Mono.MonoType ) -> List String
symbols declared specs =
    Array.toList (registryOf [] declared specs).symbols


{-| Names the graph that has the specs `specs`, and returns its registry. The program is `B.go` with
the lambda 5 and `C.run` with 6, the modules `imports` with the modules each imports, and `G`, whose
globals have the types `declared`.
-}
registryOf : List ( String, List String ) -> List ( String, Can.Type TypeIds.MVarId ) -> List ( Mono.Global, Mono.MonoType ) -> Mono.SpecializationRegistry
registryOf imports declared specs =
    let
        holding lam =
            TOpt.Define (TOpt.Function (Just (Id.fromComparable lam)) [ ( "x", canInt ) ] (TOpt.VarLocal "x" meta) meta) EverySet.empty meta

        meta =
            { tipe = canInt, tvar = Nothing }

        program =
            { node = \g -> Data.Map.get TOpt.toComparableGlobal g (Data.Map.fromList TOpt.toComparableGlobal [ ( TOpt.Global (modu "B") "go", holding 5 ), ( TOpt.Global (modu "C") "run", holding 6 ) ])
            , bodies = \_ -> Nothing
            , freeLocals = Dict.empty
            , annotations = Data.Map.fromList TOpt.toComparableGlobal (List.map (\( name, t ) -> ( TOpt.Global (modu "G") name, Can.Forall Dict.empty t )) declared)
            , typeEnv =
                (( "G", [] ) :: imports)
                    |> List.map (\( name, names ) -> ( modu name, { home = modu name, imports = List.map modu names, unions = Dict.empty, aliases = Dict.empty } ))
                    |> Data.Map.fromList ModuleName.toComparableCanonical
            }

        graph =
            graphOf specs
    in
    registryAfter (MemberNames.nameSpecsWithoutMembers program (Dict.fromList [ ( 5, "author/proj/B.go#:0" ), ( 6, "author/proj/C.run#:0" ) ]) graph graph)


{-| Returns the symbol of `G.each` for a member with the capture signature `sig`. The member is the
lambda 7 of `B.go = \p q -> [ \i -> <p and q> ]`, where `p` and `q` are the two names given. With
`inLet` it is `B.go = \p q -> let z = \i -> <p and q> in z`.
-}
captureName : ( String, String ) -> Bool -> String -> List String
captureName ( p, q ) inLet sig =
    let
        meta =
            { tipe = canInt, tvar = Nothing }

        local name =
            TOpt.VarLocal name meta

        inner =
            TOpt.Function (Just (Id.fromComparable 7)) [ ( "i", canInt ) ] (TOpt.List A.zero [ local p, local q ] meta) meta

        body =
            TOpt.Function (Just (Id.fromComparable 8))
                [ ( p, canInt ), ( q, canInt ) ]
                (if inLet then
                    TOpt.Let TOpt.Alone (TOpt.Def A.zero "z" inner canInt) (local "z") meta

                 else
                    TOpt.List A.zero [ inner ] meta
                )
                meta

        program =
            { node = \g -> Data.Map.get TOpt.toComparableGlobal g (Data.Map.singleton TOpt.toComparableGlobal (TOpt.Global (modu "B") "go") (TOpt.Define body EverySet.empty meta))
            , bodies = \_ -> Nothing
            , freeLocals = Dict.fromList [ ( 7, List.sort [ p, q ] ), ( 8, [] ) ]
            , annotations = Data.Map.empty
            , typeEnv = Data.Map.empty
            }

        table0 =
            Engine.emptyMemberTable

        table =
            { table0 | byKey = Kv.singleton (Engine.KeyLambda (Engine.FamilyKey 7 (Engine.QualType (Mono.hashChild Mono.MInt)) 0) sig) 20 }

        ((Mono.MonoGraph { registry }) as graph) =
            graphOf [ ( each, eachAt [ 20 ] Mono.MInt Mono.MString ) ]

        hashes =
            MemberNames.hashSpecs program (Dict.fromList [ ( 5, "author/proj/B.other#:0" ), ( 7, "author/proj/B.go#:0" ), ( 8, "author/proj/B.go#:1" ) ]) table MemberNames.nothingKnown (\_ -> True) registry
    in
    registryAfter (MemberNames.nameSpecs program MemberNames.nothingKnown hashes graph)
        |> .symbols
        |> Array.toList


{-| Returns the registry of a graph.
-}
registryAfter : Mono.MonoGraph -> Mono.SpecializationRegistry
registryAfter (Mono.MonoGraph named) =
    named.registry


{-| Returns a graph without nodes whose registry has the specs `specs`.
-}
graphOf : List ( Mono.Global, Mono.MonoType ) -> Mono.MonoGraph
graphOf specs =
    Mono.MonoGraph
        { nodes = Array.empty
        , main = Mono.StaticMain 0
        , registry = List.foldl (\( g, t ) reg -> Tuple.second (Registry.getOrCreateSpecId g t reg)) Registry.emptyRegistry specs
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 0
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }


{-| Returns the module `name` of the package `author/proj`.
-}
modu : String -> ModuleName.Canonical
modu name =
    ModuleName.Canonical ( "author", "proj" ) name


{-| The global `G.each`.
-}
each : Mono.Global
each =
    Mono.Global (modu "G") "each"


{-| The type `(a -> b) -> List a -> List b`.
-}
eachType : Can.Type TypeIds.MVarId
eachType =
    let
        listOf t =
            Can.TType ModuleName.list "List" [ t ]
    in
    Can.tLambda (Can.tLambda (Can.TVar varA) (Can.TVar varB)) (Can.tLambda (listOf (Can.TVar varA)) (listOf (Can.TVar varB)))


{-| Returns `eachType` with `a` and `b` standing for the given types, and `members` as the lambda set
of its first argument.
-}
eachAt : List Int -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
eachAt members a b =
    fn [] (fn members a b) (fn [] (Mono.mList a) (Mono.mList b))


{-| Returns the type of functions from `arg` to `result` with the lambda set `members`, unknown if
that is empty.
-}
fn : List Int -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
fn members arg result =
    Mono.mFunction
        (if List.isEmpty members then
            Mono.topLegacy

         else
            Mono.LSet members
        )
        [ arg ]
        result


{-| The type `Int`.
-}
canInt : Can.Type TypeIds.MVarId
canInt =
    Can.TType ModuleName.basics "Int" []


varA : TypeIds.MVarId
varA =
    Id.fromComparable 101


varB : TypeIds.MVarId
varB =
    Id.fromComparable 102


varR : TypeIds.MVarId
varR =
    Id.fromComparable 103


varP : TypeIds.MVarId
varP =
    Id.fromComparable 104


varQ : TypeIds.MVarId
varQ =
    Id.fromComparable 105
