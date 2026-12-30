module Compiler.IR.MonoJoinNumbersTest exposing (suite)

{-| Tests `Mono.joinNumbersChanged` and the two functions that file a demand for
a specialization in `Compiler.IR.Mono.Registry`. If the type stored for a
specialization showed which of its demands came first, the compiler's output
could depend on the order in which it happened to meet them.

A specialization's key treats an open number (`MVar _ CNumber`) as `Int`, so a
demand with an open number and a demand with `Int` at the same position share
one specialization. `joinNumbersChanged` combines their types: it keeps `Int`,
whichever of the two has it, and reports a change only when an open number
became `Int`. `getOrCreateSpecIdKeyed` joins each later demand into the stored
type. `getOrCreateSpecIdExact` stores the key's canonical type when it creates a
specialization, and leaves the stored type alone after that. The solver engine
uses `getOrCreateSpecIdKeyed` only past the budget `lss.maxSpecsPerGlobal`, which
is off by default. The engine closes a demand's open numbers to `Int` before it
files the demand, so in the engine the number join is meant for a stored type in
which completing the specialization reopened a number.

What the tests establish:

  - An open number joined with `Int` is `Int`, changed; `Int` joined with an
    open number is `Int`, unchanged.
  - The same holds for a number inside a list and a custom type in a function
    type, and the annotation of the first argument is kept.
  - Two open numbers give no change, and an open number joined with `Float`
    stays as it is.
  - `getOrCreateSpecIdKeyed` stores `Int` for a demand with an open number and
    one with `Int`, in either order.
  - A second demand through `getOrCreateSpecIdExact` gets the same `SpecId` and
    `HitIdentical`, and leaves the stored type as it is after
    `updateRegistryType` has replaced that type.
  - `getOrCreateSpecIdExact` stores the same type for two demands that differ in
    a boxed variable's id and the provenance code of an `LTop`, and for two that
    differ in `Int` against an open number and `LSet` against `LPartial`.

Among what is not tested: tuples and records, two function types of different
shapes, and joining lambda sets in `getOrCreateSpecIdKeyed`.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Expect
import Test exposing (Test)


{-| An open number: a type variable with the `CNumber` constraint.
-}
n : Mono.MonoType
n =
    Mono.MVar TypeIds.firstMVarId Mono.CNumber


{-| Returns the type `Task String a`.
-}
task : Mono.MonoType -> Mono.MonoType
task a =
    Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Platform") "Task" [ Mono.MString, a ]


{-| Returns the function type `List a -> Task String a`, with `anno` on its arrow.
-}
fn : Mono.LambdaSetAnno -> Mono.MonoType -> Mono.MonoType
fn anno a =
    Mono.mFunction anno [ Mono.mList a ] (task a)


{-| The definition the registry tests file their demands under.
-}
global : Mono.Global
global =
    Mono.Global (ModuleName.Canonical ( "author", "project" ) "Main") "f"


{-| The join tests, then the registry tests.
-}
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
