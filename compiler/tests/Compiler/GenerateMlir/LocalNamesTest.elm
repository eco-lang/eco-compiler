module Compiler.GenerateMlir.LocalNamesTest exposing (suite)

{-| Tests of what code generation knows of a local when its name is bound again.

The tables of `Compiler.GenerateMlir.Context` that are keyed by the names of locals are about the innermost binding of a
name. The tests establish that a new binding hides what every table says of an outer one, and that the outer one is
back after a destructuring.

-}

import Compiler.GenerateMlir.Context as Context exposing (Context)
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Dict
import Expect
import Mlir.Mlir exposing (MlirType(..))
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir: a name bound again"
        [ test "a parameter that is passed as its fields, and the parameters of a local function" <|
            \_ ->
                let
                    ctx : Context
                    ctx =
                        Context.addVarMapping "p" "%9" I64 split
                in
                ( Dict.keys ctx.splitAggParams, Dict.keys ctx.localEvaluatorParams, variable "p" ctx )
                    |> Expect.equal ( [ "q" ], [ "q" ], Just "%9" )
        , test "the variable around a destructuring is back after it" <|
            \_ ->
                Expr.generateExpr outer (Mono.MonoDestruct (Mono.MonoDestructor "p" (Mono.MonoRoot "q" Mono.MInt) Mono.MInt) (Mono.MonoVarLocal "p" Mono.MInt) Mono.MInt)
                    |> (\result -> ( result.resultVar, variable "p" result.ctx ))
                    |> Expect.equal ( "%q", Just "%p" )
        ]


variable : String -> Context -> Maybe String
variable name ctx =
    Dict.get name ctx.varMappings |> Maybe.map .ssaVar


{-| A context with the variables `p` and `q`.
-}
outer : Context
outer =
    Context.initContext (TablesRun.ofRegistry Registry.emptyRegistry) Mono.layoutMapEmpty
        |> Context.addVarMapping "p" "%p" I64
        |> Context.addVarMapping "q" "%q" I64


{-| `outer`, where something more is known of both variables.
-}
split : Context
split =
    let
        fields : Context.SplitParamInfo
        fields =
            { slots = [ ( "%1", I64 ) ]
            , split = Context.SplitTuple (Types.computeTupleLayout (Mono.T2 Mono.MInt Mono.MInt))
            }
    in
    { outer
        | splitAggParams = Dict.fromList [ ( "p", fields ), ( "q", fields ) ]
        , localEvaluatorParams = Dict.fromList [ ( "p", [ I64 ] ), ( "q", [ I64 ] ) ]
    }
