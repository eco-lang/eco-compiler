module Compiler.Monomorphize.Solver.FlowCheck exposing (Counts, check)

{-| A check of the lambda sets of the specs the work loop made, independent of
how they were computed (LSS\_046): wherever a function value goes from one place to
another, the set of the place it comes from must be included in the set of the
place it goes to. A set (`LSet`) is a claim that no other function is there, and
translation turns a call of a place with one member into a call of that member, so
a flow that is not included is a call that can run the wrong function.

Test only: runs under bit 32 of `Config.TestConfig.loopCheck`.

The flows are: argument to parameter, for a call of a spec, a local or any other
expression, and for a tail call; result of a callee to the call; body to the result
of a function; branch to `if` or `case`; element to list, tuple and record; and a
part taken out of a tuple or record. A parameter of a function type goes the
other way. Parts taken out of a constructor are not checked, since the types of its
fields are not in the graph; the parameters of a custom type are taken as covariant.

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


{-| How many flows into a set there were; how many bring a member the set does
not have (`bad`), or functions that are not known (`unknown`); how many reads out
of a constructor were passed over; and a row for each flow that is not included.
-}
type alias Counts =
    { flows : Int
    , bad : Int
    , unknown : Int
    , skipped : Int
    , rows : List String
    }


type alias Ctx =
    { typeOfSpec : Int -> Maybe Mono.MonoType
    , label : String
    , member : Int -> String
    }


type alias Env =
    Dict Name Mono.MonoType


{-| Checks every spec's node.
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


checkNode : Ctx -> Maybe Mono.MonoType -> Mono.MonoNode -> Counts -> Counts
checkNode ctx key node acc =
    case node of
        Mono.MonoDefine e _ ->
            case ( e, key ) of
                ( Mono.MonoClosure info body _, Just to ) ->
                    -- The spec is the function its own arrows name.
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


functionType : List ( Name, Mono.MonoType ) -> Mono.MonoType -> Mono.MonoType
functionType params result =
    List.foldr (\( _, t ) r -> Mono.mFunction Mono.topDeclOther [ t ] r) result params


bindAll : List ( Name, Mono.MonoType ) -> Env -> Env
bindAll params env =
    List.foldl (\( n, t ) acc -> Dict.insert n t acc) env params


{-| The type of the place an expression's value comes from: a variable's is its
binding's, not the one the use carries.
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


{-| The type whose parameters a callee's arguments go to.
-}
calleeType : Ctx -> Env -> Mono.MonoExpr -> Mono.MonoType
calleeType ctx env e =
    case e of
        Mono.MonoVarGlobal _ sid t ->
            Maybe.withDefault t (ctx.typeOfSpec sid)

        _ ->
            typeIn ctx env e


exprs : Ctx -> Env -> List Mono.MonoExpr -> Counts -> Counts
exprs ctx env es acc =
    List.foldl (expr ctx env) acc es


{-| Checks `e` and gives its value to a place of type `to`.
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


{-| `t` with the head set of `own`, a function's own.
-}
withHead : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
withHead own t =
    case ( own, t ) of
        ( Mono.MFunction a _ _, Mono.MFunction _ args ret ) ->
            Mono.mFunction a (List.map Hash.value args) (Hash.value ret)

        _ ->
            t


headOnly : Mono.MonoType -> Mono.MonoType
headOnly t =
    case t of
        Mono.MFunction a _ _ ->
            Mono.mFunction a [] Mono.MUnit

        _ ->
            Mono.MUnit


{-| Checks a local definition and binds its name.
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


destructed : Ctx -> Env -> Mono.MonoPath -> Mono.MonoType -> Counts -> Counts
destructed ctx env path t acc =
    flow ctx "path" (Mono.getMonoPathType path) t (pathFlow ctx env path acc)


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


{-| The parts a path passes: a tuple's or record's part goes to the type the
path has after it, and the root variable's to the path's root.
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


skip : Counts -> Counts
skip acc =
    { acc | skipped = acc.skipped + 1 }


{-| Gives the arguments to the parameters of `calleeT` and what is left of it to the
call, at type `t`.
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


{-| A function's own type against the parameters and the body it is made of.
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


{-| Counts what goes from a place of type `from` to one of type `to`.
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


{-| A global's function has one id before its type is ground and another after; both
name the same code.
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
