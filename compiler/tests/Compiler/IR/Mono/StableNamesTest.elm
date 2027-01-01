module Compiler.IR.Mono.StableNamesTest exposing (suite)

{-| The names the compiler gives to functions and types appear in its output, and a name that
followed a whole-run counter would change with unrelated edits while each program still ran
correctly. These tests check the naming rules of `Compiler.IR.Mono.StableNames` on symbols,
registries and graph nodes built by hand. A _spec_ is one global at one type.

What the tests establish:

  - "tailSymbol" and "lazySymbol": the stable formats
    `_tail_<disp>$<k>$<enclosing>` and `_lazy<n>$<k>$<enclosing>`, with the
    inliner's counter digits dropped from the name.
  - "legacy tail and lazy symbols": the formats emitted with `names.stable`
    off, with the inliner's counter digits and the op id kept. These formats are meant to
    stay byte for byte as they are.
  - "displayName": trailing digits, then one trailing `_`, are dropped, and the
    rest is sanitized, so a `$` in the name becomes `_dollar_`.
  - "specSymbol", "insertCafTag", "lambdaSymbol": the spec, CAF and lambda
    formats.
  - "symbolOf": a set `symbols` entry wins; an empty entry, or an index past
    the end of `symbols`, falls back to `<Mod>_<name>_$_<specId>`.
  - "assignSpecSymbols: a symbol depends only on its key": one key at two
    different SpecIds, among different other specs, and with its lambda-set
    member under two different ids that have the same token, gets one symbol,
    of the form `<Mod>_<name>_$_<digits>`. Another member token gives another
    symbol, and so does another type.
  - "assignSpecSymbols: clashing hashes are told apart in key order": two
    keys whose member tokens are equal but whose full renderings differ get
    `sym` and `sym_1`, the first in rendering order keeping `sym`, and one clash
    group is counted; a dead spec gets no symbol.
  - "derived symbols": a GO CAF's symbol is its owner's with `_caf`; an owner
    without a stable symbol leaves an empty table empty (`setSymbol`,
    `cafSymbols`).
  - "legacySymbolCount": counts the specs with a node and no symbol.
  - "legacyLambdaSymbol": the legacy `<home>_lambda_<uid>`.
  - "lambdaSymbols: closures the compiler made are counted, whatever the uid": such a
    closure is `<owner>_lambda_w<k>`, `k` counting those of the owner, children first, so
    other uids, in the other order, give the same names; an owner without a
    stable symbol names none of its closures.
  - "lambdaSymbols: a source lambda is named by its place": it is `<owner>_lambda_<P>`,
    with `P` the hash of its place, and a second copy has `_1` appended. Neither another
    lambda nor a closure the compiler made changes it, and its number does not matter. One
    whose number has no place counts as made by the compiler.
  - "lambdaSymbols: a uid under two owners keeps the smaller symbol", counted
    once in `dupOwners`.
  - "lambdaCensus counts the closures without a stable symbol": the closures
    code generation would name by their legacy symbol.
  - "typeKeyPair: the second lane is independent of the first": two records that differ only in a
    field name, `laneCollisionU` and `laneCollisionV`, get the same `typeKey` and the same first
    lane, but different second lanes, so their descriptor symbols differ; the first lane is
    `typeKey` less 2^32.
  - "typeDescSymbol": two 13-digit lowercase hexadecimal lanes, zero-padded.

Among what is not tested: `checkUnique`, `renderSpecKey` on its own, and
`crossOwners` of `lambdaSymbols`.

-}

import Array
import Compiler.Core.Id as Id
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Dict
import Expect
import Kv
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.IR.Mono.StableNames"
        [ test "tailSymbol" <|
            \_ ->
                ( StableNames.tailSymbol "go" 0 "M_f_$_12"
                , StableNames.tailSymbol "mono_inline$57" 3 "M_f_$_12"
                )
                    |> Expect.equal ( "_tail_go$0$M_f_$_12", "_tail_mono_inline$3$M_f_$_12" )
        , test "lazySymbol" <|
            \_ -> StableNames.lazySymbol 2 1 "M_view_$_7" |> Expect.equal "_lazy2$1$M_view_$_7"
        , test "legacy tail and lazy symbols" <|
            \_ ->
                ( StableNames.legacyTailSymbol "mono_inline$57" 159282
                , StableNames.legacyLazySymbol 2 "M_view_$_7" 4411
                )
                    |> Expect.equal ( "_tail_mono_inline$57_159282", "_lazy2_M_view_$_7_4411" )
        , test "displayName" <|
            \_ ->
                List.map StableNames.displayName [ "go", "mono_inline$57", "mono_cse$2", "go$pi3", "x12y", "a_", "acc$1", "123" ]
                    |> Expect.equal [ "go", "mono_inline", "mono_cse", "go_pi", "x12y", "a", "acc_dollar_", "" ]
        , test "names for locals that the compiler makes up are not Elm names" <|
            \_ ->
                [ StableNames.inlinePrefix, StableNames.csePrefix, StableNames.copySuffix ]
                    |> List.map (String.all (\c -> Char.isAlphaNum c || c == '_'))
                    |> Expect.equal [ False, False, False ]
        , test "specSymbol" <|
            \_ ->
                ( StableNames.specSymbol (Mono.Global home "+") 42
                , StableNames.specSymbol (Mono.Accessor "name") 3
                )
                    |> Expect.equal ( "Data_Thing__plus__$_42", "accessor_name_$_3" )
        , test "insertCafTag" <|
            \_ ->
                List.map StableNames.insertCafTag [ "M_x_$_123", "plain" ]
                    |> Expect.equal [ "M_x_caf_$_123", "plain_caf" ]
        , test "lambdaSymbol" <|
            \_ ->
                [ StableNames.lambdaSymbol "M_f_$_9" 77 0, StableNames.lambdaSymbol "M_f_$_9" 77 2, StableNames.madeLambdaSymbol "M_f_$_9" 2 ]
                    |> Expect.equal [ "M_f_$_9_lambda_77", "M_f_$_9_lambda_77_2", "M_f_$_9_lambda_w2" ]
        , test "legacyLambdaSymbol" <|
            \_ -> StableNames.legacyLambdaSymbol (Mono.AnonymousLambda home 12) |> Expect.equal "Data_Thing_lambda_12"
        , test "lambdaSymbols: closures the compiler made are counted, whatever the uid" <|
            \_ ->
                let
                    naming a b =
                        StableNames.lambdaSymbols registry
                            (Array.fromList [ Just (defineClosure 5 varX), Just (defineClosure a (closure b varX)), Nothing ])
                in
                ( Dict.toList (naming 9 3).symbols
                , Dict.toList (naming 2 40).symbols
                , (naming 9 3).dupOwners
                )
                    |> Expect.equal
                        ( [ ( 3, "Data_Thing_g_$_777_lambda_w0" ), ( 9, "Data_Thing_g_$_777_lambda_w1" ) ]
                        , [ ( 2, "Data_Thing_g_$_777_lambda_w1" ), ( 40, "Data_Thing_g_$_777_lambda_w0" ) ]
                        , 0
                        )
        , test "lambdaSymbols: a source lambda is named by its place" <|
            \_ ->
                let
                    -- The symbols of the closures `closures`, each a uid and the source lambda, one inside the next.
                    naming places closures =
                        let
                            nested =
                                List.foldr (\( uid, lam ) body -> fromSource lam (closure uid body)) varX closures
                        in
                        StableNames.lambdaSymbols { registry | lambdaPlaces = Dict.fromList places }
                            (Array.fromList [ Nothing, Just (Mono.MonoDefine nested fnTy) ])
                            |> .symbols
                            |> Dict.toList

                    symbolAt place =
                        "Data_Thing_g_$_777_lambda_" ++ String.fromInt (StableHash.finish (StableHash.string place StableHash.init))
                in
                Expect.all
                    [ \_ ->
                        naming [ ( 5, "M.g#0" ), ( 6, "M.g#1" ) ] [ ( 1, Just 5 ), ( 2, Just 6 ), ( 3, Just 5 ), ( 4, Nothing ) ]
                            |> Expect.equal
                                [ ( 1, symbolAt "M.g#0" ++ "_1" )
                                , ( 2, symbolAt "M.g#1" )
                                , ( 3, symbolAt "M.g#0" )
                                , ( 4, "Data_Thing_g_$_777_lambda_w0" )
                                ]
                    , \_ -> naming [ ( 9, "M.g#1" ) ] [ ( 2, Just 9 ) ] |> Expect.equal [ ( 2, symbolAt "M.g#1" ) ]
                    , \_ -> naming [] [ ( 2, Just 9 ) ] |> Expect.equal [ ( 2, "Data_Thing_g_$_777_lambda_w0" ) ]
                    ]
                    ()
        , test "lambdaSymbols: a uid under two owners keeps the smaller symbol" <|
            \_ ->
                let
                    named =
                        { registry | symbols = Array.fromList [ "Data_Thing_z_$_1", "Data_Thing_a_$_2" ] }

                    naming =
                        StableNames.lambdaSymbols named
                            (Array.fromList [ Just (defineClosure 4 varX), Just (defineClosure 4 varX) ])
                in
                ( Dict.toList naming.symbols, naming.dupOwners )
                    |> Expect.equal ( [ ( 4, "Data_Thing_a_$_2_lambda_w0" ) ], 1 )
        , test "typeKeyPair: the second lane is independent of the first" <|
            \_ ->
                let
                    recordOf name =
                        Mono.mRecord (Dict.fromList [ ( name, Mono.MInt ) ])

                    u =
                        recordOf laneCollisionU

                    v =
                        recordOf laneCollisionV

                    ( ua, ub ) =
                        StableNames.typeKeyPair u

                    ( va, vb ) =
                        StableNames.typeKeyPair v
                in
                Expect.all
                    [ \_ -> Expect.equal (StableNames.typeKey u) (StableNames.typeKey v)
                    , \_ -> Expect.equal ua va
                    , \_ -> Expect.equal (StableNames.typeKey u) (ua + 4294967296)
                    , \_ -> Expect.notEqual ub vb
                    , \_ -> Expect.notEqual (StableNames.typeDescSymbol ( ua, ub )) (StableNames.typeDescSymbol ( va, vb ))
                    ]
                    ()
        , test "typeDescSymbol" <|
            \_ ->
                List.map StableNames.typeDescSymbol [ ( 0, 1 ), ( 4503599627370495, 3266724855075490 ) ]
                    |> Expect.equal
                        [ "__eco_type_0000000000000_0000000000001"
                        , "__eco_type_fffffffffffff_b9b11a690d2a2"
                        ]
        , test "lambdaCensus counts the closures without a stable symbol" <|
            \_ ->
                let
                    nodes =
                        Array.fromList [ Just (defineClosure 5 varX), Just (defineClosure 9 (closure 3 varX)), Nothing ]
                in
                ( StableNames.lambdaCensus (StableNames.lambdaSymbols registry nodes).symbols nodes
                , StableNames.lambdaCensus Dict.empty nodes
                )
                    |> Expect.equal ( 1, 3 )
        , test "assignSpecSymbols: a symbol depends only on its key" <|
            \_ ->
                let
                    run tokens entries =
                        let
                            hasher =
                                { member =
                                    \m c ->
                                        ( Maybe.withDefault "?"
                                            (List.head
                                                (List.filterMap
                                                    (\( k, t ) ->
                                                        if k == m then
                                                            Just t

                                                        else
                                                            Nothing
                                                    )
                                                    tokens
                                                )
                                            )
                                        , c
                                        )
                                , getType = \_ _ -> Nothing
                                , putType = \_ _ c -> c
                                }

                            keys =
                                Array.fromList (List.map Just entries)

                            ( reg, _, _ ) =
                                StableNames.assignSpecSymbols { keyToken = \_ t c -> StableNames.typeToken hasher t c, fullMember = String.fromInt } () keys (\_ -> True) (registryOf entries)
                        in
                        reg.symbols

                    fun m =
                        Mono.mFunction (Mono.LSet [ m ]) [ Mono.MInt ] Mono.MString

                    first =
                        run [ ( 1, "Mx" ) ] [ ( Mono.Global home "f", fun 1 ), ( Mono.Global home "g", Mono.MInt ) ]

                    second =
                        run [ ( 7, "Mx" ) ] [ ( Mono.Global home "h", Mono.MFloat ), ( Mono.Global home "g", Mono.MString ), ( Mono.Global home "f", fun 7 ) ]

                    other =
                        run [ ( 1, "My" ) ] [ ( Mono.Global home "f", fun 1 ) ]
                in
                Expect.all
                    [ \_ -> Expect.equal (Array.get 0 first) (Array.get 2 second)
                    , \_ -> Expect.notEqual (Array.get 0 first) (Array.get 0 other)
                    , \_ -> Expect.notEqual (Array.get 1 first) (Array.get 1 second)
                    , \_ ->
                        case Array.get 0 first of
                            Just sym ->
                                Expect.equal True
                                    (String.startsWith "Data_Thing_f_$_" sym
                                        && String.all Char.isDigit (String.dropLeft 15 sym)
                                        && String.length sym
                                        > 15
                                    )

                            Nothing ->
                                Expect.fail "no symbol"
                    ]
                    ()
        , test "assignSpecSymbols: clashing hashes are told apart in key order" <|
            \_ ->
                let
                    hasher =
                        { member = \_ c -> ( "same", c )
                        , getType = \_ _ -> Nothing
                        , putType = \_ _ c -> c
                        }

                    entries =
                        [ ( Mono.Global home "f", Mono.mFunction (Mono.LSet [ 2 ]) [ Mono.MInt ] Mono.MInt )
                        , ( Mono.Global home "f", Mono.mFunction (Mono.LSet [ 1 ]) [ Mono.MInt ] Mono.MInt )
                        , ( Mono.Global home "d", Mono.MInt )
                        ]

                    ( reg, _, clashes ) =
                        StableNames.assignSpecSymbols { keyToken = \_ t c -> StableNames.typeToken hasher t c, fullMember = String.fromInt }
                            ()
                            (Array.fromList (List.map Just entries))
                            (\i -> i /= 2)
                            (registryOf entries)
                in
                case Array.toList reg.symbols of
                    [ s0, s1, s2 ] ->
                        Expect.all
                            [ \_ -> Expect.equal (s1 ++ "_1") s0
                            , \_ -> Expect.equal "" s2
                            , \_ -> Expect.equal 1 clashes
                            ]
                            ()

                    syms ->
                        Expect.fail ("unexpected symbols: " ++ String.join ", " syms)
        , test "derived symbols" <|
            \_ ->
                let
                    named =
                        { registry | symbols = Array.fromList [ "Data_Thing_f_$_5" ] }
                in
                ( StableNames.cafSymbols named [ ( 0, 3 ) ] named.symbols |> Array.toList
                , StableNames.cafSymbols { registry | symbols = Array.empty } [ ( 0, 3 ) ] Array.empty |> Array.toList
                , StableNames.setSymbol 1 "x" (Array.fromList [ "a", "b" ]) |> Array.toList
                )
                    |> Expect.equal
                        ( [ "Data_Thing_f_$_5", "", "", "Data_Thing_f_caf_$_5" ]
                        , []
                        , [ "a", "x" ]
                        )
        , test "legacySymbolCount" <|
            \_ ->
                StableNames.legacySymbolCount (Array.fromList [ Just (), Just (), Nothing ]) registry
                    |> Expect.equal 1
        , test "symbolOf" <|
            \_ ->
                List.map (StableNames.symbolOf registry) [ 0, 1, 2 ]
                    |> Expect.equal [ "Data_Thing_f_$_0", "Data_Thing_g_$_777", "Data_Thing_h_$_2" ]
        ]


{-| A closure numbered `uid`, of one `String` parameter `x`, around `body`.
-}
closure : Int -> Mono.MonoExpr -> Mono.MonoExpr
closure uid body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Nothing
        , lssMember = Nothing
        , captures = []
        , params = [ ( "x", Mono.MString ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        fnTy


{-| Returns a closure of `closure` as one made from the source lambda `lam`, if it is one.
-}
fromSource : Maybe Int -> Mono.MonoExpr -> Mono.MonoExpr
fromSource lam expr =
    case expr of
        Mono.MonoClosure info body t ->
            Mono.MonoClosure { info | srcLambda = Maybe.map Id.fromComparable lam } body t

        _ ->
            expr


{-| A define whose expression is `closure uid body`.
-}
defineClosure : Int -> Mono.MonoExpr -> Mono.MonoNode
defineClosure uid body =
    Mono.MonoDefine (closure uid body) fnTy


{-| The parameter `x` of `closure`, as an expression.
-}
varX : Mono.MonoExpr
varX =
    Mono.MonoVarLocal "x" Mono.MString


{-| The type `String -> String`, which `closure` gives its closures.
-}
fnTy : Mono.MonoType
fnTy =
    Mono.mFunction Mono.topLegacy [ Mono.MString ] Mono.MString


{-| The module `Data.Thing`, whose symbols start with `Data_Thing`.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "Data.Thing"


{-| Three specs: 0 has an empty symbol, 1 a set one, and 2 lies past the end
of `symbols`.
-}
registry : Mono.SpecializationRegistry
registry =
    { nextId = 3
    , mapping = Mono.specKeyMapEmpty
    , reverseMapping =
        Array.fromList
            [ Just ( Mono.Global home "f", Mono.MInt )
            , Just ( Mono.Global home "g", Mono.MInt )
            , Just ( Mono.Global home "h", Mono.MInt )
            ]
    , countByGlobal = Kv.empty
    , lambdaPlaces = Dict.empty
    , unfiled = Array.empty
    , unitModules = Dict.empty
    , symbols = Array.fromList [ "", "Data_Thing_g_$_777" ]
    }


{-| A registry holding `entries` at SpecIds 0, 1, ..., with no symbols.
-}
registryOf : List ( Mono.Global, Mono.MonoType ) -> Mono.SpecializationRegistry
registryOf entries =
    List.foldl (\( g, t ) reg -> Tuple.second (Registry.getOrCreateSpecId g t reg)) Registry.emptyRegistry entries


{-| A field name that collides with `laneCollisionV` in the first lane of `StableHash`: both are
six characters long and lead from any one state to the same state. Record types that differ only
in these two names so have the same `typeKey`.

The pair was found by lattice reduction on the differences of the code points. It depends on the
primes and multipliers of that lane, so another pair is needed if they change.

-}
laneCollisionU : String
laneCollisionU =
    "鰠鰠鰠鰠鰠鰠"


{-| The field name that collides with `laneCollisionU`.
-}
laneCollisionV : String
laneCollisionV =
    "鳉鰆鯛鬈鲢鯡"
