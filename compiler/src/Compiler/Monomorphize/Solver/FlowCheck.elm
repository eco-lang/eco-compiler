module Compiler.Monomorphize.Solver.FlowCheck exposing (Counts, check)

{-| Looks for mistakes in the lambda sets the monomorphizer computed, without
relying on how it computed them.

A lambda set (`LSet`) on the arrow of a function type claims that no other
function can be there. Translation relies on the claim: it can turn a call
through a set of one member into a direct call of that member, which runs the
wrong function if the claim is false. So wherever a function value goes from one
place to another, a _flow_, the set of the first place must be included in the
set of the second. This module walks the translated specs and tests that for the
flows it can see.

It is for testing only, and runs under bit 32 of
`Config.TestConfig.loopCheck`.

Among the flows it tests are an argument to its parameter, the result of a
callee to the call, the body of a function to its result, and a part taken out
of a tuple or record. The branches of an `if` or `case`, and the elements of a
list, tuple or record literal, are tested against the type of the place the
whole goes to. Within a type, the parameters of a function flow the other way,
and the arguments of a custom type are taken to flow the same way as the value.

It proves nothing by finding nothing. A part taken out of a constructor or a
list is not tested, and members made from one source function can count as the
same.

@docs Counts, check

-}

import Array
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Kv


{-| What the check found.

`flows` counts the arrows whose destination has an `LSet`, so one value whose
type has several arrows can add several. Of those, `bad` counts the ones whose
source has ⊤, or a member that matches none in the set, and `unknown` the ones
whose source is an `LVar` or `LPartial`. Two different members can match when
they are made from one source function. `skipped` counts the steps of
destructuring paths that were not tested because they do not read a tuple or a
record.

`rows` has one line of tab-separated text for each bad or unknown flow: the word
`flow`, the kind, the spec, the kind of place, what the source holds and what the
destination holds. A set is shown by its first six members at most.

-}
type alias Counts =
    { flows : Int
    , bad : Int
    , unknown : Int
    , skipped : Int
    , rows : List String
    }


{-| What the check of one spec needs to know: the registry's type for a SpecId,
the label of the spec being checked, and the text that names a member.
-}
type alias Ctx =
    { typeOfSpec : Int -> Maybe Mono.MonoType
    , label : String
    , member : Int -> String
    }


{-| The types of the local variables bound so far, as their bindings give them.
-}
type alias Env =
    Dict Name Mono.MonoType


{-| Checks the translated nodes in the state and returns what it found.
-}
check : S -> Counts
check s =
    let
        typeOfSpec : Int -> Maybe Mono.MonoType
        typeOfSpec sid =
            Array.get sid s.registry.reverseMapping |> Maybe.andThen identity |> Maybe.map Tuple.second

        labelOf : Int -> String
        labelOf sid =
            String.fromInt sid
                ++ ":"
                ++ (case Array.get sid s.registry.reverseMapping |> Maybe.andThen identity of
                        Just ( Mono.Global _ name, _ ) ->
                            name

                        _ ->
                            "?"
                   )

        names : Dict Int String
        names =
            Kv.foldUnordered (\k mid d -> Dict.insert mid (Engine.memberKeyToString k) d) Dict.empty s.lssMemberTable.byKey

        memberOf : Int -> String
        memberOf m =
            Maybe.withDefault ("?" ++ String.fromInt m) (Dict.get m names)
    in
    Array.foldl
        (\entry ( sid, acc ) ->
            ( sid + 1
            , case entry of
                Just node ->
                    checkNode { typeOfSpec = typeOfSpec, label = labelOf sid, member = memberOf } (typeOfSpec sid) node acc

                Nothing ->
                    acc
            )
        )
        ( 0, { flows = 0, bad = 0, unknown = 0, skipped = 0, rows = [] } )
        s.nodes
        |> Tuple.second


{-| Checks one node, whose spec has the type `key` in the registry. A function's
parameters and body, or a value's expression, are checked against that type. A
port's expression is only checked within. A node of any other kind has nothing
to check.
-}
checkNode : Ctx -> Maybe Mono.MonoType -> Mono.MonoNode -> Counts -> Counts
checkNode ctx key node acc =
    case node of
        Mono.MonoDefine e _ ->
            case ( e, key ) of
                ( Mono.MonoClosure info body _, Just to ) ->
                    -- The closure's own outermost arrow is not compared with the spec's.
                    closure ctx (bindAll info.params Dict.empty) "key" info.params body to acc

                ( _, Just to ) ->
                    into ctx Dict.empty "value" to e acc

                _ ->
                    expr ctx Dict.empty e acc

        Mono.MonoTailFunc params e _ ->
            closure ctx (bindAll params Dict.empty) "key" params e (Maybe.withDefault Mono.MUnit key) acc

        Mono.MonoPortIncoming e _ ->
            expr ctx Dict.empty e acc

        Mono.MonoPortOutgoing e _ ->
            expr ctx Dict.empty e acc

        _ ->
            acc


{-| Returns the type of a local tail-recursive function, with one arrow for each
parameter. The definition does not say what the sets of these arrows are, so they
get ⊤.
-}
functionType : List ( Name, Mono.MonoType ) -> Mono.MonoType -> Mono.MonoType
functionType params result =
    List.foldr (\( _, t ) r -> Mono.mFunction Mono.topDeclOther [ t ] r) result params


{-| Returns the environment with the parameters added.
-}
bindAll : List ( Name, Mono.MonoType ) -> Env -> Env
bindAll params env =
    List.foldl (\( n, t ) acc -> Dict.insert n t acc) env params


{-| Returns the type an expression's value is taken to have where it comes from.
For a local variable in `env` that is the type `env` gives it, not the one the
use carries. For a call it is what the callee's type leaves after the arguments,
where that can be worked out. Otherwise it is the type the expression carries.
-}
typeIn : Ctx -> Env -> Mono.MonoExpr -> Mono.MonoType
typeIn ctx env e =
    case e of
        Mono.MonoVarLocal name t ->
            Maybe.withDefault t (Dict.get name env)

        Mono.MonoCall _ f args t _ ->
            -- The callee's type says more than the one the call carries.
            case ( afterArgs (List.length args) (calleeType ctx env f), t ) of
                ( Just from, _ ) ->
                    from

                ( Nothing, _ ) ->
                    t

        _ ->
            Mono.typeOf e


{-| Returns the type a function type leaves after `n` arguments, or `Nothing` when
it does not take that many. When the arguments end inside a stage, the result
is that of the whole stage, without the parameters still missing.
-}
afterArgs : Int -> Mono.MonoType -> Maybe Mono.MonoType
afterArgs n t =
    if n <= 0 then
        Just t

    else
        case t of
            Mono.MFunction _ args ret ->
                afterArgs (n - List.length args) (Hash.value ret)

            _ ->
                Nothing


{-| Returns a short name for a callee, for a row of the report.
-}
calleeName : Mono.MonoExpr -> String
calleeName e =
    case e of
        Mono.MonoVarGlobal _ sid _ ->
            "spec " ++ String.fromInt sid

        Mono.MonoVarLocal name _ ->
            name

        Mono.MonoVarKernel _ _ home name _ ->
            home ++ "." ++ name

        _ ->
            "expr"


{-| Returns the type whose parameters a callee's arguments go to. For a spec that
is its type in the registry.
-}
calleeType : Ctx -> Env -> Mono.MonoExpr -> Mono.MonoType
calleeType ctx env e =
    case e of
        Mono.MonoVarGlobal _ sid t ->
            Maybe.withDefault t (ctx.typeOfSpec sid)

        _ ->
            typeIn ctx env e


{-| Checks the flows within each of the expressions.
-}
exprs : Ctx -> Env -> List Mono.MonoExpr -> Counts -> Counts
exprs ctx env es acc =
    List.foldl (expr ctx env) acc es


{-| Checks the flows within `e`, and the flow of its value to a place of type
`to`. `site` names the kind of place, for the report.
-}
into : Ctx -> Env -> String -> Mono.MonoType -> Mono.MonoExpr -> Counts -> Counts
into ctx env site to e acc =
    case e of
        Mono.MonoIf branches final _ ->
            List.foldl (\( c, b ) m -> into ctx env site to b (expr ctx env c m)) acc branches
                |> into ctx env site to final

        Mono.MonoLet def body _ ->
            case letBound ctx env def acc of
                ( env1, acc1 ) ->
                    into ctx env1 site to body acc1

        Mono.MonoDestruct (Mono.MonoDestructor name path t) body _ ->
            into ctx (Dict.insert name t env) site to body (destructed ctx env path t acc)

        Mono.MonoCase _ _ decider jumps _ ->
            List.foldl (\( _, b ) m -> into ctx env site to b m) (choices ctx env site to decider acc) jumps

        Mono.MonoList _ items _ ->
            case to of
                Mono.MList item ->
                    List.foldl (into ctx env site (Hash.value item)) acc items

                _ ->
                    exprs ctx env items acc

        Mono.MonoTupleCreate _ shape _ ->
            case to of
                Mono.MTuple parts ->
                    List.foldl (\( a, t ) m -> into ctx env site (Hash.value t) a m)
                        acc
                        (List.map2 Tuple.pair (Mono.tupleToList shape) (Mono.tupleToList parts))

                _ ->
                    exprs ctx env (Mono.tupleToList shape) acc

        Mono.MonoRecordCreate fields _ ->
            List.foldl (field ctx env to) acc fields

        Mono.MonoClosure info body _ ->
            let
                env1 : Env
                env1 =
                    List.foldl (\( n, c, _ ) m -> Dict.insert n (typeIn ctx env c) m) env info.captures
                        |> bindAll info.params
            in
            List.foldl (\( _, c, _ ) m -> expr ctx env c m) acc info.captures
                |> closure ctx env1 site info.params body (withHead (Mono.typeOf e) to)
                |> flow ctx site (headOnly (Mono.typeOf e)) (headOnly to)

        _ ->
            flow ctx site (typeIn ctx env e) to (expr ctx env e acc)


{-| Returns `t` with the annotation of its outermost arrow taken from `own`, when
both are functions.
-}
withHead : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
withHead own t =
    case ( own, t ) of
        ( Mono.MFunction a _ _, Mono.MFunction _ args ret ) ->
            Mono.mFunction a (List.map Hash.value args) (Hash.value ret)

        _ ->
            t


{-| Returns a type with only the outermost arrow of `t`, so that a flow between
two such types compares nothing else. A type that is not a function gives unit.
-}
headOnly : Mono.MonoType -> Mono.MonoType
headOnly t =
    case t of
        Mono.MFunction a _ _ ->
            Mono.mFunction a [] Mono.MUnit

        _ ->
            Mono.MUnit


{-| Checks a local definition, and returns the environment with its name added.
-}
letBound : Ctx -> Env -> Mono.MonoDef -> Counts -> ( Env, Counts )
letBound ctx env def acc =
    case def of
        Mono.MonoDef name rhs ->
            let
                env1 : Env
                env1 =
                    Dict.insert name (Mono.typeOf rhs) env
            in
            ( env1, into ctx env1 "bound" (Mono.typeOf rhs) rhs acc )

        Mono.MonoTailDef name params rhs ->
            let
                env1 : Env
                env1 =
                    Dict.insert name (functionType params (Mono.typeOf rhs)) env
            in
            ( env1, expr ctx (bindAll params env1) rhs acc )


{-| Checks a destructuring: the flows along its path, and the flow from the end of
the path to the variable it binds, of type `t`.
-}
destructed : Ctx -> Env -> Mono.MonoPath -> Mono.MonoType -> Counts -> Counts
destructed ctx env path t acc =
    flow ctx "path" (Mono.getMonoPathType path) t (pathFlow ctx env path acc)


{-| Checks the flows within an expression, without the flow of its value to
wherever it goes.
-}
expr : Ctx -> Env -> Mono.MonoExpr -> Counts -> Counts
expr ctx env e acc =
    case e of
        Mono.MonoCall _ f args t _ ->
            arguments ctx env ("call " ++ calleeName f) (calleeType ctx env f) args t (expr ctx env f acc)

        Mono.MonoTailCall name args _ ->
            List.foldl
                (\( param, a ) m ->
                    case Dict.get param env of
                        Just to ->
                            into ctx env ("tailcall " ++ name) to a m

                        Nothing ->
                            expr ctx env a m
                )
                acc
                args

        Mono.MonoRecordAccess r name t ->
            case typeIn ctx env r of
                Mono.MRecord fields ->
                    case Dict.get name fields of
                        Just from ->
                            flow ctx "access" (Hash.value from) t (expr ctx env r acc)

                        Nothing ->
                            expr ctx env r acc

                _ ->
                    expr ctx env r acc

        Mono.MonoRecordUpdate r fields t ->
            List.foldl (field ctx env t) (into ctx env "update" t r acc) fields

        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoVarLocal _ _ ->
            acc

        Mono.MonoVarGlobal _ _ _ ->
            acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoAccessorValue _ _ _ ->
            acc

        _ ->
            into ctx env "within" (Mono.typeOf e) e acc


{-| Checks the expression given for a record field, and its flow to the field of
that name in `recordType`.
-}
field : Ctx -> Env -> Mono.MonoType -> ( Name, Mono.MonoExpr ) -> Counts -> Counts
field ctx env recordType ( name, e ) acc =
    case recordType of
        Mono.MRecord fields ->
            case Dict.get name fields of
                Just to ->
                    into ctx env "field" (Hash.value to) e acc

                Nothing ->
                    expr ctx env e acc

        _ ->
            expr ctx env e acc


{-| Checks the branches held in the leaves of a decision tree, and the flow of
their values to a place of type `t`. A leaf that jumps to a branch is passed
over.
-}
choices : Ctx -> Env -> String -> Mono.MonoType -> Mono.Decider Mono.MonoChoice -> Counts -> Counts
choices ctx env site t decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            into ctx env site t e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ yes no ->
            choices ctx env site t no (choices ctx env site t yes acc)

        Mono.FanOut _ tests fallback ->
            List.foldl (\( _, d ) m -> choices ctx env site t d m) (choices ctx env site t fallback acc) (NE.toList tests)


{-| Checks the flows along a destructuring path: from the root variable's binding
to the path's root, and from each part of a tuple or record to the type the path
gives that part. Other steps are counted as skipped.
-}
pathFlow : Ctx -> Env -> Mono.MonoPath -> Counts -> Counts
pathFlow ctx env path acc =
    case path of
        Mono.MonoRoot name t ->
            case Dict.get name env of
                Just from ->
                    flow ctx "root" from t acc

                Nothing ->
                    acc

        Mono.MonoIndex i _ t inner ->
            case Mono.getMonoPathType inner of
                Mono.MTuple parts ->
                    case List.head (List.drop i (Mono.tupleToList parts)) of
                        Just from ->
                            flow ctx "part" (Hash.value from) t (pathFlow ctx env inner acc)

                        Nothing ->
                            pathFlow ctx env inner acc

                _ ->
                    pathFlow ctx env inner (skip acc)

        Mono.MonoField name t inner ->
            case Mono.getMonoPathType inner of
                Mono.MRecord fields ->
                    case Dict.get name fields of
                        Just from ->
                            flow ctx "part" (Hash.value from) t (pathFlow ctx env inner acc)

                        Nothing ->
                            pathFlow ctx env inner acc

                _ ->
                    pathFlow ctx env inner (skip acc)

        Mono.MonoUnbox _ inner ->
            pathFlow ctx env inner (skip acc)


{-| Counts one path step that is not tested.
-}
skip : Counts -> Counts
skip acc =
    { acc | skipped = acc.skipped + 1 }


{-| Checks the arguments of a call, their flow to the parameters of `calleeT`, and
the flow of what is left of that type to the type `t` of the call. If `calleeT`
has too few parameters, the arguments past them are only checked within, and the
result is not tested.
-}
arguments : Ctx -> Env -> String -> Mono.MonoType -> List Mono.MonoExpr -> Mono.MonoType -> Counts -> Counts
arguments ctx env site calleeT args t acc =
    case args of
        [] ->
            flow ctx "result" calleeT t acc

        a :: rest ->
            case calleeT of
                Mono.MFunction anno (p :: ps) ret ->
                    arguments ctx
                        env
                        site
                        (if List.isEmpty ps then
                            Hash.value ret

                         else
                            Mono.mFunction anno (List.map Hash.value ps) (Hash.value ret)
                        )
                        rest
                        t
                        (into ctx env site (Hash.value p) a acc)

                _ ->
                    exprs ctx env args acc


{-| Checks the parameters and body of a function against its type `t`: each
parameter of the type flows to the parameter of the function, and the body to
the result. If `t` has too few parameters, the body is only checked within.
-}
closure : Ctx -> Env -> String -> List ( Name, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoType -> Counts -> Counts
closure ctx env site params body t acc =
    case ( params, t ) of
        ( [], _ ) ->
            into ctx env "body" t body acc

        ( ( _, to ) :: rest, Mono.MFunction anno (p :: ps) ret ) ->
            closure ctx
                env
                site
                rest
                body
                (if List.isEmpty ps then
                    Hash.value ret

                 else
                    Mono.mFunction anno (List.map Hash.value ps) (Hash.value ret)
                )
                (flow ctx ("param " ++ site) (Hash.value p) to acc)

        _ ->
            expr ctx env body acc


{-| Tests the flow from a place of type `from` to one of type `to`, arrow by
arrow. Parts of the two types that do not have the same shape are passed over.
-}
flow : Ctx -> String -> Mono.MonoType -> Mono.MonoType -> Counts -> Counts
flow ctx site from to acc =
    let
        both : Hash.Hashed Mono.MonoType -> Hash.Hashed Mono.MonoType -> Counts -> Counts
        both a b m =
            flow ctx site (Hash.value a) (Hash.value b) m

        all : List (Hash.Hashed Mono.MonoType) -> List (Hash.Hashed Mono.MonoType) -> Counts -> Counts
        all xs ys m =
            List.foldl (\( a, b ) n -> both a b n) m (List.map2 Tuple.pair xs ys)
    in
    case ( from, to ) of
        ( Mono.MFunction annoF argsF retF, Mono.MFunction annoT argsT retT ) ->
            includes ctx site annoF annoT acc
                |> all argsT argsF
                |> both retF retT

        ( Mono.MList a, Mono.MList b ) ->
            both a b acc

        ( Mono.MTuple a, Mono.MTuple b ) ->
            all (Mono.tupleToList a) (Mono.tupleToList b) acc

        ( Mono.MRecord a, Mono.MRecord b ) ->
            Dict.merge (\_ _ m -> m) (\_ x y m -> both x y m) (\_ _ m -> m) a b acc

        ( Mono.MCustom _ _ a, Mono.MCustom _ _ b ) ->
            all a b acc

        _ ->
            acc


{-| Tests one arrow of a flow, from the annotation `from` to the annotation `to`.
Nothing is counted unless `to` is an `LSet`.
-}
includes : Ctx -> String -> Mono.LambdaSetAnno -> Mono.LambdaSetAnno -> Counts -> Counts
includes ctx site from to acc =
    case to of
        Mono.LSet members ->
            let
                show : List Int -> String
                show ms =
                    "{" ++ String.join " , " (List.map ctx.member (List.take 6 ms)) ++ "}"

                row : String -> String -> String
                row kind what =
                    String.join "\t" [ "flow", kind, ctx.label, site, what, show members ]
            in
            case from of
                Mono.LSet ms ->
                    if List.all (\m -> List.member m members || List.any (sameFunction ctx m) members) ms then
                        { acc | flows = acc.flows + 1 }

                    else
                        { acc | flows = acc.flows + 1, bad = acc.bad + 1, rows = row "bad" (show ms) :: acc.rows }

                Mono.LTop n ->
                    { acc | flows = acc.flows + 1, bad = acc.bad + 1, rows = row "bad" ("top" ++ String.fromInt n) :: acc.rows }

                Mono.LVar _ ->
                    { acc | flows = acc.flows + 1, unknown = acc.unknown + 1, rows = row "unknown" "unwritten" :: acc.rows }

                _ ->
                    { acc | flows = acc.flows + 1, unknown = acc.unknown + 1, rows = row "unknown" "partial" :: acc.rows }

        _ ->
            acc


{-| Returns whether the printed keys of two members agree in their first two parts,
which say what kind of member it is and name the function. The type or spec comes
after them, and one function can have a member for each. For a partial application
the number of arguments must agree too.
-}
sameFunction : Ctx -> Int -> Int -> Bool
sameFunction ctx a b =
    let
        base : Int -> List String
        base m =
            case String.split "|" (ctx.member m) of
                "p" :: g :: n :: _ ->
                    [ "p", g, n ]

                parts ->
                    List.take 2 parts
    in
    base a == base b
