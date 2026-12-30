module TestLogic.Monomorphize.NoCEcoValueInUserFunctions exposing (expectNoResidualNumberVars, Violation)

{-| Checks that monomorphization leaves no `number` type variable,
`MVar _ CNumber`, in the types of a program's nodes and expressions. Such a
variable has not been decided between `Int` and `Float`, which generated code
holds as different raw values, so it must not reach code generation.

A `CEcoValue` variable is allowed, in the types of user functions and closures
too, whatever this module's name suggests. As `Compiler.IR.Mono` describes
`Constraint`, it stands for a value that is boxed and may reach code
generation, and a type variable that nothing fixes keeps one.

`Compiler.Monomorphize.Prune` closes a residual number variable to `MInt`. It
looks for one with the node walk `Compiler.IR.Mono.Traverse.anyNodeType`, and a
type that walk missed would be neither closed nor seen by a check that uses the
same walk. The walk here is therefore written independently of it.

The caller supplies the program. It is compiled with
`TestLogic.TestPipeline.runToMono`, under `Config.default` (the solver
engine). The check looks at these types, at any depth inside them:

  - the type of every node, and the parameter types of a `MonoTailFunc`;
  - the type of every expression in every node body, as `Mono.typeOf` gives
    it, including closure captures, `let` definitions and case branches held
    inline in a decision tree or in its jump list;
  - the parameter types of every closure and of every local `MonoTailDef`.

Among what is not checked: the types written on decision-tree and
destructuring paths and on call and closure metadata, a constructor's field
types, the registry's types, `CEcoValue` variables, the graph of the
substitution engine, and the graph after global optimization.

@docs expectNoResidualNumberVars, Violation

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Data.NonEmptyList as NE
import Dict
import Expect exposing (Expectation)
import Hash
import TestLogic.TestPipeline as Pipeline


{-| One type holding a residual number variable. `context` says where it is,
starting with `SpecId` and the node's index in the graph, and `message` gives
the type.
-}
type alias Violation =
    { context : String
    , message : String
    }


{-| Compiles `srcModule` with `TestLogic.TestPipeline.runToMono` and passes when
no type the module docstring lists holds an `MVar _ CNumber`, failing with
every such type otherwise. A failed compilation fails with the pipeline's
message.
-}
expectNoResidualNumberVars : Src.Module -> Expectation
expectNoResidualNumberVars srcModule =
    case Pipeline.runToMono srcModule of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { monoGraph } ->
            case checkGraph monoGraph of
                [] ->
                    Expect.pass

                violations ->
                    Expect.fail (formatViolations violations)


{-| Returns the violations in every node of the graph, in SpecId order.
-}
checkGraph : Mono.MonoGraph -> List Violation
checkGraph (Mono.MonoGraph data) =
    List.concatMap
        (\( specId, maybeNode ) ->
            case maybeNode of
                Just node ->
                    checkNode ("SpecId " ++ String.fromInt specId) node

                Nothing ->
                    []
        )
        (Array.toIndexedList data.nodes)


{-| Returns the violations in `node`: its own type, a tail function's
parameters, and the expressions of its body.
-}
checkNode : String -> Mono.MonoNode -> List Violation
checkNode ctx node =
    checkType ctx "node type" (Mono.nodeType node)
        ++ (case node of
                Mono.MonoDefine expr _ ->
                    checkExpr ctx expr

                Mono.MonoTailFunc params expr _ ->
                    checkParams ctx params ++ checkExpr ctx expr

                Mono.MonoPortIncoming expr _ ->
                    checkExpr ctx expr

                Mono.MonoPortOutgoing expr _ ->
                    checkExpr ctx expr

                _ ->
                    []
           )


{-| Returns the violations in `expr`'s own type and in every expression inside
it, with closure and tail-definition parameters.
-}
checkExpr : String -> Mono.MonoExpr -> List Violation
checkExpr ctx expr =
    checkType ctx "expression type" (Mono.typeOf expr)
        ++ (case expr of
                Mono.MonoClosure info body _ ->
                    checkParams (ctx ++ " closure") info.params
                        ++ List.concatMap (\( _, e, _ ) -> checkExpr ctx e) info.captures
                        ++ checkExpr (ctx ++ " closure") body

                Mono.MonoLet def body _ ->
                    (case def of
                        Mono.MonoDef _ bound ->
                            checkExpr ctx bound

                        Mono.MonoTailDef name params bound ->
                            checkParams (ctx ++ " taildef=" ++ name) params
                                ++ checkExpr (ctx ++ " taildef=" ++ name) bound
                    )
                        ++ checkExpr ctx body

                Mono.MonoCase _ _ decider jumps _ ->
                    checkDecider ctx decider
                        ++ List.concatMap (\( _, e ) -> checkExpr ctx e) jumps

                Mono.MonoIf branches final _ ->
                    List.concatMap (\( c, t ) -> checkExpr ctx c ++ checkExpr ctx t) branches
                        ++ checkExpr ctx final

                Mono.MonoCall _ fn args _ _ ->
                    checkExpr ctx fn ++ List.concatMap (checkExpr ctx) args

                Mono.MonoTailCall _ namedArgs _ ->
                    List.concatMap (\( _, a ) -> checkExpr ctx a) namedArgs

                Mono.MonoDestruct _ inner _ ->
                    checkExpr ctx inner

                Mono.MonoList _ items _ ->
                    List.concatMap (checkExpr ctx) items

                Mono.MonoRecordCreate fields _ ->
                    List.concatMap (\( _, e ) -> checkExpr ctx e) fields

                Mono.MonoRecordAccess inner _ _ ->
                    checkExpr ctx inner

                Mono.MonoRecordUpdate inner updates _ ->
                    checkExpr ctx inner ++ List.concatMap (\( _, e ) -> checkExpr ctx e) updates

                Mono.MonoTupleCreate _ items _ ->
                    List.concatMap (checkExpr ctx) (Mono.tupleToList items)

                _ ->
                    []
           )


{-| Returns the violations in the case branches held inline at the leaves of
`decider`. A `Jump` leaf gives none; its branch is in the jump list.
-}
checkDecider : String -> Mono.Decider Mono.MonoChoice -> List Violation
checkDecider ctx decider =
    case decider of
        Mono.Leaf (Mono.Inline expr) ->
            checkExpr (ctx ++ " inline-leaf") expr

        Mono.Leaf (Mono.Jump _) ->
            []

        Mono.Chain _ yes no ->
            checkDecider ctx yes ++ checkDecider ctx no

        Mono.FanOut _ edges fallback ->
            List.concatMap (\( _, d ) -> checkDecider ctx d) (NE.toList edges)
                ++ checkDecider ctx fallback


{-| Returns one violation for each parameter whose type holds a residual
number variable.
-}
checkParams : String -> List ( String, Mono.MonoType ) -> List Violation
checkParams ctx params =
    List.concatMap (\( name, t ) -> checkType (ctx ++ " param=" ++ name) "parameter type" t) params


{-| Returns a violation when `monoType`, described as `what`, holds an
`MVar _ CNumber` at any depth.
-}
checkType : String -> String -> Mono.MonoType -> List Violation
checkType ctx what monoType =
    if hasNumberVar monoType then
        [ { context = ctx
          , message = "residual number var in " ++ what ++ ": " ++ Debug.toString monoType
          }
        ]

    else
        []


{-| Tells whether `monoType` holds an `MVar _ CNumber` at any depth.
-}
hasNumberVar : Mono.MonoType -> Bool
hasNumberVar monoType =
    case monoType of
        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MList inner ->
            hasNumberVar (Hash.value inner)

        Mono.MFunction _ args result ->
            List.any (\t -> hasNumberVar (Hash.value t)) args || hasNumberVar (Hash.value result)

        Mono.MTuple elems ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Mono.tupleToList elems)

        Mono.MRecord fields ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Dict.values fields)

        Mono.MCustom _ _ args ->
            List.any (\t -> hasNumberVar (Hash.value t)) args

        _ ->
            False


{-| Returns the failure message for `violations`: a header giving their count,
then each violation's context and message, separated by blank lines.
-}
formatViolations : List Violation -> String
formatViolations violations =
    "residual number vars found ("
        ++ String.fromInt (List.length violations)
        ++ "):\n\n"
        ++ (violations
                |> List.map (\v -> v.context ++ ": " ++ v.message)
                |> String.join "\n\n"
           )
