module Compiler.LocalOpt.Typed.Expression exposing
    ( Cycle, Annotations
    , optimize, optimizePotentialTailCall
    , destructArgs
    , findAnnotation, lookupAnnotationType
    , peelFunctionType
    )

{-| Monomorphization needs to know the type of every expression it specializes,
and this module lowers one expression of a definition into the typed optimized
AST of `Compiler.IR.Typed.Optimized` with that type attached.

A node of that AST carries a _meta_: a `Can.Type` and, where one is known, a
_solver variable_, the type checker's variable for the expression. Both are
looked up by canonical node id: the type of an expression or pattern in
_exprTypes_, and its solver variable in _exprVars_, as
`Compiler.IR.Typed.Canonical` describes. The typed canonical AST wraps only a
definition's top expression, so a sub-expression is wrapped with
`Compiler.Type.TypedCanonical.toTypedExpr` when it is reached. There is no
error value: a type, local name or annotation that is needed and missing
crashes the compiler.

A node is typed, in general, as the table types its expression. Among the
exceptions:

  - A local variable is typed by its binding, not its use: a binder (a
    function argument, a name bound in a pattern, a `let` or `let rec` name) is
    added to the local type environment of `Compiler.LocalOpt.Typed.Names`
    before its scope is lowered.
  - A reference to a name in the current `Cycle` is a `VarCycle` typed with the
    name's annotation.
  - `Char` and `String` literals, `()`, and `True` and `False` carry fixed types.
  - The operator of a binary operation that stays a call is typed from its
    operands and the result, and the `negate` of a unary minus from the result.
    Neither reference has a solver variable.
  - A `TailCall` is typed with the result type of the function it calls.

Four operators written as operators (a `Can.Binop`) are rewritten rather than
called. `&&` and `||` become an `If` with a synthesized `Bool` literal, so
that the right operand is evaluated only when needed. `|>` and `<|` become the
application they denote. The same operators used as values, as in
`List.foldl (&&)`, stay references to `Basics.and`, `Basics.or`, `Basics.apR`
and `Basics.apL`.

A function definition's patterns are lowered by `destructArgs` to one named
argument each and a list of `Destructor`s that bind the names inside the
patterns.

`optimizePotentialTailCall` lowers a function that may call itself. A call of
the function's own name in tail position, with as many arguments as the
function has parameters, becomes a `TailCall`, and a function with such a call
becomes a `TailDef`. The operands of a binary operation, a pipe included, are
not in tail position here.

@docs Cycle, Annotations
@docs optimize, optimizePotentialTailCall
@docs destructArgs
@docs findAnnotation, lookupAnnotationType
@docs peelFunctionType

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Type
import Compiler.IR.Source.Shader as Shader
import Compiler.IR.Typed.Canonical as TCan exposing (ExprTypes, ExprVars)
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.LocalOpt.Typed.Case as Case
import Compiler.LocalOpt.Typed.Names as Names
import Compiler.Type.KernelTypes as KernelTypes
import Compiler.Type.TypedCanonical as TCanBuild
import Data.Map
import Data.NonEmptyList as NE
import Data.Set as EverySet exposing (EverySet)
import Dict exposing (Dict)
import Maybe.Extra as Maybe
import System.Crash
import Utils.Main as Utils



-- ====== TYPES ======


{-| The top-level names whose references are lowered to `VarCycle` instead of
`VarGlobal`. The caller decides which names are in it.
-}
type alias Cycle =
    EverySet String Name.Name


{-| The type annotations of the module's top-level values, by name.

Lowering an expression takes only the type of a `VarCycle` from here, but it
crashes if a name it looks up has no entry.

-}
type alias Annotations =
    Dict Name (Can.Annotation Name)



-- ====== TYPE HELPERS ======


{-| Returns the curried function type taking `argTypes` in order and returning
`resultType`.
-}
buildFunctionType : List (Can.Type Name) -> Can.Type Name -> Can.Type Name
buildFunctionType argTypes resultType =
    List.foldr Can.tLambda resultType argTypes


{-| Returns what is left of `tipe` after removing `n` argument types from the
front. An alias of a function type counts as that function type while there are
arguments to remove, since a definition can take more arguments than its annotation
shows: with `type alias Step a = Int -> a`, two are gone from `Char -> Step a` to
`a`. It stops early at anything else, and returns that.
-}
peelFunctionType : Int -> Can.Type Name -> Can.Type Name
peelFunctionType n tipe =
    if n <= 0 then
        tipe

    else
        case tipe of
            Can.TLambda _ _ result ->
                peelFunctionType (n - 1) result

            Can.TAlias _ _ args aliasType ->
                peelFunctionType n (Type.dealias args aliasType)

            _ ->
                tipe


{-| The type `Basics.Bool`.
-}
boolType : Can.Type Name
boolType =
    Can.TType ModuleName.basics "Bool" []


{-| Builds a `Bool` literal of type `Bool` with solver variable `tv`. It is
used for the literal branch of a rewritten `&&` or `||`, given the variable of
the whole operator expression.
-}
boolLit : A.Region -> Bool -> Maybe Vars.Variable -> TOpt.Expr Name
boolLit region value tv =
    TOpt.Bool region value { tipe = boolType, tvar = tv }


{-| Returns the lowered function `optFn` applied to one more argument, `optArg`:
the lowering of `|>` and `<|`.

When `optFn` is already a `Call`, the argument is appended to its arguments, so
`x |> f a b` becomes the single call `f a b x`, the shape `f a b x` written
directly would give. A function that is not a `Call` gets a new one-argument
`Call` at `region`; an extended call keeps its own region. Either way the
call's meta is `tipe` and `tv`, the type and variable of the whole operator
expression.

-}
applyOneMore : A.Region -> Can.Type Name -> Maybe Vars.Variable -> TOpt.Expr Name -> TOpt.Expr Name -> TOpt.Expr Name
applyOneMore region tipe tv optFn optArg =
    case optFn of
        TOpt.Call callRegion callee callArgs _ ->
            TOpt.Call callRegion callee (callArgs ++ [ optArg ]) { tipe = tipe, tvar = tv }

        _ ->
            TOpt.Call region optFn [ optArg ] { tipe = tipe, tvar = tv }


{-| Returns the solver variable of the first `VarLocal targetName` in an
expression that has one recorded, or `Nothing` if no occurrence has one.
Record fields are searched in field-name order.

It is how a local function definition gets a solver variable for its function
type: the search runs over a `let` body for uses of the bound name, or over a
recursive definition's own body for a reference to its own name. The variable
found is the one recorded at that occurrence, so for a polymorphic `let`
function it is the variable of that one use. The search does not track scopes:
canonicalization rejects a local name that shadows another.

-}
findVarLocalTvar : Name -> ExprVars -> Can.Expr -> Maybe Vars.Variable
findVarLocalTvar targetName exprVars (A.At _ info) =
    case info.node of
        Can.VarLocal name ->
            if name == targetName then
                Array.get info.id exprVars |> Maybe.andThen identity

            else
                Nothing

        Can.VarTopLevel _ _ ->
            Nothing

        Can.VarKernel _ _ _ ->
            Nothing

        Can.VarForeign _ _ _ ->
            Nothing

        Can.VarCtor _ _ _ _ _ ->
            Nothing

        Can.VarDebug _ _ _ ->
            Nothing

        Can.VarOperator _ _ _ _ ->
            Nothing

        Can.Chr _ ->
            Nothing

        Can.Str _ ->
            Nothing

        Can.Int _ _ ->
            Nothing

        Can.Float _ ->
            Nothing

        Can.Accessor _ ->
            Nothing

        Can.Unit ->
            Nothing

        Can.Shader _ _ ->
            Nothing

        Can.Negate e ->
            findVarLocalTvar targetName exprVars e

        Can.Lambda _ body ->
            findVarLocalTvar targetName exprVars body

        Can.Access recordExpr _ ->
            findVarLocalTvar targetName exprVars recordExpr

        Can.Binop _ _ _ _ left right ->
            firstJust2 targetName exprVars left right

        Can.Call func args ->
            case findVarLocalTvar targetName exprVars func of
                Just v ->
                    Just v

                Nothing ->
                    firstJustList targetName exprVars args

        Can.List entries ->
            firstJustList targetName exprVars entries

        Can.Tuple a b rest ->
            case findVarLocalTvar targetName exprVars a of
                Just v ->
                    Just v

                Nothing ->
                    case findVarLocalTvar targetName exprVars b of
                        Just v ->
                            Just v

                        Nothing ->
                            firstJustList targetName exprVars (Maybe.toList rest)

        Can.Record fields ->
            firstJustList targetName exprVars (Data.Map.values fields)

        Can.Update recordExpr fieldUpdates ->
            case findVarLocalTvar targetName exprVars recordExpr of
                Just v ->
                    Just v

                Nothing ->
                    firstJustList targetName
                        exprVars
                        (List.map (\(Can.FieldUpdate _ e) -> e) (Data.Map.values fieldUpdates))

        Can.If branches final ->
            let
                tryBranch ( cond, branchExpr ) =
                    case findVarLocalTvar targetName exprVars cond of
                        Just v ->
                            Just v

                        Nothing ->
                            findVarLocalTvar targetName exprVars branchExpr
            in
            case firstJustMap tryBranch branches of
                Just v ->
                    Just v

                Nothing ->
                    findVarLocalTvar targetName exprVars final

        Can.Case scrutinee branches ->
            case findVarLocalTvar targetName exprVars scrutinee of
                Just v ->
                    Just v

                Nothing ->
                    firstJustMap
                        (\(Can.CaseBranch _ branchExpr) ->
                            findVarLocalTvar targetName exprVars branchExpr
                        )
                        branches

        Can.Let def body ->
            case findVarLocalTvarInDef targetName exprVars def of
                Just v ->
                    Just v

                Nothing ->
                    findVarLocalTvar targetName exprVars body

        Can.LetRec defs body ->
            case firstJustMap (findVarLocalTvarInDef targetName exprVars) defs of
                Just v ->
                    Just v

                Nothing ->
                    findVarLocalTvar targetName exprVars body

        Can.LetDestruct _ boundExpr body ->
            firstJust2 targetName exprVars boundExpr body


{-| Returns `findVarLocalTvar` over the body of a `let` definition.
-}
findVarLocalTvarInDef : Name -> ExprVars -> Can.Def -> Maybe Vars.Variable
findVarLocalTvarInDef targetName exprVars def =
    case def of
        Can.Def _ _ body ->
            findVarLocalTvar targetName exprVars body

        Can.TypedDef _ _ _ body _ ->
            findVarLocalTvar targetName exprVars body


{-| Returns the variable `findVarLocalTvar` finds in `a`, or else in `b`.
-}
firstJust2 : Name -> ExprVars -> Can.Expr -> Can.Expr -> Maybe Vars.Variable
firstJust2 targetName exprVars a b =
    case findVarLocalTvar targetName exprVars a of
        Just v ->
            Just v

        Nothing ->
            findVarLocalTvar targetName exprVars b


{-| Returns the variable `findVarLocalTvar` finds in the first expression of
`exprs` that has one.
-}
firstJustList : Name -> ExprVars -> List Can.Expr -> Maybe Vars.Variable
firstJustList targetName exprVars exprs =
    case exprs of
        [] ->
            Nothing

        e :: rest ->
            case findVarLocalTvar targetName exprVars e of
                Just v ->
                    Just v

                Nothing ->
                    firstJustList targetName exprVars rest


{-| Returns the first `Just` that `f` gives for an element of `list`, trying
them in order.
-}
firstJustMap : (a -> Maybe Vars.Variable) -> List a -> Maybe Vars.Variable
firstJustMap f list =
    case list of
        [] ->
            Nothing

        x :: rest ->
            case f x of
                Just v ->
                    Just v

                Nothing ->
                    firstJustMap f rest



-- ====== OPTIMIZE ======


{-| Lowers a typed canonical expression into a typed optimized expression,
registering dependencies and drawing fresh names in the tracker.

The module docstring says how nodes are typed. `exprTypes` and `exprVars` are
the tables for the sub-expressions. A reference to a top-level name in `cycle`
becomes a `VarCycle`, which is not registered as a dependency. The kernel type
environment and the module name are passed along but not read.

-}
optimize : KernelTypes.KernelTypeEnv -> Annotations -> ExprTypes -> ExprVars -> ModuleName.Canonical -> Cycle -> TCan.Expr -> Names.Tracker (TOpt.Expr Name)
optimize kernelEnv annotations exprTypes exprVars home cycle (A.At region texpr) =
    case texpr of
        TCan.TypedExpr { expr, tipe, tvar } ->
            optimizeExpr kernelEnv annotations exprTypes exprVars home cycle region tipe tvar expr


{-| Lowers the canonical expression `expr`, whose own type and solver variable
are `tipe` and `tvar`; `optimize` after unwrapping.
-}
optimizeExpr : KernelTypes.KernelTypeEnv -> Annotations -> ExprTypes -> ExprVars -> ModuleName.Canonical -> Cycle -> A.Region -> Can.Type Name -> Maybe Vars.Variable -> Can.Expr_ -> Names.Tracker (TOpt.Expr Name)
optimizeExpr kernelEnv annotations exprTypes exprVars home cycle region tipe tvar expr =
    case expr of
        Can.VarLocal name ->
            -- The type of this use. That of a `let` name's definition can be more general.
            Names.registerLocal name (TOpt.TrackedVarLocal region name { tipe = tipe, tvar = tvar })

        Can.VarTopLevel varHome name ->
            let
                defType =
                    lookupAnnotationType name annotations
            in
            if EverySet.member identity name cycle then
                Names.pure (TOpt.VarCycle region varHome name { tipe = defType, tvar = tvar })

            else
                Names.registerGlobal region varHome name tipe tvar

        Can.VarKernel kernelPrefix kernelHome name ->
            -- The use-site type, not one stored per kernel: a polymorphic kernel
            -- reached through several aliases can have a different type at each.
            Names.registerKernel kernelHome (TOpt.VarKernel region kernelPrefix kernelHome name { tipe = tipe, tvar = tvar })

        Can.VarForeign foreignHome name _ ->
            Names.registerGlobal region foreignHome name tipe tvar

        Can.VarCtor opts ctorHome name index _ ->
            Names.registerCtor region ctorHome (A.At region name) index opts tipe tvar

        Can.VarDebug debugHome name _ ->
            -- The use-site type, as for a kernel.
            Names.registerDebug name debugHome region tipe tvar

        Can.VarOperator _ opHome name _ ->
            -- Typed at its use site, not with the operator's scheme: the
            -- scheme's variables (`number` for `*`) would be read as the
            -- enclosing definition's variables of the same name downstream.
            Names.registerGlobal region opHome name tipe tvar

        Can.Chr chr ->
            Names.registerKernel Name.utils (TOpt.Chr region chr { tipe = Can.TType ModuleName.char "Char" [], tvar = tvar })

        Can.Str str ->
            Names.pure (TOpt.Str region str { tipe = Can.TType ModuleName.string "String" [], tvar = tvar })

        Can.Int int wide ->
            Names.pure (TOpt.Int region int wide { tipe = tipe, tvar = tvar })

        Can.Float float ->
            Names.pure (TOpt.Float region float { tipe = tipe, tvar = tvar })

        Can.List entries ->
            Names.traverse (optimize kernelEnv annotations exprTypes exprVars home cycle << TCanBuild.toTypedExpr exprTypes exprVars) entries
                |> Names.andThen (\optEntries -> Names.registerKernel Name.list (TOpt.List region optEntries { tipe = tipe, tvar = tvar }))

        Can.Negate subExpr ->
            let
                negateType =
                    buildFunctionType [ tipe ] tipe
            in
            Names.registerGlobal region ModuleName.basics Name.negate negateType Nothing
                |> Names.andThen
                    (\func ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars subExpr)
                            |> Names.map (\optSub -> TOpt.Call region func [ optSub ] { tipe = tipe, tvar = tvar })
                    )

        -- `&&`, `||`, `|>` and `<|` are rewritten as the module docstring
        -- describes.
        Can.Binop _ binopHome name _ left right ->
            let
                optimizeArg =
                    optimize kernelEnv annotations exprTypes exprVars home cycle << TCanBuild.toTypedExpr exprTypes exprVars

                lowerShortCircuit buildBranch =
                    optimizeArg left
                        |> Names.andThen
                            (\optLeft ->
                                optimizeArg right
                                    |> Names.map
                                        (\optRight ->
                                            let
                                                ( cond, thenE, elseE ) =
                                                    buildBranch optLeft optRight
                                            in
                                            TOpt.If [ ( cond, thenE ) ] elseE { tipe = tipe, tvar = tvar }
                                        )
                            )
            in
            if binopHome == ModuleName.basics && name == "and" then
                -- a && b  ==>  if a then b else False
                lowerShortCircuit
                    (\l r -> ( l, r, boolLit region False tvar ))

            else if binopHome == ModuleName.basics && name == "or" then
                -- a || b  ==>  if a then True else b
                lowerShortCircuit
                    (\l r -> ( l, boolLit region True tvar, r ))

            else if binopHome == ModuleName.basics && (name == "apR" || name == "apL") then
                -- a |> f  ==>  f a        f <| a  ==>  f a
                let
                    ( fnSide, argSide ) =
                        if name == "apR" then
                            ( right, left )

                        else
                            ( left, right )
                in
                optimizeArg fnSide
                    |> Names.andThen
                        (\optFn ->
                            optimizeArg argSide
                                |> Names.map (applyOneMore region tipe tvar optFn)
                        )

            else
                -- The operator reference is typed at this use, from the type
                -- checker's types for the two operand occurrences and the
                -- result type; its scheme (`number -> number -> number` for
                -- `*`) names variables that downstream passes would read as
                -- the enclosing definition's variables of the same name. The
                -- operand types come from the typed canonical nodes, not the
                -- optimized operands: a let-bound polymorphic local's optimized
                -- reference carries the local's generalized type, not its type
                -- at this use.
                let
                    useType =
                        Can.tLambda (typedExprType left) (Can.tLambda (typedExprType right) tipe)

                    typedExprType operand =
                        case TCanBuild.toTypedExpr exprTypes exprVars operand of
                            A.At _ (TCan.TypedExpr typed) ->
                                typed.tipe
                in
                optimizeArg left
                    |> Names.andThen
                        (\optLeft ->
                            optimizeArg right
                                |> Names.andThen
                                    (\optRight ->
                                        Names.registerGlobal region binopHome name useType Nothing
                                            |> Names.map
                                                (\optFunc ->
                                                    TOpt.Call region optFunc [ optLeft, optRight ] { tipe = tipe, tvar = tvar }
                                                )
                                    )
                        )

        Can.Lambda args body ->
            destructArgs exprTypes exprVars args
                |> Names.andThen
                    (\( argNamesWithTypes, destructors ) ->
                        let
                            argBindings =
                                List.map (\( A.At _ n, t ) -> ( n, t )) argNamesWithTypes

                            destructorBindings =
                                List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructors

                            allBindings =
                                argBindings ++ destructorBindings

                            bodyType =
                                peelFunctionType (List.length args) tipe
                        in
                        Names.withVarTypes allBindings
                            (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars body))
                            |> Names.map
                                (\obody ->
                                    let
                                        wrappedBody =
                                            List.foldr (wrapDestruct bodyType) obody destructors
                                    in
                                    TOpt.TrackedFunction Nothing argNamesWithTypes wrappedBody { tipe = tipe, tvar = tvar }
                                )
                    )

        Can.Call func args ->
            let
                optimizeArg =
                    optimize kernelEnv annotations exprTypes exprVars home cycle << TCanBuild.toTypedExpr exprTypes exprVars
            in
            optimizeArg func
                |> Names.andThen
                    (\optFunc ->
                        Names.traverse optimizeArg args
                            |> Names.map (\optArgs -> TOpt.Call region optFunc optArgs { tipe = tipe, tvar = tvar })
                    )

        Can.If branches final ->
            let
                optimizeBranch : ( Can.Expr, Can.Expr ) -> Names.Tracker ( TOpt.Expr Name, TOpt.Expr Name )
                optimizeBranch ( condition, thenExpr ) =
                    let
                        optCond =
                            optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars condition)

                        optThen =
                            optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars thenExpr)
                    in
                    optCond
                        |> Names.andThen (\c -> optThen |> Names.map (\t -> ( c, t )))
            in
            Names.traverse optimizeBranch branches
                |> Names.andThen
                    (\optBranches ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars final)
                            |> Names.map (\optFinal -> TOpt.If optBranches optFinal { tipe = tipe, tvar = tvar })
                    )

        Can.Let def body ->
            let
                ( defName, defType ) =
                    getDefNameAndType exprTypes def

                defNodeTvar =
                    findVarLocalTvar defName exprVars body
            in
            Names.withVarTypes [ ( defName, defType ) ]
                (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars body))
                |> Names.usesAny [ defName ]
                |> Names.andThen
                    (\( isUsed, obody ) ->
                        if isUsed || not (isFunction def) then
                            optimizeDef kernelEnv annotations exprTypes exprVars home cycle TOpt.Alone def tipe defNodeTvar obody

                        else
                            Names.pure obody
                    )

        Can.LetRec defs body ->
            -- Every name of the group is in scope in every definition and the body.
            let
                defBindings =
                    List.map (getDefNameAndType exprTypes) defs
            in
            case defs of
                [ def ] ->
                    Names.beforeUses (nameOf def)
                        (Names.withVarTypes defBindings (optimizePotentialTailCallDef kernelEnv annotations exprTypes exprVars home cycle def))
                        (Names.withVarTypes defBindings
                            (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars body))
                        )
                        |> Names.map
                            (\( maybeDef, obody ) ->
                                case maybeDef of
                                    Just tailCallDef ->
                                        TOpt.Let TOpt.Alone tailCallDef obody { tipe = tipe, tvar = tvar }

                                    Nothing ->
                                        obody
                            )

                _ ->
                    Names.withVarTypes defBindings
                        (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars body)
                            |> Names.usesAny (List.map nameOf defs)
                            |> Names.andThen
                                (\( isUsed, obody ) ->
                                    if isUsed then
                                        List.foldl
                                            (\( grouping, def ) bod ->
                                                Names.andThen (optimizeDef kernelEnv annotations exprTypes exprVars home cycle grouping def tipe Nothing) bod
                                            )
                                            (Names.pure obody)
                                            (groupings defs)

                                    else
                                        Names.pure obody
                                )
                        )

        Can.LetDestruct pattern boundExpr body ->
            destruct exprTypes exprVars pattern
                |> Names.andThen
                    (\( ( A.At nameRegion name, patternType ), destructs ) ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars boundExpr)
                            |> Names.andThen
                                (\oBoundExpr ->
                                    let
                                        destructorBindings =
                                            List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructs

                                        allBindings =
                                            ( name, patternType ) :: destructorBindings
                                    in
                                    Names.withVarTypes allBindings
                                        (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars body))
                                        |> Names.map
                                            (\obody ->
                                                TOpt.Let TOpt.Alone
                                                    (TOpt.Def nameRegion name oBoundExpr patternType)
                                                    (List.foldr (wrapDestruct tipe) obody destructs)
                                                    { tipe = tipe, tvar = tvar }
                                            )
                                )
                    )

        Can.Case scrutinee branches ->
            let
                optimizeBranch : Name -> Can.CaseBranch -> Names.Tracker ( Can.Pattern, TOpt.Expr Name )
                optimizeBranch root (Can.CaseBranch pattern branch) =
                    destructCase exprTypes exprVars root pattern
                        |> Names.andThen
                            (\destructors ->
                                let
                                    destructorBindings =
                                        List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructors
                                in
                                Names.withVarTypes destructorBindings
                                    (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars branch))
                                    |> Names.map
                                        (\obranch ->
                                            ( pattern, List.foldr (wrapDestruct tipe) obranch destructors )
                                        )
                            )
            in
            Names.generate
                |> Names.andThen
                    (\temp ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars scrutinee)
                            |> Names.andThen scrutineeRoot
                            |> Names.andThen
                                (\( optScrutinee, maybeRoot ) ->
                                    case maybeRoot of
                                        Just root ->
                                            Names.traverse (optimizeBranch root) branches
                                                |> Names.map (\optBranches -> Case.optimize temp root optBranches tipe tvar)

                                        _ ->
                                            Names.traverse (optimizeBranch temp) branches
                                                |> Names.map
                                                    (\optBranches ->
                                                        let
                                                            scrutineeType =
                                                                TOpt.typeOf optScrutinee
                                                        in
                                                        TOpt.Let TOpt.Alone
                                                            (TOpt.Def region temp optScrutinee scrutineeType)
                                                            (Case.optimize temp temp optBranches tipe tvar)
                                                            { tipe = tipe, tvar = tvar }
                                                    )
                                )
                    )

        Can.Accessor field ->
            Names.registerField field (TOpt.Accessor region field { tipe = tipe, tvar = tvar })

        Can.Access recordExpr (A.At _ field) ->
            optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars recordExpr)
                |> Names.andThen
                    (\optRecord ->
                        Names.registerField field (TOpt.Access optRecord region field { tipe = tipe, tvar = tvar })
                    )

        Can.Update recordExpr fieldUpdates ->
            let
                optimizeFieldUpdate : ( A.Located Name, Can.FieldUpdate ) -> Names.Tracker ( A.Located Name, TOpt.Expr Name )
                optimizeFieldUpdate ( locName, Can.FieldUpdate _ fieldExpr ) =
                    optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars fieldExpr)
                        |> Names.map (\optExpr -> ( locName, optExpr ))

                fieldUpdateList =
                    Data.Map.toList fieldUpdates
            in
            optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars recordExpr)
                |> Names.andThen
                    (\optRecord ->
                        Names.traverse optimizeFieldUpdate fieldUpdateList
                            |> Names.andThen
                                (\optUpdates ->
                                    let
                                        optUpdatesDict =
                                            Data.Map.fromList A.toValue optUpdates
                                    in
                                    Names.registerFieldDict (Utils.dictMapKeys A.toValue fieldUpdates)
                                        (TOpt.Update region optRecord optUpdatesDict { tipe = tipe, tvar = tvar })
                                )
                    )

        Can.Record fields ->
            let
                optimizeField : ( A.Located Name, Can.Expr ) -> Names.Tracker ( A.Located Name, TOpt.Expr Name )
                optimizeField ( locName, fieldExpr ) =
                    optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars fieldExpr)
                        |> Names.map (\optExpr -> ( locName, optExpr ))

                fieldList : List ( A.Located Name, Can.Expr )
                fieldList =
                    Data.Map.toList fields
            in
            Names.traverse optimizeField fieldList
                |> Names.andThen
                    (\optFields ->
                        let
                            optFieldsDict =
                                Data.Map.fromList A.toValue optFields
                        in
                        Names.registerFieldDict (Utils.dictMapKeys A.toValue fields) (TOpt.TrackedRecord region optFieldsDict { tipe = tipe, tvar = tvar })
                    )

        Can.Unit ->
            Names.registerKernel Name.utils (TOpt.Unit { tipe = Can.TUnit, tvar = tvar })

        Can.Tuple a b cs ->
            let
                optimizeArg =
                    optimize kernelEnv annotations exprTypes exprVars home cycle << TCanBuild.toTypedExpr exprTypes exprVars
            in
            optimizeArg a
                |> Names.andThen
                    (\optA ->
                        optimizeArg b
                            |> Names.andThen
                                (\optB ->
                                    Names.traverseMaybe optimizeArg cs
                                        |> Names.andThen
                                            (\optCs ->
                                                Names.registerKernel Name.utils (TOpt.Tuple region optA optB optCs { tipe = tipe, tvar = tvar })
                                            )
                                )
                    )

        Can.Shader src (Shader.Types attributes uniforms _) ->
            Names.pure (TOpt.Shader src (EverySet.fromList identity (Data.Map.keys attributes)) (EverySet.fromList identity (Data.Map.keys uniforms)) { tipe = tipe, tvar = tvar })


{-| Returns the annotation of the top-level definition or port `name`. It
crashes if `name` has none: the type checker annotates every top-level
definition and port.
-}
findAnnotation : Name -> Annotations -> Can.Annotation Name
findAnnotation name annotations =
    case Dict.get name annotations of
        Just annotation ->
            annotation

        Nothing ->
            System.Crash.crash ("Compiler.LocalOpt.Typed.Expression.findAnnotation: no annotation for " ++ name ++ "; the type checker annotates every top-level definition and port")


{-| Returns the type in `name`'s annotation, without its quantifier. It
crashes as `findAnnotation` does.
-}
lookupAnnotationType : Name -> Annotations -> Can.Type Name
lookupAnnotationType name annotations =
    case findAnnotation name annotations of
        Can.Forall _ tipe ->
            tipe


{-| Crashes for a record pattern whose solved type does not hold `field`: the
type checker gives every record pattern a record type that holds each of its
fields.
-}
crashRecordPattern : Name -> a
crashRecordPattern field =
    System.Crash.crash ("Compiler.LocalOpt.Typed.Expression.destructHelpWithType: the type of a record pattern is a record type holding its field " ++ field)



-- ====== TAIL CALL OPTIMIZATION ======


{-| Lowers an expression in tail position of the definition `rootName`, whose
parameters are `argNames` and whose body type is `resultType`.

A call in tail position whose function is the name `rootName` and whose
argument count equals the parameter count becomes a `TailCall` pairing each
parameter with its new value, typed `resultType`. Tail position passes through
`if` branches, `case` branches and the bodies of `let`, `let rec` and `let`
destructuring, and through nothing else: a self call under `&&`, `||` or a pipe
is lowered to an ordinary `Call`.

-}
optimizeTail :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> Name
    -> List ( A.Located Name, Can.Type Name )
    -> Can.Type Name
    -> TCan.Expr
    -> Names.Tracker (TOpt.Expr Name)
optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (A.At region texpr) =
    case texpr of
        TCan.TypedExpr { expr, tipe, tvar } ->
            optimizeTailExpr kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType region tipe tvar expr


{-| Lowers the canonical expression `expr` in tail position; `optimizeTail` after
unwrapping.
-}
optimizeTailExpr :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> Name
    -> List ( A.Located Name, Can.Type Name )
    -> Can.Type Name
    -> A.Region
    -> Can.Type Name
    -> Maybe Vars.Variable
    -> Can.Expr_
    -> Names.Tracker (TOpt.Expr Name)
optimizeTailExpr kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType region tipe tvar expr =
    case expr of
        Can.Call func callArgs ->
            let
                optimizeArg =
                    optimize kernelEnv annotations exprTypes exprVars home cycle << TCanBuild.toTypedExpr exprTypes exprVars
            in
            Names.traverse optimizeArg callArgs
                |> Names.andThen
                    (\oargs ->
                        let
                            isMatchingName =
                                case (A.toValue func).node of
                                    Can.VarLocal n ->
                                        rootName == n

                                    Can.VarTopLevel _ n ->
                                        rootName == n

                                    _ ->
                                        False
                        in
                        if isMatchingName && List.length argNames == List.length oargs then
                            Names.pure (TOpt.TailCall rootName (List.map2 (\( locName, _ ) arg -> ( A.toValue locName, arg )) argNames oargs) { tipe = resultType, tvar = tvar })

                        else
                            optimizeArg func
                                |> Names.map (\ofunc -> TOpt.Call region ofunc oargs { tipe = tipe, tvar = tvar })
                    )

        Can.If branches final ->
            let
                optimizeBranch ( condition, branch ) =
                    optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars condition)
                        |> Names.andThen
                            (\optCond ->
                                optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars branch)
                                    |> Names.map (\optBranch -> ( optCond, optBranch ))
                            )
            in
            Names.traverse optimizeBranch branches
                |> Names.andThen
                    (\optBranches ->
                        optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars final)
                            |> Names.map (\optFinal -> TOpt.If optBranches optFinal { tipe = tipe, tvar = tvar })
                    )

        Can.Let def body ->
            let
                ( defName, defType ) =
                    getDefNameAndType exprTypes def

                defNodeTvar =
                    findVarLocalTvar defName exprVars body
            in
            Names.withVarTypes [ ( defName, defType ) ]
                (optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars body))
                |> Names.usesAny [ defName ]
                |> Names.andThen
                    (\( isUsed, obody ) ->
                        if isUsed || not (isFunction def) then
                            optimizeDef kernelEnv annotations exprTypes exprVars home cycle TOpt.Alone def tipe defNodeTvar obody

                        else
                            Names.pure obody
                    )

        Can.LetRec defs body ->
            -- Every name of the group is in scope in every definition and the body.
            let
                defBindings =
                    List.map (getDefNameAndType exprTypes) defs
            in
            case defs of
                [ def ] ->
                    Names.beforeUses (nameOf def)
                        (Names.withVarTypes defBindings (optimizePotentialTailCallDef kernelEnv annotations exprTypes exprVars home cycle def))
                        (Names.withVarTypes defBindings
                            (optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars body))
                        )
                        |> Names.map
                            (\( maybeDef, obody ) ->
                                case maybeDef of
                                    Just tailCallDef ->
                                        TOpt.Let TOpt.Alone tailCallDef obody { tipe = tipe, tvar = tvar }

                                    Nothing ->
                                        obody
                            )

                _ ->
                    Names.withVarTypes defBindings
                        (optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars body)
                            |> Names.usesAny (List.map nameOf defs)
                            |> Names.andThen
                                (\( isUsed, obody ) ->
                                    if isUsed then
                                        List.foldl
                                            (\( grouping, def ) bod ->
                                                Names.andThen (optimizeDef kernelEnv annotations exprTypes exprVars home cycle grouping def tipe Nothing) bod
                                            )
                                            (Names.pure obody)
                                            (groupings defs)

                                    else
                                        Names.pure obody
                                )
                        )

        Can.LetDestruct pattern boundExpr body ->
            destruct exprTypes exprVars pattern
                |> Names.andThen
                    (\( ( A.At nameRegion name, patternType ), destructs ) ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars boundExpr)
                            |> Names.andThen
                                (\oBoundExpr ->
                                    let
                                        destructorBindings =
                                            List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructs

                                        allBindings =
                                            ( name, patternType ) :: destructorBindings
                                    in
                                    Names.withVarTypes allBindings
                                        (optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars body))
                                        |> Names.map
                                            (\obody ->
                                                TOpt.Let TOpt.Alone
                                                    (TOpt.Def nameRegion name oBoundExpr patternType)
                                                    (List.foldr (wrapDestruct tipe) obody destructs)
                                                    { tipe = tipe, tvar = tvar }
                                            )
                                )
                    )

        Can.Case scrutinee branches ->
            let
                optimizeBranch root (Can.CaseBranch pattern branch) =
                    destructCase exprTypes exprVars root pattern
                        |> Names.andThen
                            (\destructors ->
                                let
                                    destructorBindings =
                                        List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructors
                                in
                                Names.withVarTypes destructorBindings
                                    (optimizeTail kernelEnv annotations exprTypes exprVars home cycle rootName argNames resultType (TCanBuild.toTypedExpr exprTypes exprVars branch))
                                    |> Names.map
                                        (\obranch ->
                                            ( pattern, List.foldr (wrapDestruct tipe) obranch destructors )
                                        )
                            )
            in
            Names.generate
                |> Names.andThen
                    (\temp ->
                        optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars scrutinee)
                            |> Names.andThen scrutineeRoot
                            |> Names.andThen
                                (\( optScrutinee, maybeRoot ) ->
                                    case maybeRoot of
                                        Just root ->
                                            Names.traverse (optimizeBranch root) branches
                                                |> Names.map (\optBranches -> Case.optimize temp root optBranches tipe tvar)

                                        _ ->
                                            Names.traverse (optimizeBranch temp) branches
                                                |> Names.map
                                                    (\optBranches ->
                                                        let
                                                            scrutineeType =
                                                                TOpt.typeOf optScrutinee
                                                        in
                                                        TOpt.Let TOpt.Alone
                                                            (TOpt.Def region temp optScrutinee scrutineeType)
                                                            (Case.optimize temp temp optBranches tipe tvar)
                                                            { tipe = tipe, tvar = tvar }
                                                    )
                                )
                    )

        _ ->
            optimizeExpr kernelEnv annotations exprTypes exprVars home cycle region tipe tvar expr



-- ====== LET DEFINITIONS ======


{-| Returns the name a `let` definition binds and the type to put in scope for
it: the function type from its argument types to its body type, or the body
type alone when it has no arguments.

The types are those of its argument patterns and body in `exprTypes`; it crashes if one
is missing. An annotated definition does not take them from its annotation: the type
checker can have renamed a variable of it, and a name must mean one variable in a whole
top-level definition (`Compiler.PreMono.AssignMVarIds`).

-}
getDefNameAndType : ExprTypes -> Can.Def -> ( Name, Can.Type Name )
getDefNameAndType exprTypes def =
    let
        typeOfNode what id =
            case Array.get id exprTypes |> Maybe.andThen identity of
                Just t ->
                    t

                Nothing ->
                    System.Crash.crash ("Expression.getDefNameAndType: " ++ what ++ " type")

        fromNodes name args (A.At _ bodyInfo) =
            ( name
            , buildFunctionType
                (List.map (\(A.At _ patInfo) -> typeOfNode "arg" patInfo.id) args)
                (typeOfNode "body" bodyInfo.id)
            )
    in
    case def of
        Can.Def (A.At _ name) args body ->
            fromNodes name args body

        Can.TypedDef (A.At _ name) _ typedArgs body _ ->
            fromNodes name (List.map Tuple.first typedArgs) body


{-| Tells whether a definition is written as a function: with parameters or as a
lambda. Nothing happens when such a definition is worked out, so it can be left
out when nothing uses it. Any other definition is worked out even then, as Elm
does it, and can crash or write to the console.
-}
isFunction : Can.Def -> Bool
isFunction def =
    let
        fromParts args (A.At _ body) =
            case ( args, body.node ) of
                ( [], Can.Lambda _ _ ) ->
                    True

                ( [], _ ) ->
                    False

                _ ->
                    True
    in
    case def of
        Can.Def _ args body ->
            fromParts args body

        Can.TypedDef _ _ typedArgs body _ ->
            fromParts (List.map Tuple.first typedArgs) body


{-| Returns the name of a definition.
-}
nameOf : Can.Def -> Name
nameOf def =
    case def of
        Can.Def (A.At _ name) _ _ ->
            name

        Can.TypedDef (A.At _ name) _ _ _ _ ->
            name


{-| Pairs each definition of a recursive group with the grouping of its `Let`. The
first definition gets the innermost `Let`, so it alone has no next one.
-}
groupings : List Can.Def -> List ( TOpt.Grouping, Can.Def )
groupings defs =
    List.indexedMap
        (\i def ->
            ( if i == 0 then
                TOpt.Alone

              else
                TOpt.WithNext
            , def
            )
        )
        defs


{-| Returns the already lowered `body` inside a `Let` binding the lowered
definition `def`, typed `resultType`.

`defNodeTvar`, when given, is the solver variable for the definition's function
type. It is not used for a definition with no arguments.

-}
optimizeDef :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> TOpt.Grouping
    -> Can.Def
    -> Can.Type Name
    -> Maybe Vars.Variable
    -> TOpt.Expr Name
    -> Names.Tracker (TOpt.Expr Name)
optimizeDef kernelEnv annotations exprTypes exprVars home cycle grouping def resultType defNodeTvar body =
    case def of
        Can.Def (A.At region name) args expr ->
            optimizeDefHelp kernelEnv annotations exprTypes exprVars home cycle grouping region name args expr resultType defNodeTvar body

        Can.TypedDef (A.At region name) _ typedArgs expr _ ->
            optimizeDefHelp kernelEnv annotations exprTypes exprVars home cycle grouping region name (List.map Tuple.first typedArgs) expr resultType defNodeTvar body


{-| Builds the `Let` for `optimizeDef` from a definition's parts.

A definition with no arguments binds its lowered expression. One with arguments
binds a `TrackedFunction` whose type is built from the argument types and the
lowered body's type. The function's solver variable is `defNodeTvar` if given,
else that of a reference to its own name found in `expr`, else `expr`'s own
variable. The `Let` takes the variable of `body`.

-}
optimizeDefHelp :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> TOpt.Grouping
    -> A.Region
    -> Name
    -> List Can.Pattern
    -> Can.Expr
    -> Can.Type Name
    -> Maybe Vars.Variable
    -> TOpt.Expr Name
    -> Names.Tracker (TOpt.Expr Name)
optimizeDefHelp kernelEnv annotations exprTypes exprVars home cycle grouping region name args expr resultType defNodeTvar body =
    let
        defBodyTvar : Maybe Vars.Variable
        defBodyTvar =
            Array.get (A.toValue expr).id exprVars |> Maybe.andThen identity

        funcTvar : Maybe Vars.Variable
        funcTvar =
            case defNodeTvar of
                Just _ ->
                    defNodeTvar

                Nothing ->
                    case findVarLocalTvar name exprVars expr of
                        Just v ->
                            Just v

                        Nothing ->
                            defBodyTvar

        letTvar : Maybe Vars.Variable
        letTvar =
            TOpt.tvarOf body
    in
    case args of
        [] ->
            optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars expr)
                |> Names.map
                    (\oexpr ->
                        let
                            exprType =
                                TOpt.typeOf oexpr
                        in
                        TOpt.Let grouping (TOpt.Def region name oexpr exprType) body { tipe = resultType, tvar = letTvar }
                    )

        _ ->
            destructArgs exprTypes exprVars args
                |> Names.andThen
                    (\( argNamesWithTypes, destructors ) ->
                        let
                            argBindings =
                                List.map (\( A.At _ n, t ) -> ( n, t )) argNamesWithTypes

                            destructorBindings =
                                List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructors

                            allBindings =
                                argBindings ++ destructorBindings
                        in
                        Names.withVarTypes allBindings
                            (optimize kernelEnv annotations exprTypes exprVars home cycle (TCanBuild.toTypedExpr exprTypes exprVars expr))
                            |> Names.map
                                (\oexpr ->
                                    let
                                        bodyType =
                                            TOpt.typeOf oexpr

                                        argTypes =
                                            List.map Tuple.second argNamesWithTypes

                                        funcType =
                                            buildFunctionType argTypes bodyType

                                        wrappedBody =
                                            List.foldr (wrapDestruct bodyType) oexpr destructors

                                        ofunc =
                                            TOpt.TrackedFunction Nothing argNamesWithTypes wrappedBody { tipe = funcType, tvar = funcTvar }
                                    in
                                    TOpt.Let grouping (TOpt.Def region name ofunc funcType) body { tipe = resultType, tvar = letTvar }
                                )
                    )


{-| Lowers the one definition of a `let rec` with `optimizePotentialTailCall`.

The type passed on is the one `getDefNameAndType` gives. The solver variable is
that of a reference to its own name found in its body, else the body's
variable.

-}
optimizePotentialTailCallDef :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> Can.Def
    -> Names.Tracker (TOpt.Def Name)
optimizePotentialTailCallDef kernelEnv annotations exprTypes exprVars home cycle def =
    case def of
        Can.Def (A.At region name) args body ->
            let
                ( _, defType ) =
                    getDefNameAndType exprTypes def

                localAnnotationVars =
                    case findVarLocalTvar name exprVars body of
                        Just v ->
                            Dict.singleton name v

                        Nothing ->
                            Dict.empty
            in
            optimizePotentialTailCall kernelEnv annotations exprTypes exprVars home cycle region name args (TCanBuild.toTypedExpr exprTypes exprVars body) defType localAnnotationVars

        Can.TypedDef (A.At region name) _ typedArgs body _ ->
            let
                ( _, defType ) =
                    getDefNameAndType exprTypes def

                localAnnotationVars =
                    case findVarLocalTvar name exprVars body of
                        Just v ->
                            Dict.singleton name v

                        Nothing ->
                            Dict.empty
            in
            optimizePotentialTailCall kernelEnv annotations exprTypes exprVars home cycle region name (List.map Tuple.first typedArgs) (TCanBuild.toTypedExpr exprTypes exprVars body) defType localAnnotationVars



-- ====== DEFINITIONS ======


{-| Lowers the definition `name` with parameter patterns `args`, body `body` and
type `defType`.

A call of `name` in tail position with one argument for each pattern in `args`
becomes a `TailCall`. If there is one, the result is a `TailDef`; otherwise it
is a `Def` of a `TrackedFunction`. Either way the stored type is `defType` as
given. The `TailCall`s to `name`, and the `Destruct`s for the names in `args`,
are typed `defType` with one argument type removed per pattern. The solver
variable is `name`'s entry in `annotationVars`, or else the body's.

-}
optimizePotentialTailCall :
    KernelTypes.KernelTypeEnv
    -> Annotations
    -> ExprTypes
    -> ExprVars
    -> ModuleName.Canonical
    -> Cycle
    -> A.Region
    -> Name
    -> List Can.Pattern
    -> TCan.Expr
    -> Can.Type Name
    -> Dict Name Vars.Variable
    -> Names.Tracker (TOpt.Def Name)
optimizePotentialTailCall kernelEnv annotations exprTypes exprVars home cycle region name args body defType annotationVars =
    let
        bodyTvar : Maybe Vars.Variable
        bodyTvar =
            case A.toValue body of
                TCan.TypedExpr info ->
                    info.tvar

        nodeTvar : Maybe Vars.Variable
        nodeTvar =
            case Dict.get name annotationVars of
                Just var ->
                    Just var

                Nothing ->
                    bodyTvar
    in
    destructArgs exprTypes exprVars args
        |> Names.andThen
            (\( argNamesWithTypes, destructors ) ->
                let
                    argBindings =
                        List.map (\( A.At _ n, t ) -> ( n, t )) argNamesWithTypes

                    destructorBindings =
                        List.map (\(TOpt.Destructor n _ meta) -> ( n, meta.tipe )) destructors

                    allBindings =
                        argBindings ++ destructorBindings

                    bodyType =
                        peelFunctionType (List.length args) defType
                in
                Names.withVarTypes allBindings
                    (optimizeTail kernelEnv annotations exprTypes exprVars home cycle name argNamesWithTypes bodyType body)
                    |> Names.map
                        (\obody ->
                            let
                                wrappedBody =
                                    List.foldr (wrapDestruct bodyType) obody destructors
                            in
                            if hasTailCall name obody then
                                TOpt.TailDef region name argNamesWithTypes wrappedBody defType nodeTvar

                            else
                                TOpt.Def region name (TOpt.TrackedFunction Nothing argNamesWithTypes wrappedBody { tipe = defType, tvar = nodeTvar }) defType
                        )
            )


{-| Tells whether `expr` is a `TailCall` to `funcName` or has one in tail
position: in an `if` or `case` branch, including every `case` jump, or the body
of a `Let` or `Destruct`.
-}
hasTailCall : Name -> TOpt.Expr Name -> Bool
hasTailCall funcName expr =
    case expr of
        TOpt.TailCall callName _ _ ->
            callName == funcName

        TOpt.If branches final _ ->
            List.any (\( _, branch ) -> hasTailCall funcName branch) branches
                || hasTailCall funcName final

        TOpt.Let _ _ body _ ->
            hasTailCall funcName body

        TOpt.Destruct _ body _ ->
            hasTailCall funcName body

        TOpt.Case _ _ decider jumps _ ->
            decidecHasTailCall funcName decider || List.any (\( _, branch ) -> hasTailCall funcName branch) jumps

        _ ->
            False


{-| Tells whether a branch inlined in a `case` decision tree has a `TailCall`
to `funcName`. Branches held as jumps are checked by `hasTailCall`.
-}
decidecHasTailCall : Name -> TOpt.Decider (TOpt.Choice Name) -> Bool
decidecHasTailCall funcName decider =
    case decider of
        TOpt.Leaf choice ->
            case choice of
                TOpt.Inline expr ->
                    hasTailCall funcName expr

                TOpt.Jump _ ->
                    False

        TOpt.Chain _ success failure ->
            decidecHasTailCall funcName success || decidecHasTailCall funcName failure

        TOpt.FanOut _ tests fallback ->
            decidecHasTailCall funcName fallback || List.any (Tuple.second >> decidecHasTailCall funcName) (NE.toList tests)


{-| Returns the scrutinee of a `case`, with its name when it is a local that the `case` can
read as it is. A local of a `let` can be used at another type than it is bound at; such a use
has to stay a reference, so that the monomorphizer sees its type.
-}
scrutineeRoot : TOpt.Expr Name -> Names.Tracker ( TOpt.Expr Name, Maybe Name )
scrutineeRoot scrutinee =
    case scrutinee of
        TOpt.TrackedVarLocal _ root meta ->
            Names.lookupLocalType root
                |> Names.map
                    (\bound ->
                        ( scrutinee
                        , if bound == meta.tipe then
                            Just root

                          else
                            Nothing
                        )
                    )

        _ ->
            Names.pure ( scrutinee, Nothing )


{-| Wraps `expr` in a `Destruct` applying `destructor`, typed `bodyType` and
taking `expr`'s solver variable.
-}
wrapDestruct : Can.Type Name -> TOpt.Destructor Name -> TOpt.Expr Name -> TOpt.Expr Name
wrapDestruct bodyType destructor expr =
    TOpt.Destruct destructor expr { tipe = bodyType, tvar = TOpt.tvarOf expr }



-- ====== DESTRUCTURING ======


{-| Returns the type of the pattern with id `patId` from `exprTypes`. It
crashes, naming `location`, for a negative id (a pattern built during
optimization) or an id with no type.
-}
lookupPatternType : ExprTypes -> Int -> String -> Can.Type Name
lookupPatternType exprTypes patId location =
    if patId < 0 then
        System.Crash.crash (location ++ ": synthetic")

    else
        case Array.get patId exprTypes |> Maybe.andThen identity of
            Just t ->
                t

            Nothing ->
                System.Crash.crash (location ++ ": not in exprTypes")


{-| Returns the solver variable of the pattern with id `patId`, or `Nothing`
for a negative id or a pattern without one.
-}
lookupPatternVar : ExprVars -> Int -> Maybe Vars.Variable
lookupPatternVar exprVars patId =
    if patId < 0 then
        Nothing

    else
        Array.get patId exprVars |> Maybe.andThen identity


{-| Returns the meta for a destructor of the pattern with id `patId`: `tipe`
and the pattern's solver variable.
-}
makeDestructorMeta : ExprVars -> Int -> Can.Type Name -> TOpt.Meta Name
makeDestructorMeta exprVars patId tipe =
    { tipe = tipe, tvar = lookupPatternVar exprVars patId }


{-| Lowers function argument patterns to one named, typed argument per pattern
and the `Destructor`s, in order, that bind the names inside them.

A variable pattern or an alias pattern names the argument itself. Any other
pattern gets a generated name. An argument's type is its pattern's type in
`exprTypes`; a missing type crashes.

-}
destructArgs : ExprTypes -> ExprVars -> List Can.Pattern -> Names.Tracker ( List ( A.Located Name, Can.Type Name ), List (TOpt.Destructor Name) )
destructArgs exprTypes exprVars args =
    Names.traverse (destruct exprTypes exprVars) args
        |> Names.map List.unzip
        |> Names.map
            (\( argNamesWithTypes, destructorLists ) ->
                ( argNamesWithTypes, List.concat destructorLists )
            )


{-| Lowers one argument or `let` pattern to its name and type and the
`Destructor`s, in order, that bind the names inside it.
-}
destruct : ExprTypes -> ExprVars -> Can.Pattern -> Names.Tracker ( ( A.Located Name, Can.Type Name ), List (TOpt.Destructor Name) )
destruct exprTypes exprVars ((A.At region patternInfo) as pattern) =
    case patternInfo.node of
        Can.PVar name ->
            let
                patType =
                    lookupPatternType exprTypes patternInfo.id "Expression.destruct: PVar"
            in
            Names.pure ( ( A.At region name, patType ), [] )

        Can.PAlias subPattern name ->
            let
                patType =
                    lookupPatternType exprTypes patternInfo.id "Expression.destruct: PAlias"
            in
            destructHelp exprTypes exprVars (TOpt.Root name) subPattern []
                |> Names.map (\revDs -> ( ( A.At region name, patType ), List.reverse revDs ))

        _ ->
            Names.generate
                |> Names.andThen
                    (\name ->
                        let
                            patType =
                                lookupPatternType exprTypes patternInfo.id "Expression.destruct: generated"
                        in
                        destructHelp exprTypes exprVars (TOpt.Root name) pattern []
                            |> Names.map
                                (\revDs ->
                                    ( ( A.At region name, patType ), List.reverse revDs )
                                )
                    )


{-| Prepends to `revDs`, in reverse order, the destructors that bind the names in
`pattern` read from `path`.
-}
destructHelp : ExprTypes -> ExprVars -> TOpt.Path -> Can.Pattern -> List (TOpt.Destructor Name) -> Names.Tracker (List (TOpt.Destructor Name))
destructHelp exprTypes exprVars path pattern revDs =
    destructHelpWithType exprTypes exprVars Nothing Nothing path pattern revDs


{-| Like `destructHelp`, but a pattern built during optimization (negative id) is
typed through `parentPatId`, the pattern it was built from.
-}
destructHelpWithParent : ExprTypes -> ExprVars -> Int -> TOpt.Path -> Can.Pattern -> List (TOpt.Destructor Name) -> Names.Tracker (List (TOpt.Destructor Name))
destructHelpWithParent exprTypes exprVars parentPatId path pattern revDs =
    destructHelpWithType exprTypes exprVars (Just parentPatId) Nothing path pattern revDs


{-| Prepends to `revDs`, in reverse order, the destructors that bind the names in
a pattern read from `path`.

A pattern built during optimization has a negative id; with `maybeParentPatId`
it is typed by that pattern instead. Such a pattern is the tail of a list
pattern, and has the same list type as the pattern it was built from.

`maybeType` is read only for a variable pattern, whose type it is, when given,
instead of a lookup. A constructor argument is passed its own pattern type this way.

When `path` is not a `Root`, a tuple, cons or non-empty list pattern, or a
constructor pattern whose argument count is not one, first binds it to a
generated name, so that the inner destructors read from a root.

-}
destructHelpWithType : ExprTypes -> ExprVars -> Maybe Int -> Maybe (Can.Type Name) -> TOpt.Path -> Can.Pattern -> List (TOpt.Destructor Name) -> Names.Tracker (List (TOpt.Destructor Name))
destructHelpWithType exprTypes exprVars maybeParentPatId maybeType path (A.At region patternInfo) revDs =
    let
        effectivePatId =
            if patternInfo.id < 0 then
                Maybe.withDefault patternInfo.id maybeParentPatId

            else
                patternInfo.id
    in
    case patternInfo.node of
        Can.PAnything ->
            Names.pure revDs

        Can.PVar name ->
            let
                varType =
                    case maybeType of
                        Just t ->
                            t

                        Nothing ->
                            lookupPatternType exprTypes effectivePatId "Expression.destructHelpWithType: PVar"
            in
            Names.pure (TOpt.Destructor name path (makeDestructorMeta exprVars effectivePatId varType) :: revDs)

        Can.PRecord fields ->
            let
                toDestruct : Name -> TOpt.Destructor Name
                toDestruct name =
                    let
                        fieldType =
                            case Maybe.map Type.iteratedDealias (Array.get effectivePatId exprTypes |> Maybe.andThen identity) of
                                Just (Can.TRecord fieldDict _) ->
                                    case Dict.get name fieldDict of
                                        Just (Can.FieldType _ t) ->
                                            t

                                        Nothing ->
                                            crashRecordPattern name

                                _ ->
                                    crashRecordPattern name
                    in
                    TOpt.Destructor name (TOpt.Field name path) { tipe = fieldType, tvar = Nothing }
            in
            Names.registerFieldList fields (List.map toDestruct fields ++ revDs)

        Can.PAlias subPattern name ->
            let
                aliasType =
                    lookupPatternType exprTypes effectivePatId "Expression.destructHelpWithType: PAlias"
            in
            (TOpt.Destructor name path (makeDestructorMeta exprVars effectivePatId aliasType) :: revDs) |> destructHelp exprTypes exprVars (TOpt.Root name) subPattern

        Can.PUnit ->
            Names.pure revDs

        Can.PTuple a b Nothing ->
            destructTwo exprTypes exprVars effectivePatId TOpt.HintTuple2 path a b revDs

        Can.PTuple a b (Just c) ->
            case path of
                TOpt.Root _ ->
                    destructHelp exprTypes exprVars (TOpt.Index Index.first TOpt.HintTuple3 path) a revDs
                        |> Names.andThen (destructHelp exprTypes exprVars (TOpt.Index Index.second TOpt.HintTuple3 path) b)
                        |> Names.andThen (destructHelp exprTypes exprVars (TOpt.Index Index.third TOpt.HintTuple3 path) c)

                _ ->
                    Names.generate
                        |> Names.andThen
                            (\name ->
                                let
                                    newRoot =
                                        TOpt.Root name

                                    genType =
                                        lookupPatternType exprTypes effectivePatId "Expression.destructHelpWithType: PTuple3 gen"
                                in
                                destructHelp exprTypes exprVars (TOpt.Index Index.first TOpt.HintTuple3 newRoot) a (TOpt.Destructor name path (makeDestructorMeta exprVars effectivePatId genType) :: revDs)
                                    |> Names.andThen (destructHelp exprTypes exprVars (TOpt.Index Index.second TOpt.HintTuple3 newRoot) b)
                                    |> Names.andThen (destructHelp exprTypes exprVars (TOpt.Index Index.third TOpt.HintTuple3 newRoot) c)
                            )

        Can.PList [] ->
            Names.pure revDs

        Can.PList (hd :: tl) ->
            -- The tail pattern is built here, with id -1, and typed through this pattern.
            destructTwo exprTypes exprVars effectivePatId TOpt.HintList path hd (A.At region { id = -1, node = Can.PList tl }) revDs

        Can.PCons hd tl ->
            destructTwo exprTypes exprVars effectivePatId TOpt.HintList path hd tl revDs

        Can.PChr _ ->
            Names.pure revDs

        Can.PStr _ _ ->
            Names.pure revDs

        Can.PInt _ ->
            Names.pure revDs

        Can.PBool _ _ ->
            Names.pure revDs

        Can.PCtor { union, name, args } ->
            case args of
                [ Can.PatternCtorArg _ _ arg ] ->
                    let
                        (Can.Union unionData) =
                            union

                        -- The pattern's own type, not the constructor's declared argument type.
                        patternId =
                            (A.toValue arg).id

                        actualType =
                            case Array.get patternId exprTypes |> Maybe.andThen identity of
                                Just t ->
                                    Just t

                                Nothing ->
                                    System.Crash.crash
                                        ("destructHelpWithType PCtor singleton: Pattern ID "
                                            ++ String.fromInt patternId
                                            ++ " not found in exprTypes for constructor "
                                            ++ name
                                            ++ ". This is a compiler bug."
                                        )
                    in
                    case unionData.opts of
                        Can.Unbox ->
                            destructHelpWithType exprTypes exprVars Nothing actualType (TOpt.Unbox path) arg revDs

                        _ ->
                            destructHelpWithType exprTypes exprVars Nothing actualType (TOpt.Index Index.first (TOpt.HintCustom name) path) arg revDs

                _ ->
                    case path of
                        TOpt.Root _ ->
                            List.foldl (\arg -> Names.andThen (\revDs_ -> destructCtorArg exprTypes exprVars name path revDs_ arg))
                                (Names.pure revDs)
                                args

                        _ ->
                            Names.generate
                                |> Names.andThen
                                    (\genName ->
                                        let
                                            genType =
                                                lookupPatternType exprTypes effectivePatId "Expression.destructHelpWithType: PCtor gen"
                                        in
                                        List.foldl (\arg -> Names.andThen (\revDs_ -> destructCtorArg exprTypes exprVars name (TOpt.Root genName) revDs_ arg))
                                            (Names.pure (TOpt.Destructor genName path (makeDestructorMeta exprVars effectivePatId genType) :: revDs))
                                            args
                                    )


{-| Prepends the destructors for the two parts `a` and `b` of a pair, cons
or list pattern read from `path`, with container `hint`. `parentPatId` is the whole
pattern's id, which types the generated name a non-root `path` is bound to.
-}
destructTwo : ExprTypes -> ExprVars -> Int -> TOpt.ContainerHint -> TOpt.Path -> Can.Pattern -> Can.Pattern -> List (TOpt.Destructor Name) -> Names.Tracker (List (TOpt.Destructor Name))
destructTwo exprTypes exprVars parentPatId hint path a b revDs =
    case path of
        TOpt.Root _ ->
            destructHelpWithParent exprTypes exprVars parentPatId (TOpt.Index Index.first hint path) a revDs
                |> Names.andThen (destructHelpWithParent exprTypes exprVars parentPatId (TOpt.Index Index.second hint path) b)

        _ ->
            Names.generate
                |> Names.andThen
                    (\name ->
                        let
                            newRoot =
                                TOpt.Root name

                            genType =
                                lookupPatternType exprTypes parentPatId "Expression.destructTwo: generated"
                        in
                        destructHelpWithParent exprTypes exprVars parentPatId (TOpt.Index Index.first hint newRoot) a (TOpt.Destructor name path (makeDestructorMeta exprVars parentPatId genType) :: revDs)
                            |> Names.andThen (destructHelpWithParent exprTypes exprVars parentPatId (TOpt.Index Index.second hint newRoot) b)
                    )


{-| Prepends the destructors for one argument of the constructor `ctorName`, read
from its index under `path` and typed by its own pattern type.
-}
destructCtorArg : ExprTypes -> ExprVars -> Name -> TOpt.Path -> List (TOpt.Destructor Name) -> Can.PatternCtorArg -> Names.Tracker (List (TOpt.Destructor Name))
destructCtorArg exprTypes exprVars ctorName path revDs (Can.PatternCtorArg index _ arg) =
    let
        patternId =
            (A.toValue arg).id

        actualType =
            case Array.get patternId exprTypes |> Maybe.andThen identity of
                Just t ->
                    Just t

                Nothing ->
                    System.Crash.crash
                        ("destructCtorArg: Pattern ID "
                            ++ String.fromInt patternId
                            ++ " not found in exprTypes for constructor "
                            ++ ctorName
                            ++ ". This is a compiler bug."
                        )
    in
    destructHelpWithType exprTypes exprVars Nothing actualType (TOpt.Index index (TOpt.HintCustom ctorName) path) arg revDs


{-| Returns, in order, the destructors that bind the names in a `case` branch
pattern, read from the variable `rootName`.
-}
destructCase : ExprTypes -> ExprVars -> Name -> Can.Pattern -> Names.Tracker (List (TOpt.Destructor Name))
destructCase exprTypes exprVars rootName pattern =
    destructHelp exprTypes exprVars (TOpt.Root rootName) pattern []
        |> Names.map List.reverse
