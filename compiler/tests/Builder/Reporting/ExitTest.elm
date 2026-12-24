module Builder.Reporting.ExitTest exposing (suite)

{-| Monomorphization can fail because of the program and not through a fault of the
compiler, and `Exit.toGenerateReport` tells the two apart by the start of the
message. Without these tests such a program could get a report that says "This is
likely a compiler bug" and asks the user to report it.

Each test makes the report for a `GenerateMonomorphizationError` and checks that
its text does not contain "compiler bug". The messages are written here, with the
prefixes the compiler gives them:

  - "STAGE ARITY LIMIT", for a closure with more parameters and captured
    variables than a closure can hold, as
    `Compiler.Pipeline.Steps.checkStageArity` starts it.
  - "polymorphic recursion cannot be monomorphized: ", for a recursion whose
    types grow without bound, as `Compiler.Monomorphize.Solver.Engine` starts
    it.

Among what is not tested: the rest of either report, the other messages about
the program, and that any other message does mention a compiler bug.

-}

import Builder.Reporting.Exit as Exit
import Builder.Reporting.Exit.Help as Help
import Compiler.Reporting.Doc as D
import Expect
import Test exposing (Test, describe, test)


{-| The tests of the two messages.
-}
suite : Test
suite =
    describe "monomorphization errors of the program are not reported as compiler bugs"
        [ notACompilerBug "STAGE ARITY LIMIT is not reported as a likely compiler bug"
            ("STAGE ARITY LIMIT\n" ++ "Main.f: closure stage needs 2100 slots")
        , notACompilerBug "polymorphic recursion is not reported as a likely compiler bug"
            ("polymorphic recursion cannot be monomorphized: Main.depth\n"
                ++ "  it calls itself, directly or through other definitions, at ever larger types"
            )
        ]


{-| Makes a test, named `label`, that the report for a `GenerateMonomorphizationError` carrying
`message` does not mention a compiler bug.
-}
notACompilerBug : String -> String -> Test
notACompilerBug label message =
    test label <|
        \_ ->
            Exit.makeToReport (Exit.MakeBadGenerate (Exit.GenerateMonomorphizationError message))
                |> Help.reportToDoc
                |> D.toString
                |> String.contains "compiler bug"
                |> Expect.equal False
                |> Expect.onFail ("a program condition is reported as a likely compiler bug: " ++ message)
