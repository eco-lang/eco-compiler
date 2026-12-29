module TestLogic.Type.StampAndInternTest exposing (suite)

{-| Tests, on the standard catalogue of test programs, that the arrow-root stamping with interning
(`Compiler.Type.SolverRoots.stampAndInternNodes`) stamps every node type exactly as `stampArrowRoots`
does, interns every stamped type with the id its variable's entry gives it, and lets
`TypeTable.internStamped` give the type-table ids `TypeTable.intern` gives
(`TestLogic.Type.StampAndIntern`). A program that does not get through PostSolve fails.

The negative control runs the same check with a stamping that interns correctly but returns the node
types unstamped, on a program with function-typed nodes, and expects it to report problems.

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Parse.Module as Parse
import Compiler.Type.SolverRoots as SolverRoots
import Compiler.Type.SolverSnapshot exposing (SolverState)
import Compiler.Type.State.Ground as Ground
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
unstamping : SolverState -> Ground.Table -> Array (Maybe (Can.Type Name)) -> Array (Maybe Vars.Variable) -> ( Array (Maybe (Can.Type Name)), TypeIntern.TypeIds )
unstamping state ground nodeTypes nodeVars =
    ( nodeTypes, Tuple.second (SolverRoots.stampAndInternNodes state ground nodeTypes nodeVars) )


{-| A program whose node types include function types, which the unstamping stamper leaves without
their solver roots.
-}
controlSource : String
controlSource =
    "module Test exposing (..)\n\nimport Basics exposing (..)\n\n\napply f x =\n    f x\n\n\ntestValue =\n    apply (\\n -> n + 1) 41\n"
