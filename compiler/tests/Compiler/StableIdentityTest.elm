module Compiler.StableIdentityTest exposing (suite)

{-| Real registry creation, canonical provenance and frontend-to-codegen stability
checks. The insertion fixture deliberately reaches an additional global before
an unchanged higher-order function and checks its emitted metadata and lambdas.
-}

import Array
import Compiler.AST.SourceBuilder exposing (TypedDef, binopsExpr, callExpr, define, letExpr, intExpr, lambdaExpr, listExpr, makeModuleWithTypedDefs, pVar, qualVarExpr, tLambda, tType, varExpr)
import Compiler.Config as Config
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Context
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.StableIdentity as Identity
import Dict
import Expect
import Kv
import Mlir.Mlir exposing (MlirAttr(..))
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


suite : Test
suite =
    describe "Stable frontend identity"
        [ test "an independent earlier creation changes dense ids but not external names" <|
            \_ ->
                let
                    ( _, early ) =
                        Registry.getOrCreateSpecId (global "first") Mono.MString Registry.emptyRegistry

                    ( sid, first ) =
                        Registry.getOrCreateSpecId (global "keep") Mono.MInt Registry.emptyRegistry

                    ( shifted, second ) =
                        Registry.getOrCreateSpecId (global "keep") Mono.MInt early
                in
                Expect.equal ( 0, 1, symbol first sid ) ( sid, shifted, symbol second shifted )
        , test "joined and settled reverse types never replace a keyed creation type" <|
            \_ ->
                let
                    keyType =
                        Mono.mFunction Mono.topWiden [ Mono.MInt ] Mono.MInt

                    initialType =
                        Mono.mFunction (Mono.LSet []) [ Mono.MInt ] Mono.MInt

                    ( sid, first, _ ) =
                        Registry.getOrCreateSpecIdKeyed (global "keep") keyType initialType Registry.emptyRegistry

                    ( _, joined, _ ) =
                        Registry.getOrCreateSpecIdKeyed (global "keep") keyType (Mono.mFunction Mono.topEdge [ Mono.MInt ] Mono.MInt) first

                    settled =
                        Registry.updateRegistryType sid Mono.MString joined
                in
                Expect.equal (symbol first sid) (symbol settled sid)
        , test "package-qualified globals and nested custom types do not collide" <|
            \_ ->
                let
                    ( a, r1 ) =
                        Registry.getOrCreateSpecId (global "keep") (Mono.mCustom home "Box" [ Mono.MInt ]) Registry.emptyRegistry

                    ( b, r2 ) =
                        Registry.getOrCreateSpecId (Mono.Global otherHome "keep") (Mono.mCustom home "Box" [ Mono.MInt ]) r1

                    ( c, r3 ) =
                        Registry.getOrCreateSpecId (global "keep") (Mono.mCustom otherHome "Box" [ Mono.MInt ]) r2
                in
                [ symbol r3 a, symbol r3 b, symbol r3 c ] |> List.sort |> unique |> List.length |> Expect.equal 3
        , test "type variables normalize by binding shape, not raw IDs" <|
            \_ ->
                let
                    var n =
                        Mono.MVar (List.foldl (\_ id -> Id.succ id) TypeIds.firstMVarId (List.range 1 n)) Mono.CEcoValue

                    encode =
                        Identity.canonicalType (always "unused")

                    repeated a =
                        Mono.mFunction (Mono.LVar 555) [ var a ] (Mono.mList (var a))

                    distinct =
                        Mono.mFunction (Mono.LVar 999) [ var 70 ] (Mono.mList (var 71))
                in
                Expect.all
                    [ \_ -> Expect.equal (encode (repeated 4)) (encode (repeated 900))
                    , \_ -> Expect.notEqual (encode (repeated 4)) (encode distinct)
                    ]
                    ()
        , test "alpha normalization is rooted across a type and its nested member qualifier" <|
            \_ ->
                let
                    make a b =
                        let
                            var n =
                                Mono.MVar (List.foldl (\_ id -> Id.succ id) TypeIds.firstMVarId (List.range 1 n)) Mono.CEcoValue

                            ( sid, registry ) =
                                Registry.getOrCreateSpecId (global "qualified") (Mono.mFunction (Mono.LSet [ 50 ]) [ var a ] (var a)) Registry.emptyRegistry

                            tables =
                                registry.identityTables
                        in
                        symbol { registry | identityTables = { tables | members = Dict.singleton 50 (Mono.IdentityParts [ Mono.IdentityAtom "qualifier", Mono.IdentityType (var b) ]) } } sid
                in
                Expect.all
                    [ \_ -> Expect.equal (make 4 4) (make 400 400)
                    , \_ -> Expect.notEqual (make 4 4) (make 4 9)
                    ]
                    ()
        , test "member set f a and g a differs from f a and g b" <|
            \_ ->
                let
                    make shared offset =
                        let
                            variable n = Mono.MVar (List.foldl (\_ value -> Id.succ value) TypeIds.firstMVarId (List.range 1 n)) Mono.CEcoValue
                            ( sid, registry ) = Registry.getOrCreateSpecId (global "setVariables") (Mono.mFunction (Mono.LSet [ 20, 40 ]) [ Mono.MInt ] Mono.MInt) Registry.emptyRegistry
                            tables = registry.identityTables
                            member name n = Mono.IdentityParts [ Mono.IdentityGlobal (global name), Mono.IdentityType (variable n) ]
                        in symbol { registry | identityTables = { tables | members = Dict.fromList [ ( 20, member "f" offset ), ( 40, member "g" (if shared then offset else offset + 1) ) ] } } sid
                in Expect.all
                    [ \_ -> Expect.notEqual (make True 3) (make False 3)
                    , \_ -> Expect.equal (make True 3) (make True 800)
                    , \_ -> Expect.equal (make False 3) (make False 800)
                    ] ()
        , test "deep real pipeline input installs whole-graph identities without recursive scan overflow" <|
            \_ ->
                let
                    depth = 600
                    expr = List.foldl (\i body -> letExpr [ define ("binding" ++ String.fromInt i) [] (intExpr i) ] body) (intExpr 42) (List.range 1 depth)
                    input = makeModuleWithTypedDefs "DeepIdentity" [ { name = "testValue", args = [], tipe = tType "Int" [], body = expr } ]
                in case Pipeline.runToMlirWith config input of
                    Err message -> Expect.fail message
                    Ok artifacts -> Expect.equal True (String.contains "eco.identity_version = \"1\"" artifacts.mlirOutput)
        , test "recursive typed lambda provenance uses structural backreferences" <|
            \_ ->
                let
                    make raw =
                        let
                            ( sid, registry ) = Registry.getOrCreateSpecId (global "lambdaCycle") (Mono.mFunction (Mono.LSet [ 8 ]) [ Mono.MInt ] Mono.MInt) Registry.emptyRegistry
                            tables = registry.identityTables
                            lambda = Mono.AnonymousLambda home raw
                        in symbol { registry | identityTables = { tables | members = Dict.singleton 8 (Mono.IdentityLambda lambda), lambdas = Kv.singleton lambda (Mono.IdentityParts [ Mono.IdentityGlobal (global "lambdaCycle"), Mono.IdentityLambda lambda ]) } } sid
                in Expect.equal (make 2) (make 900)
        , test "transitive recursive member provenance ignores all dense source/member/spec handles" <|
            \_ ->
                let
                    first =
                        recursiveRegistry 21 100 False

                    second =
                        recursiveRegistry 900 700 True
                in
                Expect.equal (symbol first 0) (symbol second 1)
        , test "real member interning preserves package-qualified provenance across an earlier member" <|
            \_ ->
                let
                    ( _, early, next ) =
                        Engine.internMemberKey (Engine.KeyKernel "String" "length") Engine.emptyMemberTable 400

                    ( before, table1, _ ) =
                        Engine.internMemberKey (Engine.KeyGlobal (TOpt.Global home "keep")) Engine.emptyMemberTable 400

                    ( after, table2, _ ) =
                        Engine.internMemberKey (Engine.KeyGlobal (TOpt.Global home "keep")) early next

                    register mid tables =
                        let
                            ( sid, registry ) =
                                Registry.getOrCreateSpecId (global "use") (Mono.mFunction (Mono.LSet [ mid ]) [ Mono.MInt ] Mono.MInt) Registry.emptyRegistry
                        in
                        symbol { registry | identityTables = tables.identityTables } sid
                in
                Expect.equal (register before table1) (register after table2)
        , test "two dense live definitions with the same normalized creation identity are rejected" <|
            \_ ->
                let
                    ( _, registry ) =
                        Registry.getOrCreateSpecId (global "keep") Mono.MInt Registry.emptyRegistry

                    duplicate =
                        { registry | nextId = 2, reverseMapping = Array.append registry.reverseMapping registry.reverseMapping, creationKeys = Array.append registry.creationKeys registry.creationKeys }
                in
                case Identity.buildChecked duplicate of
                    Err message ->
                        Expect.equal True (String.contains "Duplicate stable identity for specs 0 and 1" message)

                    Ok _ ->
                        Expect.fail "Emitted two definitions with one stable identity"
        , test "set members sorted by canonical provenance ignore dense member ordering" <|
            \_ ->
                let
                    make a b =
                        let
                            ( sid, registry ) =
                                Registry.getOrCreateSpecId (global "set") (Mono.mFunction (Mono.LSet [ min a b, max a b ]) [ Mono.MInt ] Mono.MInt) Registry.emptyRegistry

                            tables =
                                registry.identityTables
                        in
                        symbol { registry | identityTables = { tables | members = Dict.fromList [ ( a, Mono.IdentityGlobal (global "left") ), ( b, Mono.IdentityGlobal (global "right") ) ] } } sid
                in
                Expect.equal (make 10 20) (make 900 100)
        , test "a forced digest collision is rejected, an identical registration is reusable" <|
            \_ ->
                case Identity.checkedSymbol (always "forced") "eco_spec_" "first" Dict.empty of
                    Err message ->
                        Expect.fail message

                    Ok ( name, seen ) ->
                        Expect.all
                            [ \_ ->
                                case Identity.checkedSymbol (always "forced") "eco_spec_" "second" seen of
                                    Err _ ->
                                        Expect.pass

                                    Ok _ ->
                                        Expect.fail "Accepted unequal canonical keys with the same spelling"
                            , \_ -> Identity.checkedSymbol (always "forced") "eco_spec_" "first" seen |> Result.map Tuple.first |> Expect.equal (Ok name)
                            ]
                            ()
        , test "unit framing uses Unicode scalars and separates package/module components" <|
            \_ ->
                Expect.equal "eco.unit.v1:1:97,1:98,1:128512," (Identity.unitId (Mono.Global (ModuleName.Canonical ( "a", "b" ) "😀") "f"))
        , test "nested type encoding grows linearly instead of reframing child codepoints" <|
            \_ ->
                let
                    nested n =
                        List.foldl (\_ t -> Mono.mList t) Mono.MInt (List.range 1 n)

                    length n =
                        String.length (Identity.canonicalType (always "unused") (nested n))
                in
                Expect.lessThan (length 20 * 3) (length 40)
        , test "owner metadata stays compact while internal collision keys retain canonical provenance" <|
            \_ ->
                case compile False of
                    Err message -> Expect.fail message
                    Ok artifacts ->
                        let
                            owners = List.filterMap (\op -> case Dict.get "eco.owner" op.attrs of
                                Just (StringAttr value) -> Just value
                                _ -> Nothing) artifacts.mlirModule.body
                        in Expect.all
                            [ \_ -> Expect.notEqual [] owners
                            , \_ -> Expect.equal True (List.all (\value -> String.length value == 49 && String.startsWith "eco_spec_" value) owners)
                            ] ()
        , test "bare Debug.toString values in multiple places build stable identities without lambda id collision" <|
            \_ ->
                let
                    mapToString items =
                        callExpr (qualVarExpr "List" "map") [ qualVarExpr "Elm.Kernel.Debug" "toString", listExpr items ]

                    input =
                        makeModuleWithTypedDefs "DebugValueIdentity"
                            [ { name = "first"
                              , args = []
                              , tipe = tType "List" [ tType "String" [] ]
                              , body = mapToString [ intExpr 1, intExpr 2 ]
                              }
                            , { name = "second"
                              , args = []
                              , tipe = tType "List" [ tType "String" [] ]
                              , body = mapToString [ intExpr 3, intExpr 4 ]
                              }
                            , { name = "testValue"
                              , args = []
                              , tipe = tType "List" [ tType "String" [] ]
                              , body = binopsExpr [ ( varExpr "first", "++" ) ] (varExpr "second")
                              }
                            ]
                in
                case Pipeline.runToMlirWith config input of
                    Err message ->
                        Expect.fail message

                    Ok artifacts ->
                        Expect.equal True (String.contains "eco.identity_version = \"1\"" artifacts.mlirOutput)
        , test "real Pipeline codegen preserves an unaffected definition after early independent insertion and replay" <|
            \_ ->
                case ( compile False, compile True ) of
                    ( Ok before, Ok after ) ->
                        let
                            beforeDefs =
                                owned "keep" before

                            afterDefs =
                                owned "keep" after
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] beforeDefs
                            , \_ -> Expect.equal beforeDefs afterDefs
                            , \_ ->
                                case compile True of
                                    Ok replay ->
                                        Expect.equal afterDefs (owned "keep" replay)

                                    Err message ->
                                        Expect.fail message
                            , \_ ->
                                if List.any (Tuple.first >> String.startsWith "eco_lambda_") beforeDefs then
                                    Expect.pass

                                else
                                    Expect.fail "Fixture did not emit an owner-private lambda"
                            ]
                            ()

                    ( Err message, _ ) ->
                        Expect.fail message

                    ( _, Err message ) ->
                        Expect.fail message
        ]


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "pkg" ) "Main"


otherHome : ModuleName.Canonical
otherHome =
    ModuleName.Canonical ( "other", "pkg" ) "Main"


global : String -> Mono.Global
global name =
    Mono.Global home name


symbol : Mono.SpecializationRegistry -> Int -> String
symbol registry sid =
    (Identity.identityFor (Identity.build registry) sid).symbol


unique : List comparable -> List comparable
unique xs =
    List.foldr
        (\x acc ->
            if List.head acc == Just x then
                acc

            else
                x :: acc
        )
        []
        xs


config : Config.EcoConfig
config =
    let
        cfg =
            Pipeline.productionConfig

        inline =
            cfg.inline
    in
    { cfg | inline = { inline | preMono = False, postMono = False } }


compile : Bool -> Result String Pipeline.MlirArtifacts
compile inserted =
    Pipeline.runToMlirWith config (program inserted)


owned : String -> Pipeline.MlirArtifacts -> List ( String, List ( String, Mlir.Mlir.MlirAttr ) )
owned name artifacts =
    let
        (Mono.MonoGraph graph) =
            artifacts.monoGraph

        matching =
            Array.toIndexedList graph.registry.reverseMapping
                |> List.filterMap
                    (\( sid, entry ) ->
                        case entry of
                            Just ( Mono.Global _ n, _ ) ->
                                if n == name then
                                    Just sid

                                else
                                    Nothing

                            _ ->
                                Nothing
                    )

        identities =
            Identity.build graph.registry

        ownerKeys =
            List.map (\sid -> (Identity.identityFor identities sid).ownerKey) matching

        ctx =
            Context.initContext graph.registry (Context.buildSignatures graph.nodes) graph.ctorShapes
                |> Context.withIdentityGraph artifacts.monoGraph

        ownerUnits =
            Dict.values ctx.privateIdentities
                |> List.filter (\identity -> List.member identity.ownerKey ownerKeys || List.any (\sid -> String.contains (Identity.identityFor identities sid).symbol identity.key) matching)

        ownerSymbols =
            List.map .symbol ownerUnits
    in
    artifacts.mlirModule.body
        |> List.filterMap
            (\op ->
                case ( Dict.get "sym_name" op.attrs, Dict.get "eco.owner" op.attrs ) of
                    ( Just (StringAttr symbolName), Just (StringAttr ownerKey) ) ->
                        if List.member ownerKey ownerKeys || List.member symbolName ownerSymbols then
                            Just ( symbolName, Dict.toList (Dict.filter (\key _ -> String.startsWith "eco." key) op.attrs) )

                        else
                            Nothing

                    _ ->
                        Nothing
            )
        |> List.sortBy Tuple.first


program : Bool -> Src.Module
program inserted =
    let
        keep : TypedDef
        keep =
            { name = "keep", args = [ pVar "x" ], tipe = tLambda (tType "Int" []) (tType "List" [ tLambda (tType "Int" []) (tType "Int" []) ]), body = listExpr [ lambdaExpr [ pVar "y" ] (callExpr (varExpr "select") [ varExpr "x", varExpr "y" ]) ] }

        select : TypedDef
        select =
            { name = "select", args = [ pVar "x", pVar "y" ], tipe = tLambda (tType "Int" []) (tLambda (tType "Int" []) (tType "Int" [])), body = varExpr "x" }

        early : TypedDef
        early =
            { name = "aaaIndependent", args = [], tipe = tType "List" [ tType "Int" [] ], body = listExpr [ intExpr 99 ] }

        testValue : TypedDef
        testValue =
            { name = "testValue", args = [], tipe = tType "List" [ tType "Int" [] ], body = callExpr (qualVarExpr "List" "map") [ lambdaExpr [ pVar "f" ] (callExpr (varExpr "f") [ intExpr 1 ]), callExpr (varExpr "keep") [ intExpr 41 ] ] }

        changed =
            if inserted then
                { testValue | body = callExpr (varExpr "ignore") [ varExpr "aaaIndependent", testValue.body ] }

            else
                testValue

        ignore : TypedDef
        ignore =
            { name = "ignore", args = [ pVar "first", pVar "second" ], tipe = tLambda (tType "List" [ tType "Int" [] ]) (tLambda (tType "List" [ tType "Int" [] ]) (tType "List" [ tType "Int" [] ])), body = binopsExpr [ ( varExpr "first", "++" ) ] (varExpr "second") }
    in
    makeModuleWithTypedDefs "IdentityFixture"
        (if inserted then
            [ early, keep, select, ignore, changed ]

         else
            [ keep, select, testValue ]
        )


recursiveRegistry : Int -> Int -> Bool -> Mono.SpecializationRegistry
recursiveRegistry raw member inserted =
    let
        ( _, initial ) =
            if inserted then
                Registry.getOrCreateSpecId (global "unrelated") Mono.MString Registry.emptyRegistry

            else
                ( -1, Registry.emptyRegistry )

        ( sid, registry ) =
            Registry.getOrCreateSpecId (global "recursive") (Mono.mFunction (Mono.LSet [ member ]) [ Mono.MInt ] Mono.MInt) initial

        tables =
            registry.identityTables

        family =
            member + 10
    in
    { registry
        | identityTables =
            { tables
                | sources = Dict.singleton raw ( global "recursive", 0 )
                , members = Dict.singleton member (Mono.IdentityParts [ Mono.IdentitySource raw, Mono.IdentitySpec sid, Mono.IdentityFamily family ])
                , families = Dict.singleton family (Mono.IdentityParts [ Mono.IdentitySource raw, Mono.IdentityFamily family ])
            }
    }
