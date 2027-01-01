module TestLogic.LocalOpt.TypePreservation exposing
    ( Violation
    , expectTypePreservation
    )

{-| Every expression typed optimization produces carries a stored type, and
the monomorphizer reads those stored types when it specializes the program.
This module checks that the stored types of one program agree in the places
where they can be compared without running type inference again.

`expectTypePreservation` takes the program as a source module, runs it through
typed optimization with `TestLogic.TestPipeline.runToTypedOpt`, and walks the
expressions of every definition and recursive group in the resulting local
graph. As it goes it keeps an environment of the local names in scope,
each with the type recorded where it is bound: function parameters,
tail-recursive definitions and their parameters, `let` definitions (in their
own bodies too, for a recursive one), destructured names, and the names a
recursive group defines, which its members refer to as `VarCycle`. Types are
compared with `TestLogic.LocalOpt.Typed.TypeEq.alphaEqStrict`, under which a
type variable matches only another type variable. A `let` definition can be used
at several types, and each use carries its own (TOPT\_006), so there the use has to be
an instance of the recorded type (`TypeEq.isInstanceOf`).

The check reports:

  - a use of a function parameter, or of a name destructured from one, whose
    type differs from the type recorded for the name in the environment;
  - a use of a `let` definition, or of a name destructured from one, whose type
    is not an instance of the type recorded for the name;
  - a reference to a value or function of a recursive group (`VarCycle`)
    whose type differs from the type recorded for that name;
  - a kernel reference whose type differs from that kernel's entry in the
    kernel type environment PostSolve built;
  - a case branch, held inline in the decision tree or reached by a jump,
    whose type differs from the type of the case; the branch is still walked
    into, so a violation inside it is reported too;
  - a literal whose type is not its fixed type: `()` for unit, and
    `Basics.Bool`, `Basics.Float`, `Char.Char` and `String.String` for the
    others. An `Int` literal is not checked, since it may be typed `number`;
  - a tail-recursive definition (`TailDef`), top-level or in a `let`, whose
    stored type is not the function type built from its parameters' types
    followed by its body's type, compared as one type so that a type variable
    is renamed alike in every position. This catches a parameter
    with a type other than the definition's, a body whose type is not what is
    left of the definition's type after its parameters, and a stored type
    that holds only the result type;
  - a top-level tail-recursive definition, in a recursive group, whose stored
    type is not the annotation type checking gave its name;
  - a `Destruct` whose type is not that of the expression it is around;
  - a `TailCall` whose type is not what is left of the type of the function it
    calls after the arguments it passes.

Among what is not checked: global references against their annotations, the
type of a `Def` or of a function expression against its parameters and body,
the result type of a call, and the types of `let`, `if` and the
remaining expressions, which are only walked into. A local variable with no
entry in the environment, or a kernel with no entry in the kernel type
environment, passes. Nodes that hold no expression, such as those of ports,
constructors and effect managers, are not visited.

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Alias
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Type.KernelTypes as KernelTypes
import Data.Map
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Expect
import Maybe.Extra as Maybe
import TestLogic.LocalOpt.Typed.TypeEq as TypeEq
import TestLogic.TestPipeline as Pipeline



-- ============================================================================
-- TYPES
-- ============================================================================


{-| One disagreement the check found between a stored type and the type it
should agree with.

`exprKind` names what disagreed: `"VarLocal"`, `"TrackedVarLocal"`,
`"VarKernel"`, `"Inline"` for a case branch held in the decision tree,
`"Jump target n"` for the jump target numbered `n`, `"VarCycle"`,
`"TailDef"`, `"TailDef annotation"`, `"Destruct"`, `"TailCall"`, or the kind of
literal.

`storedType` is the type on the expression and `expectedType` the type it was
compared with. `"TailDef"` is the other way round: the definition's stored type
is `expectedType`, and the type built from its parameters and body is
`storedType`.

`context` is the module and name of the global the expression is in, without
the package, followed by `Def <name>` or `TailDef <name>` for each definition
the walk entered on the way, whether in a `let` or in a recursive group, all
separated by spaces.

-}
type alias Violation =
    { exprKind : String
    , storedType : Can.Type Name
    , expectedType : Can.Type Name
    , details : String
    , context : String
    }


{-| What the walk knows at an expression.

`locals` maps each local name in scope, and each name of the recursive group
being checked, to what is known where it is bound. `annotations` are the
annotations of the module's top-level names.

-}
type alias TypeEnv =
    { locals : Dict Name.Name Binding
    , kernelEnv : KernelTypes.KernelTypeEnv
    , annotations : Dict Name.Name (Can.Annotation Name)
    }


{-| The type recorded where a name is bound. `general` says that the name can be
used at any instance of it, as a `let` definition can and a parameter cannot.
-}
type alias Binding =
    { tipe : Can.Type Name
    , general : Bool
    }



-- ============================================================================
-- MAIN TEST FUNCTION
-- ============================================================================


{-| Runs `srcModule` through typed optimization and passes when the check
finds no violation in the local graph. It fails with the pipeline's message
when typed optimization does not complete, and otherwise with a report listing
every violation found.
-}
expectTypePreservation : Src.Module -> Expect.Expectation
expectTypePreservation srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err msg ->
            Expect.fail msg

        Ok artifacts ->
            let
                env =
                    { locals = Dict.empty
                    , kernelEnv = artifacts.kernelEnv
                    , annotations = artifacts.annotations
                    }

                violations =
                    checkLocalGraph env artifacts.localGraph
            in
            if List.isEmpty violations then
                Expect.pass

            else
                Expect.fail (formatViolations violations)



-- ============================================================================
-- LOCAL GRAPH CHECKING
-- ============================================================================


{-| Returns the violations found in every node of a local graph, each labelled
with the name of its global.
-}
checkLocalGraph : TypeEnv -> TOpt.LocalGraph Name -> List Violation
checkLocalGraph env (TOpt.LocalGraph data) =
    Data.Map.foldl
        (\global node acc ->
            let
                context =
                    globalToString global
            in
            checkNode env context node ++ acc
        )
        []
        data.nodes


{-| Returns a global's module and name joined by a dot, without the package.
-}
globalToString : TOpt.Global -> String
globalToString (TOpt.Global home name) =
    case home of
        ModuleName.Canonical _ moduleName ->
            moduleName ++ "." ++ name


{-| Returns the violations in one node.

A definition has its expression checked. A recursive group has each of
its values and definitions checked with every name the group defines added to
the environment, a value with the type of its expression and a definition with
its declared type, for the `VarCycle` references among them; and each of its
tail-recursive definitions has its stored type compared with its name's
annotation, when it has one. Any other node has nothing to check.

-}
checkNode : TypeEnv -> String -> TOpt.Node Name -> List Violation
checkNode env context node =
    case node of
        TOpt.Define expr _ _ ->
            checkExpr env context expr

        TOpt.TrackedDefine _ expr _ _ ->
            checkExpr env context expr

        TOpt.Cycle _ values defs _ ->
            let
                cycleEnv =
                    List.foldl
                        (\( name, valExpr ) e ->
                            { e | locals = Dict.insert name { tipe = TOpt.typeOf valExpr, general = False } e.locals }
                        )
                        env
                        values

                defEnv =
                    List.foldl
                        (\def e ->
                            let
                                ( name, defType ) =
                                    getDefNameAndType def
                            in
                            { e | locals = Dict.insert name { tipe = defType, general = False } e.locals }
                        )
                        cycleEnv
                        defs
            in
            List.concatMap (\( _, valExpr ) -> checkExpr defEnv context valExpr) values
                ++ List.concatMap (checkDef defEnv context) defs
                ++ List.concatMap (checkTailDefAnnotation env context) defs

        _ ->
            []



-- ============================================================================
-- EXPRESSION CHECKING
-- ============================================================================


{-| Returns the violations in `expr` and the expressions under it, with `env`
giving the local names in scope.

Seven kinds of expression are compared with something: a local variable or a
recursive-group reference with its type in `env`, a kernel reference with the
kernel type environment, a case's branches with the case's type (through
`checkDecider` and `checkJumps`), a literal other than `Int` with its
fixed type, a destructuring with the expression it is around, and a tail call with
the result of the function in `env`. A tail-recursive definition in a `let` is compared too, by
`checkDef`. A local variable, group reference or kernel with no entry passes.
Functions and destructuring add the names they bind to `env` for their
bodies, and a `let` adds its name for its own body and the body that follows
it. Every other expression is only walked into. References to globals, enums,
boxes and `Debug`, accessors, shaders and `Int` literals are not checked at
all.

-}
checkExpr : TypeEnv -> String -> TOpt.Expr Name -> List Violation
checkExpr env context expr =
    case expr of
        TOpt.Bool _ _ meta ->
            checkLiteralType context "Bool" meta.tipe (Can.TType ModuleName.basics "Bool" [])

        TOpt.Int _ _ _ _ ->
            []

        TOpt.Float _ _ meta ->
            checkLiteralType context "Float" meta.tipe (Can.TType ModuleName.basics "Float" [])

        TOpt.Chr _ _ meta ->
            checkLiteralType context "Chr" meta.tipe (Can.TType ModuleName.char "Char" [])

        TOpt.Str _ _ meta ->
            checkLiteralType context "Str" meta.tipe (Can.TType ModuleName.string "String" [])

        TOpt.Unit meta ->
            checkLiteralType context "Unit" meta.tipe Can.TUnit

        TOpt.VarLocal name meta ->
            checkUse env context "VarLocal" name meta.tipe

        TOpt.TrackedVarLocal _ name meta ->
            checkUse env context "TrackedVarLocal" name meta.tipe

        TOpt.VarKernel _ prefix home name meta ->
            let
                tipe =
                    meta.tipe
            in
            case KernelTypes.lookup prefix home name env.kernelEnv of
                Just kernelType ->
                    if TypeEq.alphaEqStrict tipe kernelType then
                        []

                    else
                        [ violation context "VarKernel" tipe kernelType ("Kernel '" ++ home ++ "." ++ name ++ "' type doesn't match KernelTypeEnv (strict)") ]

                Nothing ->
                    []

        TOpt.VarGlobal _ _ _ ->
            []

        TOpt.Function _ params body _ ->
            let
                extendedEnv =
                    { env
                        | locals =
                            List.foldl
                                (\( name, paramType ) acc -> Dict.insert name { tipe = paramType, general = False } acc)
                                env.locals
                                params
                    }
            in
            checkExpr extendedEnv context body

        TOpt.TrackedFunction _ params body _ ->
            let
                extendedEnv =
                    { env
                        | locals =
                            List.foldl
                                (\( A.At _ name, paramType ) acc -> Dict.insert name { tipe = paramType, general = False } acc)
                                env.locals
                                params
                    }
            in
            checkExpr extendedEnv context body

        TOpt.Call _ func args _ ->
            checkExpr env context func
                ++ List.concatMap (checkExpr env context) args

        TOpt.TailCall name args meta ->
            (case Dict.get name env.locals |> Maybe.andThen (\bound -> resultAfter (List.length args) bound.tipe) of
                Just resultType ->
                    if TypeEq.alphaEqStrict meta.tipe resultType then
                        []

                    else
                        [ violation context "TailCall" meta.tipe resultType ("Tail call of '" ++ name ++ "' doesn't have the function's result type (strict)") ]

                Nothing ->
                    []
            )
                ++ List.concatMap (\( _, argExpr ) -> checkExpr env context argExpr) args

        TOpt.Let _ def body _ ->
            let
                ( defName, defType ) =
                    getDefNameAndType def

                extendedEnv =
                    { env | locals = Dict.insert defName { tipe = defType, general = True } env.locals }
            in
            checkDef extendedEnv context def
                ++ checkExpr extendedEnv context body

        TOpt.Destruct destructor body meta ->
            let
                (TOpt.Destructor destructName path destructMeta) =
                    destructor

                general =
                    Dict.get (rootOf path) env.locals |> Maybe.map .general |> Maybe.withDefault True

                extendedEnv =
                    { env | locals = Dict.insert destructName { tipe = destructMeta.tipe, general = general } env.locals }
            in
            (if TypeEq.alphaEqStrict meta.tipe (TOpt.typeOf body) then
                []

             else
                [ violation context "Destruct" meta.tipe (TOpt.typeOf body) ("Destructuring that binds '" ++ destructName ++ "' doesn't have the type of its body (strict)") ]
            )
                ++ checkExpr extendedEnv context body

        TOpt.If branches else_ _ ->
            let
                checkBranch ( cond, body ) =
                    checkExpr env context cond
                        ++ checkExpr env context body
            in
            List.concatMap checkBranch branches
                ++ checkExpr env context else_

        TOpt.Case _ _ decider jumps meta ->
            let
                tipe =
                    meta.tipe
            in
            checkDecider env context tipe decider
                ++ checkJumps env context tipe jumps

        TOpt.List _ items _ ->
            List.concatMap (checkExpr env context) items

        TOpt.Access recordExpr _ _ _ ->
            checkExpr env context recordExpr

        TOpt.Update _ recordExpr updates _ ->
            checkExpr env context recordExpr
                ++ Data.Map.foldl (\_ updateExpr acc -> checkExpr env context updateExpr ++ acc) [] updates

        TOpt.Record fields _ ->
            Dict.foldl (\_ fieldExpr acc -> checkExpr env context fieldExpr ++ acc) [] fields

        TOpt.TrackedRecord _ fields _ ->
            Data.Map.foldl (\_ fieldExpr acc -> checkExpr env context fieldExpr ++ acc) [] fields

        TOpt.Tuple _ e1 e2 rest _ ->
            checkExpr env context e1
                ++ checkExpr env context e2
                ++ List.concatMap (checkExpr env context) (Maybe.toList rest)

        TOpt.VarEnum _ _ _ _ ->
            []

        TOpt.VarBox _ _ _ ->
            []

        TOpt.VarCycle _ _ name meta ->
            case Dict.get name env.locals of
                Just envType ->
                    if TypeEq.alphaEqStrict meta.tipe envType.tipe then
                        []

                    else
                        [ violation context "VarCycle" meta.tipe envType.tipe ("Recursive-group reference '" ++ name ++ "' type doesn't match its definition (strict)") ]

                Nothing ->
                    []

        TOpt.VarDebug _ _ _ _ _ ->
            []

        TOpt.Accessor _ _ _ ->
            []

        TOpt.Shader _ _ _ _ ->
            []



{-| Returns a violation if a local variable is used at a type that its binding does
not allow. `kind` is the constructor of the use.
-}
checkUse : TypeEnv -> String -> String -> Name -> Can.Type Name -> List Violation
checkUse env context kind name tipe =
    case Dict.get name env.locals of
        Just bound ->
            if bound.general then
                if TypeEq.isInstanceOf bound.tipe tipe then
                    []

                else
                    [ violation context kind tipe bound.tipe ("Variable '" ++ name ++ "' type is no instance of its binding's") ]

            else if TypeEq.alphaEqStrict tipe bound.tipe then
                []

            else
                [ violation context kind tipe bound.tipe ("Variable '" ++ name ++ "' type doesn't match binding (strict)") ]

        Nothing ->
            []


{-| Returns what is left of a function type after its first `n` arguments, or `Nothing` if it
has fewer. An alias counts as the type it stands for.
-}
resultAfter : Int -> Can.Type Name -> Maybe (Can.Type Name)
resultAfter n tipe =
    if n <= 0 then
        Just tipe

    else
        case tipe of
            Can.TLambda _ _ result ->
                resultAfter (n - 1) result

            Can.TAlias _ _ args aliasType ->
                resultAfter n (Alias.dealias args aliasType)

            _ ->
                Nothing


{-| Returns the local name that a path starts at.
-}
rootOf : TOpt.Path -> Name
rootOf path =
    case path of
        TOpt.Index _ _ inner ->
            rootOf inner

        TOpt.Field _ inner ->
            rootOf inner

        TOpt.Unbox inner ->
            rootOf inner

        TOpt.Root name ->
            name



-- ============================================================================
-- DEF CHECKING
-- ============================================================================


{-| Returns the violations in a definition's body, with the definition's name
added to `context`.

A tail-recursive definition's stored type is compared with the function type
built from its parameters' types and its body's type, and its body is checked
with its own name and its parameters added to `env`. A plain definition's body
is checked with `env` as given; the callers have already added its own name, so
that a recursive definition's references to itself are checked.

-}
checkDef : TypeEnv -> String -> TOpt.Def Name -> List Violation
checkDef env context def =
    case def of
        TOpt.Def _ name expr _ ->
            checkExpr env (context ++ " Def " ++ name) expr

        TOpt.TailDef _ name params expr defType _ ->
            let
                envWithSelf =
                    { env | locals = Dict.insert name { tipe = defType, general = True } env.locals }

                extendedEnv =
                    List.foldl
                        (\( A.At _ paramName, paramType ) e ->
                            { e | locals = Dict.insert paramName { tipe = paramType, general = False } e.locals }
                        )
                        envWithSelf
                        params

                builtType =
                    List.foldr (\( _, paramType ) acc -> Can.TLambda TypeIds.NoArrow paramType acc) (TOpt.typeOf expr) params

                tailDefContext =
                    context ++ " TailDef " ++ name
            in
            (if TypeEq.alphaEqStrict builtType defType then
                []

             else
                [ violation tailDefContext "TailDef" builtType defType "Parameter and body types don't make up the TailDef's stored type (strict)" ]
            )
                ++ checkExpr extendedEnv tailDefContext expr


{-| Returns a violation when `def` is a tail-recursive definition of a
top-level recursive group whose stored type differs from the annotation of
its name in `env.annotations`. A plain definition, or a name with no
annotation, gives nothing.
-}
checkTailDefAnnotation : TypeEnv -> String -> TOpt.Def Name -> List Violation
checkTailDefAnnotation env context def =
    case def of
        TOpt.TailDef _ name _ _ defType _ ->
            case Dict.get name env.annotations of
                Just (Can.Forall _ annotationType) ->
                    if TypeEq.alphaEqStrict defType annotationType then
                        []

                    else
                        [ violation (context ++ " TailDef " ++ name) "TailDef annotation" defType annotationType "TailDef's stored type doesn't match its annotation (strict)" ]

                Nothing ->
                    []

        TOpt.Def _ _ _ _ ->
            []



-- ============================================================================
-- DECIDER CHECKING
-- ============================================================================


{-| Returns the violations in the inline leaves of a case's decision tree,
each checked against `expectedType`, the type of the case. Jump leaves give
nothing here; `checkJumps` checks their targets.
-}
checkDecider : TypeEnv -> String -> Can.Type Name -> TOpt.Decider (TOpt.Choice Name) -> List Violation
checkDecider env context expectedType decider =
    case decider of
        TOpt.Leaf choice ->
            checkChoice env context expectedType choice

        TOpt.Chain _ success failure ->
            checkDecider env context expectedType success
                ++ checkDecider env context expectedType failure

        TOpt.FanOut _ options fallback ->
            List.concatMap (\( _, d ) -> checkDecider env context expectedType d) (NE.toList options)
                ++ checkDecider env context expectedType fallback


{-| Returns the violations for one leaf of a decision tree.

An inline branch whose type does not match `expectedType` under
`alphaEqStrict` gives a violation, and is then checked like any other
expression either way. A jump leaf gives nothing here, because the target it
names is checked by `checkJumps`.

-}
checkChoice : TypeEnv -> String -> Can.Type Name -> TOpt.Choice Name -> List Violation
checkChoice env context expectedType choice =
    case choice of
        TOpt.Inline expr ->
            let
                exprType =
                    TOpt.typeOf expr
            in
            (if TypeEq.alphaEqStrict exprType expectedType then
                []

             else
                [ violation context "Inline" exprType expectedType "Inline expression type doesn't match Case result type (strict)" ]
            )
                ++ checkExpr env context expr

        TOpt.Jump _ ->
            []


{-| Returns the violations in a case's jump targets, the branches its decision
tree reaches by `Jump`, each checked against `expectedType` as `checkChoice`
checks an inline branch.
-}
checkJumps : TypeEnv -> String -> Can.Type Name -> List ( Int, TOpt.Expr Name ) -> List Violation
checkJumps env context expectedType jumps =
    List.concatMap
        (\( idx, expr ) ->
            let
                exprType =
                    TOpt.typeOf expr
            in
            (if TypeEq.alphaEqStrict exprType expectedType then
                []

             else
                [ violation context ("Jump target " ++ String.fromInt idx) exprType expectedType "Jump target type doesn't match Case result type (strict)" ]
            )
                ++ checkExpr env context expr
        )
        jumps



-- ============================================================================
-- HELPER FUNCTIONS
-- ============================================================================


{-| Returns the name a definition binds and its declared type.
-}
getDefNameAndType : TOpt.Def Name -> ( Name.Name, Can.Type Name )
getDefNameAndType def =
    case def of
        TOpt.Def _ name _ tipe ->
            ( name, tipe )

        TOpt.TailDef _ name _ _ tipe _ ->
            ( name, tipe )


{-| Returns a violation of kind `kind` when the literal type `actual` does not
match `expected` under `alphaEqStrict`.
-}
checkLiteralType : String -> String -> Can.Type Name -> Can.Type Name -> List Violation
checkLiteralType context kind actual expected =
    if TypeEq.alphaEqStrict actual expected then
        []

    else
        [ violation context kind actual expected "Literal type mismatch" ]


{-| Builds a `Violation` for an expression of kind `kind` found in `context`.
-}
violation : String -> String -> Can.Type Name -> Can.Type Name -> String -> Violation
violation context kind stored expected details =
    { exprKind = kind
    , storedType = stored
    , expectedType = expected
    , details = details
    , context = context
    }



-- ============================================================================
-- FORMATTING
-- ============================================================================


{-| Renders `violations` as one failure message: a header giving how many
there are, then each as `formatViolation` lays it out, separated by blank
lines.
-}
formatViolations : List Violation -> String
formatViolations violations =
    let
        header =
            "TOPT_004 violations: "
                ++ String.fromInt (List.length violations)
                ++ " type preservation issue(s)\n\n"
    in
    header ++ (violations |> List.map formatViolation |> String.join "\n\n")


{-| Renders one violation: where it was found and what kind of expression it
is, then the stored type, the expected type and the details, one per line.
-}
formatViolation : Violation -> String
formatViolation v =
    "TOPT_004 violation in "
        ++ v.context
        ++ " ("
        ++ v.exprKind
        ++ "):\n  stored:   "
        ++ typeToString v.storedType
        ++ "\n  expected: "
        ++ typeToString v.expectedType
        ++ "\n  details:  "
        ++ v.details


{-| Renders a type for a failure message.

A named type is written in full as `author/package:Module.Name` followed by its
arguments. An alias is written the same way followed by `(alias)`, without its
arguments. A record's fields are written in name order.

-}
typeToString : Can.Type Name -> String
typeToString tipe =
    case tipe of
        Can.TVar name ->
            name

        Can.TType (ModuleName.Canonical pkg mod) name args ->
            let
                prefix =
                    Tuple.first pkg ++ "/" ++ Tuple.second pkg ++ ":" ++ mod ++ "."
            in
            if List.isEmpty args then
                prefix ++ name

            else
                prefix ++ name ++ " " ++ String.join " " (List.map typeToStringParens args)

        Can.TLambda _ a b ->
            typeToStringParens a ++ " -> " ++ typeToString b

        Can.TRecord fields ext ->
            let
                fieldStrs =
                    Dict.toList fields
                        |> List.map (\( k, Can.FieldType _ t ) -> k ++ " : " ++ typeToString t)
                        |> String.join ", "
            in
            case ext of
                Nothing ->
                    "{ " ++ fieldStrs ++ " }"

                Just extName ->
                    "{ " ++ extName ++ " | " ++ fieldStrs ++ " }"

        Can.TUnit ->
            "()"

        Can.TTuple a b cs ->
            "( " ++ String.join ", " (List.map typeToString (a :: b :: Maybe.toList cs)) ++ " )"

        Can.TAlias (ModuleName.Canonical pkg mod) name _ _ ->
            Tuple.first pkg ++ "/" ++ Tuple.second pkg ++ ":" ++ mod ++ "." ++ name ++ " (alias)"


{-| Renders a type as `typeToString` does, in parentheses when it is a
function type or a named type with arguments, as an argument position needs.
-}
typeToStringParens : Can.Type Name -> String
typeToStringParens tipe =
    case tipe of
        Can.TLambda _ _ _ ->
            "(" ++ typeToString tipe ++ ")"

        Can.TType _ _ (_ :: _) ->
            "(" ++ typeToString tipe ++ ")"

        _ ->
            typeToString tipe
