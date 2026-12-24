module TestLogic.Generate.CEcoValueLayout exposing (expectValidCEcoValueLayout)

{-| A checker for the rule that no type variable left open by
monomorphization decides how a value is laid out at run time, so that a
variable that does fails a test instead of reaching code generation unnoticed.

After monomorphization a `MonoType` can still contain a type variable, an
`MVar`, with one of two constraints (`Compiler.IR.Mono`,
`Constraint`). A `CEcoValue` variable that reaches the back end stands for a value
held as a boxed `!eco.value`, so it may remain, in a constructor field or a
function parameter too, without deciding a layout or a calling convention. A
`CNumber` variable is a `number` not yet decided between `Int` and `Float`,
which are stored unboxed and differently, so it would decide layout.
`Compiler.Monomorphize.Prune` must close every such variable before the graph
leaves monomorphization.

`expectValidCEcoValueLayout` runs a source module through the test pipeline as
far as monomorphization (`TestLogic.TestPipeline.runToMono`) and reports each
type that holds an `MVar _ CNumber`, at any depth, among:

  - each node's type, and the parameter types of tail functions;
  - each constructor node's field types, and the field types of every shape in
    the graph's `ctorShapes`;
  - the type of every expression in a node's body, as
    `Compiler.IR.Mono.Traverse.foldExpr` visits them (the inline
    leaves of a `case`'s decision tree included), the parameter types of each
    closure and let-bound tail definition, and the type of each destructor.

The walk is built on the expression walk, not on the type walk
(`anyNodeType` and `mapNodeTypes` of `Compiler.IR.Mono.Traverse`) that `Prune`
itself uses to close the variables, so it is an independent check of that closing.

Among what is not checked:

  - decision-tree and destructor path types, and call ABI records;
  - a `CEcoValue` variable that monomorphization found to be a number after
    stamping it. `Prune` closes those too, but the graph does not mark them;
  - where a `CEcoValue` variable appears.

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Dict
import Expect
import Hash
import TestLogic.TestPipeline as Pipeline


{-| Runs `srcModule` through the test pipeline to monomorphization and passes
when no type the walk visits holds an `MVar _ CNumber`.

A pipeline error fails with the pipeline's message, and found issues fail with
one issue per line.

-}
expectValidCEcoValueLayout : Src.Module -> Expect.Expectation
expectValidCEcoValueLayout srcModule =
    case Pipeline.runToMono srcModule of
        Err msg ->
            Expect.fail msg

        Ok { monoGraph } ->
            let
                issues =
                    collectCEcoValueLayoutIssues monoGraph
            in
            if List.isEmpty issues then
                Expect.pass

            else
                Expect.fail (String.join "\n" issues)



-- ============================================================================
-- RESIDUAL NUMBER VARIABLE CHECK
-- ============================================================================


{-| Returns the issues found in every node of the graph, each labelled with the
SpecId of its node, followed by those in the graph's constructor shapes.
-}
collectCEcoValueLayoutIssues : Mono.MonoGraph -> List String
collectCEcoValueLayoutIssues (Mono.MonoGraph data) =
    let
        nodeIssues =
            Array.foldl
                (\maybeNode ( specId, acc ) ->
                    case maybeNode of
                        Nothing ->
                            ( specId + 1, acc )

                        Just node ->
                            ( specId + 1, checkNode specId node ++ acc )
                )
                ( 0, [] )
                data.nodes
                |> Tuple.second

        shapeIssues =
            Mono.layoutMapValues data.ctorShapes
                |> List.concat
                |> List.concatMap (\shape -> checkTypes ("ctorShapes " ++ shape.name) shape.fieldTypes)
    in
    nodeIssues ++ shapeIssues


{-| Returns the issues in one node, labelled `SpecId <specId>`.
-}
checkNode : Int -> Mono.MonoNode -> List String
checkNode specId node =
    let
        context =
            "SpecId " ++ String.fromInt specId
    in
    case node of
        Mono.MonoDefine expr monoType ->
            checkType context monoType
                ++ checkExprTree context expr

        Mono.MonoTailFunc params expr monoType ->
            checkType context monoType
                ++ checkTypes (context ++ " parameter") (List.map Tuple.second params)
                ++ checkExprTree context expr

        Mono.MonoCtor _ ctorShape monoType ->
            checkTypes (context ++ " constructor field") ctorShape.fieldTypes
                ++ checkType context monoType

        Mono.MonoEnum _ _ _ monoType ->
            checkType context monoType

        Mono.MonoExtern monoType ->
            checkType context monoType

        Mono.MonoManagerLeaf _ monoType ->
            checkType context monoType

        Mono.MonoPortIncoming expr monoType ->
            checkType context monoType
                ++ checkExprTree context expr

        Mono.MonoPortOutgoing expr monoType ->
            checkType context monoType
                ++ checkExprTree context expr


{-| Returns the issues in every expression of `expr`, itself included, as
`checkOneExpr` finds them.
-}
checkExprTree : String -> Mono.MonoExpr -> List String
checkExprTree context expr =
    MonoTraverse.foldExpr (\e acc -> checkOneExpr context e ++ acc) [] expr


{-| Returns the issues held directly by one expression, not by its children: in its
type, in the parameter types of a closure or a let-bound tail definition, and in
the type of a destructor.
-}
checkOneExpr : String -> Mono.MonoExpr -> List String
checkOneExpr context expr =
    let
        extra =
            case expr of
                Mono.MonoClosure closureInfo _ _ ->
                    checkTypes (context ++ " closure parameter") (List.map Tuple.second closureInfo.params)

                Mono.MonoLet (Mono.MonoTailDef name params _) _ _ ->
                    checkTypes (context ++ " parameter of " ++ name) (List.map Tuple.second params)

                Mono.MonoDestruct (Mono.MonoDestructor name _ destructType) _ _ ->
                    checkType (context ++ " destructor " ++ name) destructType

                _ ->
                    []
    in
    checkType (context ++ " expression") (Mono.typeOf expr) ++ extra


{-| Returns the issues in each of `types`.
-}
checkTypes : String -> List Mono.MonoType -> List String
checkTypes context types =
    List.concatMap (checkType context) types


{-| Returns one issue, prefixed with `context`, if `monoType` holds an
`MVar _ CNumber` at any depth.
-}
checkType : String -> Mono.MonoType -> List String
checkType context monoType =
    if hasNumberVar monoType then
        [ context ++ ": residual number variable in a type that reaches code generation" ]

    else
        []


{-| Returns whether `monoType` holds an `MVar _ CNumber` at any depth.
-}
hasNumberVar : Mono.MonoType -> Bool
hasNumberVar monoType =
    case monoType of
        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MList elemType ->
            hasNumberVar (Hash.value elemType)

        Mono.MTuple elementTypes ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Mono.tupleToList elementTypes)

        Mono.MRecord fields ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Dict.values fields)

        Mono.MCustom _ _ typeArgs ->
            List.any (\t -> hasNumberVar (Hash.value t)) typeArgs

        Mono.MFunction _ paramTypes returnType ->
            List.any (\t -> hasNumberVar (Hash.value t)) paramTypes || hasNumberVar (Hash.value returnType)

        _ ->
            False
