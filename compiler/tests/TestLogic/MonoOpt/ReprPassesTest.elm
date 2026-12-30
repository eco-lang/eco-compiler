module TestLogic.MonoOpt.ReprPassesTest exposing (suite)

{-| Some representation passes change how values of some custom types are held,
and a value that two parts of a program then hold differently is a miscompile.
A build does not look for that by default (`repr.validate` is off), so these
tests compile the standard `SourceIR` catalogue with the check on.

The passes, which `allOn` switches on whatever the defaults are, are wrapper
erasure, also of wrappers of an Int, Float or Char; the nullable form of
`Maybe` and of user types of the same shape; the folding of a `case` on a known
constructor; and the return of small custom types through `$sret` functions.
`Compiler.Config.ReprConfig` describes each.

The fixture is the set of programs that
`SourceIR.Suite.StandardTestSuites.expectSuite` hands to an expectation.

What `suite` establishes for those programs:

  - under the solver engine (the default), the pipeline returns no error and
    generates MLIR without crashing. So `Steps.representation` found no erased
    wrapper type still mentioned and no two views of one value that the passes
    made disagree, and code generation met no test of `Just` left on a nullable
    value, on which it crashes;
  - under the substitution engine (bootstrap Stage 5's), the pipeline returns no
    error through global optimization, where it stops, and no type got a cheaper
    form, although the settings ask for it. That engine can give one value two
    types, so only the ordinary form is right (`Steps.representation`).
    `expectOrdinaryForms` says why the test goes no further.

Among what is not tested: that the check still holds after the known-constructor
and `$sret` passes, which run later; and running the programs, which the E2E
programs `test/elm/src/EraseWrapper*Test.elm`, `Nullable*Test.elm`,
`KnownCtorCaseTest.elm` and `SretCtorTest.elm` are for.

-}

import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| Returns `cfg` with the representation passes the module docstring lists, and
`repr.validate`, switched on. `sretResults` is switched on too, since
`repr.sretCtors` only extends it. `repr.taggedUnions` is left as `cfg` has it.
-}
allOn : Config.EcoConfig -> Config.EcoConfig
allOn cfg =
    let
        repr =
            cfg.repr
    in
    { cfg
        | sretResults = True
        , repr =
            { repr
                | eraseWrappers = True
                , eraseUnboxed = True
                , nullableMaybe = True
                , nullableUser = True
                , knownCtorCase = True
                , sretCtors = True
                , validate = True
            }
    }


{-| Passes when `srcModule` compiles to MLIR under `allOn cfg`, and fails with the
pipeline's message when it does not.
-}
expectReprPasses : Config.EcoConfig -> Src.Module -> Expectation
expectReprPasses cfg srcModule =
    case Pipeline.runToMlirWith (allOn cfg) srcModule of
        Ok _ ->
            Expect.pass

        Err msg ->
            Expect.fail ("Compilation failed with every representation pass on: " ++ msg)


{-| Passes when `srcModule` compiles through global optimization under `allOn cfg` and every
type keeps its ordinary form. MLIR
generation under the substitution engine crashes on two catalogue programs with
or without the representation passes ("cannot coerce i64 to f64", in the groups
"Mono refine coverage" and "Number through a compound field"), which is not this
suite's concern.
-}
expectOrdinaryForms : Config.EcoConfig -> Src.Module -> Expectation
expectOrdinaryForms cfg srcModule =
    case Pipeline.runToGlobalOptWith (allOn cfg) srcModule of
        Ok { optimizedMonoGraph } ->
            let
                (Mono.MonoGraph { repr }) =
                    optimizedMonoGraph
            in
            ( Mono.layoutMapSize repr.erasedKeys, Mono.layoutMapSize repr.nullable, Mono.layoutMapSize repr.tagged )
                |> Expect.equal ( 0, 0, 0 )

        Err msg ->
            Expect.fail ("Compilation failed with every representation pass on: " ++ msg)


{-| The test group that compiles every program of the standard `SourceIR`
catalogue with the representation passes asked for, under both engines.
-}
suite : Test
suite =
    Test.describe "Representation passes (plans/constructor-representation-levels.md)"
        [ StandardTestSuites.expectSuite (expectReprPasses Pipeline.productionConfig) "compiles with every representation pass on (solver)"
        , StandardTestSuites.expectSuite (expectOrdinaryForms Pipeline.stage5Config) "keeps every value in its ordinary form (subst)"
        ]
