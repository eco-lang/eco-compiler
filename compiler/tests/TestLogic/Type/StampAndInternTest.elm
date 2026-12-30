module TestLogic.Type.StampAndInternTest exposing (suite)

{-| Tests `Compiler.Type.SolverRoots.stampAndInternNodes`, which writes solver roots into the arrows
of a module's node types and interns the results for the typed-graph encoder. A mistake in it could
put wrong types into a cached artifact without any report.

  - Each program of the standard catalogue gets through PostSolve and passes the three checks of
    `TestLogic.Type.StampAndIntern`: against `stampArrowRoots`, against the interner, and against
    the type table.
  - The negative control runs the same checks with a stamping that interns correctly but returns the
    node types unstamped, on a program with function-typed nodes, and expects some problem to be
    reported. It does not look at which.

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Parse.Module as Parse
import Compiler.Type.SolverRoots as SolverRoots
import Compiler.Type.SolverSnapshot exposing (SolverState)
import Expect
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Type.StampAndIntern as StampAndIntern


{-| The check over the standard catalogue, and the negative control.
-}
suite : Test
suite =
    Test.describe "Stamping with interning matches stampArrowRoots and the type table"
        [ StandardTestSuites.expectSuite StampAndIntern.expectStampAndIntern "stamps and interns as the encoder needs"
        , Test.test "an unstamping stamper is caught (negative control)" <|
            \_ ->
                case Parse.fromByteString (Parse.Package Pkg.core) controlSource of
                    Err _ ->
                        Expect.fail "the control program does not parse"

                    Ok srcModule ->
                        case StampAndIntern.problems unstamping srcModule of
                            Err msg ->
                                Expect.fail msg

                            Ok found ->
                                Expect.notEqual [] found
        ]


{-| Interns as the production stamping does but hands back the node types as they came in.
-}
unstamping : SolverState -> Array (Maybe (Can.Type Name)) -> Array (Maybe Vars.Variable) -> ( Array (Maybe (Can.Type Name)), TypeIntern.TypeIds )
unstamping state nodeTypes nodeVars =
    ( nodeTypes, Tuple.second (SolverRoots.stampAndInternNodes state nodeTypes nodeVars) )


{-| A program whose node types include function types, which the unstamping stamper leaves without
their solver roots.
-}
controlSource : String
controlSource =
    "module Test exposing (..)\n\nimport Basics exposing (..)\n\n\napply f x =\n    f x\n\n\ntestValue =\n    apply (\\n -> n + 1) 41\n"
