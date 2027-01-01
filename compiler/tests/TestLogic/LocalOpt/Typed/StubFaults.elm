module TestLogic.LocalOpt.Typed.StubFaults exposing (faults)

{-| Wrong stubs (`Compiler.IR.Typed.Stub`): for each kind of fact that a stub holds, one way in which it can be wrong. A comparison of a stub with what the
bodies give has to find each of them in every module that has a fact of that kind.

@docs faults

-}

import Compiler.Core.Index as Index
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.Stub as Stub exposing (Entry, Shape(..), Stub)
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Dict


{-| Every fault with its name. It changes each place of a stub that it fits, and leaves a stub without one as it is.
-}
faults : List ( String, Stub Name -> Stub Name )
faults =
    [ ( "type-of-definition", body (\d -> { d | tipe = result d.tipe }) )
    , ( "alias-in-type-of-definition", body (\d -> { d | tipe = unaliased d.tipe }) )
    , ( "type-of-cycle-value", group (\c -> { c | values = List.map (\m -> { m | tipe = Can.TUnit }) c.values }) )
    , ( "type-of-cycle-function", group (\c -> { c | functions = List.map (\m -> { m | tipe = result m.tipe }) c.functions }) )
    , ( "arity-over-3", body (\d -> { d | callee = few d.callee }) )
    , ( "arity-0", body (\d -> { d | callee = { arity = 0, cost = d.callee.cost } }) )
    , ( "arity-of-cycle-function", group (\c -> { c | functions = List.map (\m -> { m | callee = { arity = 0, cost = m.callee.cost } }) c.functions }) )
    , ( "tracked-as-plain", body (\d -> { d | tracked = False }) )
    , ( "plain-as-tracked", body (\d -> { d | tracked = True }) )
    , ( "cycle-function-as-value", group (\c -> { c | values = c.values ++ c.functions, functions = [] }) )
    , ( "leaf-as-body: global", leaf isGlobal )
    , ( "leaf-as-body: kernel", leaf isKernel )
    , ( "leaf-as-body: enum", leaf isEnum )
    , ( "leaf-as-body: box", leaf isBox )
    , ( "link-target", whole (\_ name node -> linkTo name node) )
    , ( "leaf-global-target", whole (\home _ node -> onLeaf (globalOf home) node) )
    , ( "leaf-kernel-target", whole (\_ _ node -> onLeaf kernelOf node) )
    , ( "leaf-type", whole (\_ _ node -> onLeaf leafType node) )
    , ( "constructor-number", whole (\_ _ node -> ctorNumber node) )
    , ( "constructor-arity", whole (\_ _ node -> ctorArity node) )
    , ( "constructor-type", whole (\_ _ node -> ctorType node) )
    , ( "enum-number", whole (\_ _ node -> enumNumber node) )
    , ( "box-type", whole (\_ _ node -> boxType node) )
    , ( "port-in-as-out", whole (\_ _ node -> portSwap True node) )
    , ( "port-out-as-in", whole (\_ _ node -> portSwap False node) )
    , ( "manager-as-link", whole (\home name node -> managerGone (TOpt.Global home name) node) )
    , ( "class-of-type-variable", entries (\_ _ e -> { e | roots = Maybe.map (Dict.map (\_ r -> { r | super = Nothing })) e.roots }) )
    , ( "roots-missing", entries (\_ _ e -> { e | roots = Nothing }) )
    , ( "declared-type", entries (\_ _ e -> { e | annotation = Maybe.map (\(Can.Forall free t) -> Can.Forall free (result t)) e.annotation }) )
    , ( "declared-type-variables", entries (\_ _ e -> { e | annotation = Maybe.map (\(Can.Forall _ t) -> Can.Forall Dict.empty t) e.annotation }) )
    , ( "declared-type-missing", entries (\_ _ e -> { e | annotation = Nothing }) )
    , ( "cost-over-60", body (\d -> { d | callee = { arity = d.callee.arity, cost = min 60 d.callee.cost } }) )
    , ( "cost-of-cycle-function", group (\c -> { c | functions = List.map (\m -> { m | callee = { arity = m.callee.arity, cost = min 20 m.callee.cost } }) c.functions }) )
    , ( "cost-of-cycle-value", group (\c -> { c | values = List.map (\m -> { m | callee = { arity = m.callee.arity, cost = 1 } }) c.values }) )
    , ( "debug", \s -> { s | usesDebug = False } )
    , ( "kernels-last", \s -> { s | kernels = allButLast s.kernels } )
    , ( "globals-of-other-modules", \s -> { s | uses = List.filter (\(TOpt.Global h _) -> h == s.env.home) s.uses } )
    , ( "globals-of-this-module", \s -> { s | uses = List.filter (\(TOpt.Global h _) -> h /= s.env.home) s.uses } )
    , ( "names-in-definition", body (\d -> { d | names = allButLast d.names }) )
    , ( "names-in-cycle", group (\c -> { c | names = [] }) )
    , ( "members-order", group (\c -> { c | members = List.reverse c.members }) )
    , ( "members-last", group (\c -> { c | members = allButLast c.members }) )
    , ( "cycle-function-missing", group (\c -> { c | functions = allButLast c.functions }) )
    , ( "cycle-value-missing", group (\c -> { c | values = allButLast c.values }) )
    , ( "global-missing", \s -> { s | globals = Dict.fromList (allButLast (Dict.toList s.globals)) } )
    , ( "imports-last", inEnv (\env -> { env | imports = allButLast env.imports }) )
    , ( "custom-types-last", inEnv (\env -> { env | unions = Dict.fromList (allButLast (Dict.toList env.unions)) }) )
    , ( "custom-type-last-constructor"
      , inEnv (\env -> { env | unions = Dict.map (\_ (Can.Union u) -> Can.Union { u | alts = allButLast u.alts }) env.unions })
      )
    ]


{-| Returns a list without its last element.
-}
allButLast : List a -> List a
allButLast xs =
    List.take (List.length xs - 1) xs


{-| Never says more than three parameters.
-}
few : Stub.Callee -> Stub.Callee
few callee =
    { arity = min 3 callee.arity, cost = callee.cost }


{-| Returns the type of a function without its first argument, and any other type as it is.
-}
result : Can.Type id -> Can.Type id
result t =
    case t of
        Can.TLambda _ _ b ->
            b

        Can.TAlias home name args aliased ->
            case aliased of
                Can.Holey _ ->
                    t

                Can.Filled inner ->
                    let
                        r =
                            result inner
                    in
                    if r == inner then
                        t

                    else
                        r

        _ ->
            t


{-| Returns a type with the aliases in it replaced by what they stand for.
-}
unaliased : Can.Type id -> Can.Type id
unaliased t =
    case t of
        Can.TAlias _ _ _ (Can.Filled inner) ->
            unaliased inner

        Can.TLambda slot a b ->
            Can.TLambda slot (unaliased a) (unaliased b)

        Can.TType home name args ->
            Can.TType home name (List.map unaliased args)

        _ ->
            t


{-| Changes the type environment.
-}
inEnv : (TypeEnv.ModuleTypeEnv -> TypeEnv.ModuleTypeEnv) -> Stub Name -> Stub Name
inEnv f s =
    { s | env = f s.env }


{-| Changes the facts of every global.
-}
entries : (TOpt.Global -> Name -> Entry Name -> Entry Name) -> Stub Name -> Stub Name
entries f s =
    { s | globals = Dict.map (\name e -> f (TOpt.Global s.env.home name) name e) s.globals }


{-| Changes what a stub has of every definition whose body is in the file only.
-}
body : (Stub.Definition Name -> Stub.Definition Name) -> Stub Name -> Stub Name
body f =
    entries
        (\_ _ e ->
            case e.shape of
                Body d ->
                    { e | shape = Body (f d) }

                _ ->
                    e
        )


{-| Changes what a stub has of every cycle.
-}
group : (Stub.Cycle Name -> Stub.Cycle Name) -> Stub Name -> Stub Name
group f =
    entries
        (\_ _ e ->
            case e.shape of
                Group c ->
                    { e | shape = Group (f c) }

                _ ->
                    e
        )


{-| Changes every node that the stub has whole.
-}
whole : (ModuleName.Canonical -> Name -> TOpt.Node Name -> TOpt.Node Name) -> Stub Name -> Stub Name
whole f s =
    entries
        (\_ name e ->
            case e.shape of
                Whole node ->
                    { e | shape = Whole (f s.env.home name node) }

                _ ->
                    e
        )
        s


{-| A definition that is one reference, as one whose body is not in the stub.
-}
leaf : (TOpt.Expr Name -> Bool) -> Stub Name -> Stub Name
leaf isIt =
    entries
        (\_ _ e ->
            case e.shape of
                Whole (TOpt.Define x _ meta) ->
                    if isIt x then
                        { e | shape = Body { tipe = meta.tipe, tracked = False, callee = Stub.calleeOf x, names = [] } }

                    else
                        e

                Whole (TOpt.TrackedDefine _ x _ meta) ->
                    if isIt x then
                        { e | shape = Body { tipe = meta.tipe, tracked = True, callee = Stub.calleeOf x, names = [] } }

                    else
                        e

                _ ->
                    e
        )


isGlobal : TOpt.Expr id -> Bool
isGlobal x =
    case x of
        TOpt.VarGlobal _ _ _ ->
            True

        _ ->
            False


isKernel : TOpt.Expr id -> Bool
isKernel x =
    case x of
        TOpt.VarKernel _ _ _ _ _ ->
            True

        _ ->
            False


isEnum : TOpt.Expr id -> Bool
isEnum x =
    case x of
        TOpt.VarEnum _ _ _ _ ->
            True

        _ ->
            False


isBox : TOpt.Expr id -> Bool
isBox x =
    case x of
        TOpt.VarBox _ _ _ ->
            True

        _ ->
            False


{-| Changes the body of a definition that is one reference.
-}
onLeaf : (TOpt.Expr id -> TOpt.Expr id) -> TOpt.Node id -> TOpt.Node id
onLeaf f node =
    case node of
        TOpt.Define x deps meta ->
            TOpt.Define (f x) deps meta

        TOpt.TrackedDefine region x deps meta ->
            TOpt.TrackedDefine region (f x) deps meta

        _ ->
            node


{-| Makes a reference to a global one to the global of the same name in another module.
-}
globalOf : ModuleName.Canonical -> TOpt.Expr id -> TOpt.Expr id
globalOf home x =
    case x of
        TOpt.VarGlobal region (TOpt.Global _ name) meta ->
            TOpt.VarGlobal region (TOpt.Global home name) meta

        TOpt.VarEnum region (TOpt.Global _ name) i meta ->
            TOpt.VarEnum region (TOpt.Global home name) i meta

        TOpt.VarBox region (TOpt.Global _ name) meta ->
            TOpt.VarBox region (TOpt.Global home name) meta

        _ ->
            x


{-| Names another kernel function.
-}
kernelOf : TOpt.Expr id -> TOpt.Expr id
kernelOf x =
    case x of
        TOpt.VarKernel region prefix home _ meta ->
            TOpt.VarKernel region prefix home "other" meta

        _ ->
            x


{-| Gives a reference the type of what it returns.
-}
leafType : TOpt.Expr id -> TOpt.Expr id
leafType x =
    let
        less : TOpt.Meta id -> TOpt.Meta id
        less meta =
            { meta | tipe = result meta.tipe }
    in
    case x of
        TOpt.VarGlobal region g meta ->
            TOpt.VarGlobal region g (less meta)

        TOpt.VarKernel region p h n meta ->
            TOpt.VarKernel region p h n (less meta)

        TOpt.VarBox region g meta ->
            TOpt.VarBox region g (less meta)

        _ ->
            x


{-| Lets a link lead to the given name.
-}
linkTo : Name -> TOpt.Node id -> TOpt.Node id
linkTo name node =
    case node of
        TOpt.Link (TOpt.Global home _) ->
            TOpt.Link (TOpt.Global home name)

        _ ->
            node


{-| Makes every constructor the first of its type.
-}
ctorNumber : TOpt.Node id -> TOpt.Node id
ctorNumber node =
    case node of
        TOpt.Ctor _ arity t ->
            TOpt.Ctor Index.first arity t

        _ ->
            node


{-| Never says more than one argument.
-}
ctorArity : TOpt.Node id -> TOpt.Node id
ctorArity node =
    case node of
        TOpt.Ctor i arity t ->
            TOpt.Ctor i (min 1 arity) t

        _ ->
            node


{-| Takes an argument from the type of a constructor.
-}
ctorType : TOpt.Node id -> TOpt.Node id
ctorType node =
    case node of
        TOpt.Ctor i arity t ->
            TOpt.Ctor i arity (result t)

        _ ->
            node


{-| Makes every constructor without arguments the first of its type.
-}
enumNumber : TOpt.Node id -> TOpt.Node id
enumNumber node =
    case node of
        TOpt.Enum _ t ->
            TOpt.Enum Index.first t

        _ ->
            node


{-| Takes the argument from the type of a constructor.
-}
boxType : TOpt.Node id -> TOpt.Node id
boxType node =
    case node of
        TOpt.Box t ->
            TOpt.Box (result t)

        _ ->
            node


{-| Makes an incoming port an outgoing one, or the other way round.
-}
portSwap : Bool -> TOpt.Node id -> TOpt.Node id
portSwap isIn node =
    case ( isIn, node ) of
        ( True, TOpt.PortIncoming meta ) ->
            TOpt.PortOutgoing meta

        ( False, TOpt.PortOutgoing meta ) ->
            TOpt.PortIncoming meta

        _ ->
            node


{-| Puts a link in the place of an effect manager.
-}
managerGone : TOpt.Global -> TOpt.Node id -> TOpt.Node id
managerGone global node =
    case node of
        TOpt.Manager ->
            TOpt.Link global

        _ ->
            node
