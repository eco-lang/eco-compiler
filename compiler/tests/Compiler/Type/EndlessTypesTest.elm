module Compiler.Type.EndlessTypesTest exposing (suite)

{-| Tests that the type unifier (`Compiler.Type.Unify`) and the occurs check (`Compiler.Type.Occurs`) come to an end for every type
in the store, which they are given directly.

An _infinite type_ contains itself. The unifier follows the parts of two types before it joins them, so two infinite types would be
followed for ever.

  - Two infinite types that differ in how often they come round are given up as endless: of lists, of functions, of pairs and of
    records. So is a record whose other fields are the record itself.
  - Two records that extend one flexible variable, each with a field that the other lacks, are given up too. No type in the store is
    infinite there, but each step makes a new pair of such records. With a rigid variable they mismatch.
  - Two lists nested 700 deep, deeper than where the unifier starts to look for infinite types, unify, and so do two pairs of
    the same part nested 60 deep, which have 2^60 leaves when the shared parts are counted each time.
  - The occurs check finds the cycle in each of the infinite types, and none in the deep types, where it must
    neither use the stack nor count shared parts each time.

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Typed.TypeVars as Vars exposing (Content(..), FlatType(..), Mark(..), Variable)
import Compiler.Type.Occurs as Occurs
import Compiler.Type.State.IO as IO exposing (IO)
import Compiler.Type.Unify as Unify
import Compiler.Type.UnionFind as UF
import Dict
import Expect
import Test exposing (Test)


{-| All tests of the module.
-}
suite : Test
suite =
    Test.describe "Types without end"
        [ Test.describe "infinite types"
            (List.map
                (\( name, wrap ) ->
                    Test.test name <|
                        \_ ->
                            IO.unsafePerformIO (both (circle 2 wrap) (circle 3 wrap))
                                |> Expect.equal ( Unify.Endless, True, True )
                )
                [ ( "lists", list )
                , ( "functions", \v -> with (Structure Unit1) (\unit -> new (Structure (Fun1 unit v))) )
                , ( "pairs", \v -> new (Structure (Tuple1 v v Nothing)) )
                , ( "records", \v -> with (Structure EmptyRecord1) (\end -> new (Structure (Record1 (Dict.singleton "x" v) end))) )
                , ( "the other fields of a record", \v -> with (Structure Unit1) (\unit -> new (Structure (Record1 (Dict.singleton "x" unit) v))) )
                ]
            )
        , Test.test "two records that extend one flexible variable" <|
            \_ ->
                IO.unsafePerformIO (oneExtension (FlexVar Nothing))
                    |> Expect.equal ( Unify.Endless, False, False )
        , Test.test "two records that extend one rigid variable" <|
            \_ ->
                IO.unsafePerformIO (oneExtension (RigidVar "r"))
                    |> Expect.equal ( Unify.Mismatched, False, False )
        , Test.test "lists nested deep" <|
            \_ ->
                IO.unsafePerformIO (both (nest 700 list) (nest 700 list))
                    |> Expect.equal ( Unify.Unified, False, False )
        , Test.test "pairs of a shared part" <|
            \_ ->
                IO.unsafePerformIO (both (nest 60 pair) (nest 60 pair))
                    |> Expect.equal ( Unify.Unified, False, False )
        ]


{-| Makes two types and returns how their unification ends, and for each whether the occurs check found
a cycle in it before that.
-}
both : IO Variable -> IO Variable -> IO ( Unify.Outcome, Bool, Bool )
both makeA makeB s0 =
    let
        ( s1, a ) =
            makeA s0

        ( s2, b ) =
            makeB s1

        ( s3, cycleA ) =
            Occurs.occurs a s2

        ( s4, cycleB ) =
            Occurs.occurs b s3

        ( outcome, s5 ) =
            Unify.unifyOutcomeS a b s4
    in
    ( s5, ( outcome, cycleA, cycleB ) )


{-| A type that comes back to itself after `wrap` has been applied `n` times.
-}
circle : Int -> (Variable -> IO Variable) -> IO Variable
circle n wrap =
    new (FlexVar Nothing)
        |> IO.andThen
            (\start ->
                times n wrap start
                    |> IO.andThen
                        (\end ->
                            UF.get end
                                |> IO.andThen (\desc s -> ( UF.unionS start end desc s, start ))
                        )
            )


nest : Int -> (Variable -> IO Variable) -> IO Variable
nest n wrap =
    new (Structure Unit1) |> IO.andThen (times n wrap)


times : Int -> (Variable -> IO Variable) -> Variable -> IO Variable
times n wrap v s =
    if n <= 0 then
        ( s, v )

    else
        let
            ( s1, v1 ) =
                wrap v s
        in
        times (n - 1) wrap v1 s1


oneExtension : Content -> IO ( Unify.Outcome, Bool, Bool )
oneExtension content =
    with content
        (\ext ->
            with (Structure Unit1)
                (\unit ->
                    both
                        (new (Structure (Record1 (Dict.singleton "y" unit) ext)))
                        (new (Structure (Record1 (Dict.singleton "z" unit) ext)))
                )
        )


list : Variable -> IO Variable
list v =
    new (Structure (App1 ModuleName.list "List" [ v ]))


pair : Variable -> IO Variable
pair v =
    new (Structure (Tuple1 v v Nothing))


with : Content -> (Variable -> IO a) -> IO a
with content next =
    new content |> IO.andThen next


new : Content -> IO Variable
new content =
    UF.fresh (IO.makeDescriptor content 1 (Mark 2) Nothing)
