module Compiler.IR.MonoJoinNumbersTest exposing (suite)

{-| Pins `Mono.joinNumbersChanged` and the two ways the registry files a demand
(LSS\_010, MONO\_040; plans/incremental-front-end-05-skip-global-phase.md, "Order
dependence of the global phase").

The spec key treats an open number (`MVar _ CNumber`) as `Int`, so demands
with an open number and with `Int` at one position share one spec. The join
keeps `Int`, whichever arrives first, and reports a change only when an open
number became `Int`.

The solver joins demands only past a spec budget (`lss.maxSpecsPerGlobal`,
`Registry.getOrCreateSpecIdKeyed`), and it closes a demand's open numbers before
it files it, so there the number join has work only where completing a spec
reopened a number. Without a budget, the default, it files a demand with
`Registry.getOrCreateSpecIdExact`, which never touches the stored type.

What the tests establish:

  - An open number joined with `Int` is `Int`, changed; `Int` joined with an
    open number is `Int`, unchanged. So the join of the two, in either order,
    is `Int`.
  - Inside a function type, a list and a custom type the same holds position by
    position, and the annotations of the first argument are kept.
  - Two open numbers, or an open number and `Float`, are left as they are.
  - `getOrCreateSpecIdKeyed` stores the same type for the two demands in either
    order, and `getOrCreateSpecIdExact` leaves the stored type of a hit as it is,
    even after it was rewritten.
  - `getOrCreateSpecIdExact` records the same type for two demands that have one
    key and differ in a boxed variable's id, a ⊤'s code, or a set's kind.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Expect
import Test exposing (Test)


n : Mono.MonoType
n =
    Mono.MVar TypeIds.firstMVarId Mono.CNumber


task : Mono.MonoType -> Mono.MonoType
task a =
    Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Platform") "Task" [ Mono.MString, a ]


fn : Mono.LambdaSetAnno -> Mono.MonoType -> Mono.MonoType
fn anno a =
    Mono.mFunction anno [ Mono.mList a ] (task a)


global : Mono.Global
global =
    Mono.Global (ModuleName.Canonical ( "author", "project" ) "Main") "f"


suite : Test
suite =
    Test.describe "joinNumbersChanged — open number meets Int"
        [ Test.test "N then Int gives Int, changed" <|
            \() -> Mono.joinNumbersChanged n Mono.MInt |> Expect.equal ( True, Mono.MInt )
        , Test.test "Int then N gives Int, unchanged" <|
            \() -> Mono.joinNumbersChanged Mono.MInt n |> Expect.equal ( False, Mono.MInt )
        , Test.test "nested: either order ends at the Int type, annotations of the first kept" <|
            \() ->
                Expect.all
                    [ \_ -> Mono.joinNumbersChanged (fn (Mono.LSet [ 1 ]) n) (fn (Mono.LSet [ 2 ]) Mono.MInt) |> Expect.equal ( True, fn (Mono.LSet [ 1 ]) Mono.MInt )
                    , \_ -> Mono.joinNumbersChanged (fn (Mono.LSet [ 1 ]) Mono.MInt) (fn (Mono.LSet [ 2 ]) n) |> Expect.equal ( False, fn (Mono.LSet [ 1 ]) Mono.MInt )
                    ]
                    ()
        , Test.test "N and N, N and Float are left alone" <|
            \() ->
                Expect.all
                    [ \_ -> Mono.joinNumbersChanged n n |> Tuple.first |> Expect.equal False
                    , \_ -> Mono.joinNumbersChanged n Mono.MFloat |> Expect.equal ( False, n )
                    ]
                    ()
        , Test.test "past a budget: the stored type does not depend on which demand came first" <|
            \() ->
                let
                    file a b =
                        case Registry.getOrCreateSpecIdKeyed global Mono.MInt a Registry.emptyRegistry of
                            ( _, reg, _ ) ->
                                case Registry.getOrCreateSpecIdKeyed global Mono.MInt b reg of
                                    ( sid, reg1, _ ) ->
                                        Registry.lookupSpecKey sid reg1
                in
                Expect.equal [ Just ( global, Mono.MInt ), Just ( global, Mono.MInt ) ] [ file n Mono.MInt, file Mono.MInt n ]
        , Test.test "without a budget: a hit neither joins nor reports a change" <|
            \() ->
                case Registry.getOrCreateSpecIdExact global (fn (Mono.LSet [ 1 ]) Mono.MInt) Registry.emptyRegistry of
                    ( sid, reg, created ) ->
                        let
                            rewritten =
                                Registry.updateRegistryType sid (fn (Mono.LTop 0) Mono.MInt) reg
                        in
                        case Registry.getOrCreateSpecIdExact global (fn (Mono.LSet [ 1 ]) Mono.MInt) rewritten of
                            ( sid2, reg2, hit ) ->
                                Expect.equal
                                    ( ( sid, Registry.CreatedNew ), Registry.HitIdentical, Just ( global, fn (Mono.LTop 0) Mono.MInt ) )
                                    ( ( sid2, created ), hit, Registry.lookupSpecKey sid reg2 )
        , Test.test "without a budget: a new spec stores the key's canonical type, not the demand's own" <|
            \() ->
                let
                    stored : Mono.LambdaSetAnno -> Mono.MonoType -> Maybe ( Mono.Global, Mono.MonoType )
                    stored anno a =
                        case Registry.getOrCreateSpecIdExact global (fn anno a) Registry.emptyRegistry of
                            ( sid, reg, _ ) ->
                                Registry.lookupSpecKey sid reg

                    boxed : Int -> Mono.MonoType
                    boxed k =
                        Mono.MVar (List.foldl (\_ v -> Id.succ v) TypeIds.firstMVarId (List.repeat k ())) Mono.CEcoValue
                in
                Expect.equal
                    ( stored (Mono.LTop 0) (boxed 0), stored (Mono.LSet [ 1 ]) Mono.MInt )
                    ( stored (Mono.LTop 12) (boxed 3), stored (Mono.LPartial [ 1 ]) n )
        ]
