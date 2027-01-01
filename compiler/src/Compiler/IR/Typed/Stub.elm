module Compiler.IR.Typed.Stub exposing
    ( Stub, Entry, Shape(..), Definition, Cycle, Member, Callee
    , of_, shapeOf, entryOf, nodeWithoutBody
    , calleeOf, cost, isLeaf
    , differences
    )

{-| What a build has to know of a module when nothing asks for the bodies of its definitions.

A _stub_ is made from the typed artifact of one module (`of_`) and stands at the front of the module's `.ecot` file
(`Compiler.IR.Typed.ModuleFile`), where it is read without the bodies behind it. Every fact in it follows from that module's own artifact, before the
passes that run ahead of the monomorphizer. A fact that also rests on another module is not in it, since nothing would renew it when that module
changes: where a chain of aliases ends and the number of parameters after eta expansion are two such facts.

The nodes are of three sorts, and a reader must not take one for another (`Shape`): a global that has no node is not in `globals`; a node that is
`Whole` can be looked at as if the module were loaded; and of a node that is `Body` or `Group` the stub says what it can, and its body is in
the file. So the question whether a global is a constructor under another name, or an alias, has an answer in the stub for every global.

Beside each fact stands what reads it. `differences` compares a stub with the one that the bodies give, and a build that checks its stubs
(`test.stubCheck`) stops at the first difference.

@docs Stub, Entry, Shape, Definition, Cycle, Member, Callee
@docs of_, shapeOf, entryOf, nodeWithoutBody
@docs calleeOf, cost, isLeaf
@docs differences

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeVars as Vars
import Data.Map
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Maybe.Extra as Maybe
import Set exposing (Set)


{-| The facts of one module.

  - `env`: its name, its imports and its custom types.
  - `globals`: every global that has a node, by its name. The numbers of the program's globals are the positions among all of them.
  - `usesDebug`: whether one of its bodies uses `Debug`, for the check that `--optimize` makes.
  - `uses`: the globals that its bodies name, those of its own among them, in the order of their keys.
  - `kernels`: the kernel functions that its bodies name, each as prefix, home and name, in order.

-}
type alias Stub id =
    { env : TypeEnv.ModuleTypeEnv
    , globals : Dict Name (Entry id)
    , usesDebug : Bool
    , uses : List TOpt.Global
    , kernels : List ( Name, Name, Name )
    }


{-| The facts of one global.

  - `annotation`: its declared type, if it has one.
  - `roots`: the solver's variable and the class (`number`, `comparable`, ...) of each type variable in that type.

-}
type alias Entry id =
    { shape : Shape id
    , annotation : Maybe (Can.Annotation id)
    , roots : Maybe (Dict Name Vars.RootedVar)
    }


{-| What the stub has of a node.

  - `Whole`: the node itself. It has no body (a constructor, a link, a port), or it is a definition whose body is one reference to a global, a
    constructor or a kernel function. Aliases, kernel aliases and constructors under another name are all of this shape.
  - `Body`: a definition with any other body.
  - `Group`: a cycle.

-}
type Shape id
    = Whole (TOpt.Node id)
    | Body (Definition id)
    | Group (Cycle id)


{-| A definition whose body is not in the stub: its type, and its body's `Callee`. `tracked` tells a `TrackedDefine` from a `Define`. `names` are the
globals of its own module that the body names, in order: a search for definitions that lead to each other never leaves the module.
-}
type alias Definition id =
    { tipe : Can.Type id
    , tracked : Bool
    , callee : Callee
    , names : List Name
    }


{-| A cycle: the names that it is found by, its values and its functions, each in their order, and the globals of its own module that its bodies name.
-}
type alias Cycle id =
    { members : List Name
    , values : List (Member id)
    , functions : List (Member id)
    , names : List Name
    }


{-| A definition in a cycle. `tipe` is the type of a value's body, and what the node says of a function.
-}
type alias Member id =
    { name : Name
    , tipe : Can.Type id
    , callee : Callee
    }


{-| The number of parameters that a body is written with (or of arguments, for a constructor), 0 for a body that is no lambda, and the size of
the body inside the lambda, as `cost` measures it.
-}
type alias Callee =
    { arity : Int
    , cost : Int
    }


{-| Makes the stub of a module from its typed artifact.
-}
of_ : { a | typedGraph : TOpt.LocalGraph id, typeEnv : TypeEnv.ModuleTypeEnv } -> Stub id
of_ artifact =
    let
        (TOpt.LocalGraph data) =
            artifact.typedGraph

        named : Named
        named =
            Data.Map.foldl (\_ node acc -> List.foldl namedIn acc (bodiesOf node)) nothingNamed data.nodes
    in
    { env = artifact.typeEnv
    , globals =
        Data.Map.foldl
            (\(TOpt.Global home name) node acc ->
                Dict.insert name { shape = shapeOf home node, annotation = Dict.get name data.annotations, roots = Dict.get name data.schemeRoots } acc
            )
            Dict.empty
            data.nodes
    , usesDebug = named.debug
    , uses = Dict.values named.globals
    , kernels = Set.toList named.kernels
    }


{-| Returns the facts of a global of the module, or `Nothing` if it has no node.
-}
entryOf : Name -> Stub id -> Maybe (Entry id)
entryOf name stub =
    Dict.get name stub.globals


{-| Returns what the stub of the module `home` has of one of its nodes.
-}
shapeOf : ModuleName.Canonical -> TOpt.Node id -> Shape id
shapeOf home node =
    let
        names : List Name
        names =
            List.foldl namedIn nothingNamed (bodiesOf node)
                |> .globals
                |> Dict.values
                |> List.filterMap
                    (\(TOpt.Global h name) ->
                        if h == home then
                            Just name

                        else
                            Nothing
                    )
    in
    case node of
        TOpt.Define body _ meta ->
            if isLeaf body then
                Whole node

            else
                Body { tipe = meta.tipe, tracked = False, callee = calleeOf body, names = names }

        TOpt.TrackedDefine _ body _ meta ->
            if isLeaf body then
                Whole node

            else
                Body { tipe = meta.tipe, tracked = True, callee = calleeOf body, names = names }

        TOpt.Cycle members values functions _ ->
            Group
                { members = members
                , values = List.map (\( name, body ) -> { name = name, tipe = TOpt.typeOf body, callee = calleeOf body }) values
                , functions = List.map functionOf functions
                , names = names
                }

        _ ->
            Whole node


functionOf : TOpt.Def id -> Member id
functionOf def =
    case def of
        TOpt.Def _ name body tipe ->
            { name = name, tipe = tipe, callee = calleeOf body }

        TOpt.TailDef _ name params body tipe _ ->
            { name = name, tipe = tipe, callee = { arity = List.length params, cost = cost body } }


{-| Returns the node of an entry if the stub has all of it, and `Nothing` if its body is in the file only.
-}
nodeWithoutBody : Entry id -> Maybe (TOpt.Node id)
nodeWithoutBody entry =
    case entry.shape of
        Whole node ->
            Just node

        Body _ ->
            Nothing

        Group _ ->
            Nothing


{-| Tells whether a body is one reference to something that is defined elsewhere.
-}
isLeaf : TOpt.Expr id -> Bool
isLeaf expr =
    case expr of
        TOpt.VarKernel _ _ _ _ _ ->
            True

        TOpt.VarGlobal _ _ _ ->
            True

        TOpt.VarBox _ _ _ ->
            True

        TOpt.VarEnum _ _ _ _ ->
            True

        _ ->
            False


bodiesOf : TOpt.Node id -> List (TOpt.Expr id)
bodiesOf node =
    case node of
        TOpt.Define body _ _ ->
            [ body ]

        TOpt.TrackedDefine _ body _ _ ->
            [ body ]

        TOpt.Cycle _ values functions _ ->
            List.map Tuple.second values
                ++ List.map
                    (\def ->
                        case def of
                            TOpt.Def _ _ body _ ->
                                body

                            TOpt.TailDef _ _ _ body _ _ ->
                                body
                    )
                    functions

        _ ->
            []


type alias Named =
    { globals : Dict String TOpt.Global
    , kernels : Set ( Name, Name, Name )
    , debug : Bool
    }


nothingNamed : Named
nothingNamed =
    { globals = Dict.empty, kernels = Set.empty, debug = False }


{-| Adds what an expression and all expressions in it name.
-}
namedIn : TOpt.Expr id -> Named -> Named
namedIn expr acc =
    let
        global : TOpt.Global -> Named
        global g =
            { acc | globals = Dict.insert (TOpt.toComparableGlobal g) g acc.globals }
    in
    case expr of
        TOpt.VarGlobal _ g _ ->
            global g

        TOpt.VarEnum _ g _ _ ->
            global g

        TOpt.VarBox _ g _ ->
            global g

        TOpt.VarCycle _ home name _ ->
            global (TOpt.Global home name)

        TOpt.VarKernel _ prefix home name _ ->
            { acc | kernels = Set.insert ( prefix, home, name ) acc.kernels }

        TOpt.VarDebug _ _ _ _ _ ->
            { acc | debug = True }

        _ ->
            List.foldl namedIn acc (FreeLocals.children expr)



-- ====== THE SIZE OF A BODY ======


{-| Returns the `Callee` of a definition body: a lambda's parameter count and
the cost of its inner body, or arity 0 and the whole body's cost for a bare
value.
-}
calleeOf : TOpt.Expr id -> Callee
calleeOf expr =
    case expr of
        TOpt.Function _ ps body _ ->
            { arity = List.length ps, cost = cost body }

        TOpt.TrackedFunction _ ps body _ ->
            { arity = List.length ps, cost = cost body }

        _ ->
            -- Arity 0 in the syntactic table; calls are merged into it only
            -- if `buildPostArity` predicts that it will expand.
            { arity = 0, cost = cost expr }


{-| Returns a size estimate of an expression, the measure `etaThreshold` bounds:
a fixed weight per node kind plus the cost of its parts, and 1 for a leaf.
-}
cost : TOpt.Expr id -> Int
cost expr =
    case expr of
        TOpt.List _ items _ ->
            3 + sumBy cost items

        TOpt.Function _ _ body _ ->
            5 + cost body

        TOpt.TrackedFunction _ _ body _ ->
            5 + cost body

        TOpt.Call _ func args _ ->
            5 + cost func + sumBy cost args

        TOpt.TailCall _ args _ ->
            5 + sumBy (\( _, e ) -> cost e) args

        TOpt.If branches final _ ->
            2 + sumBy (\( c, t ) -> cost c + cost t) branches + cost final

        TOpt.Let _ def body _ ->
            2 + costDef def + cost body

        TOpt.Destruct _ body _ ->
            2 + cost body

        TOpt.Case _ _ decider branches _ ->
            3 + costDecider decider + sumBy (\( _, e ) -> cost e) branches

        TOpt.Access inner _ _ _ ->
            1 + cost inner

        TOpt.Update _ inner fields _ ->
            3 + Data.Map.foldl (\_ e a -> a + cost e) (cost inner) fields

        TOpt.Record fields _ ->
            3 + Dict.foldl (\_ e a -> a + cost e) 0 fields

        TOpt.TrackedRecord _ fields _ ->
            3 + Data.Map.foldl (\_ e a -> a + cost e) 0 fields

        TOpt.Tuple _ a b rest _ ->
            3 + cost a + cost b + Maybe.unwrap 0 cost rest

        _ ->
            1


{-| Returns the `cost` of a decision tree: 1 for each `Chain` or `FanOut` node,
1 for each test of a `Chain`, 1 for each `Jump` leaf, and the `cost` of each
`Inline` leaf.
-}
costDecider : TOpt.Decider (TOpt.Choice id) -> Int
costDecider decider =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            cost e

        TOpt.Leaf (TOpt.Jump _) ->
            1

        TOpt.Chain tests ok ko ->
            1 + List.length (NE.toList tests) + costDecider ok + costDecider ko

        TOpt.FanOut _ branches fallback ->
            1 + sumBy (\( _, d ) -> costDecider d) (NE.toList branches) + costDecider fallback


{-| Returns the `cost` of a `let` definition's bound expression or body.
-}
costDef : TOpt.Def id -> Int
costDef def =
    case def of
        TOpt.Def _ _ bound _ ->
            cost bound

        TOpt.TailDef _ _ _ body _ _ ->
            cost body


{-| Returns the sum of `f` over a list.
-}
sumBy : (a -> Int) -> List a -> Int
sumBy f =
    List.foldl (\x acc -> acc + f x) 0




-- ====== THE CHECK ======


{-| Names every fact in which two stubs of one module differ, the first being the one that was read and the second the one that the bodies give.
A global is named with the fact.
-}
differences : Stub id -> Stub id -> List String
differences read made =
    let
        differs : String -> a -> a -> List String
        differs what a b =
            if a == b then
                []

            else
                [ what ]

        envs : List String
        envs =
            differs "the name of the module" read.env.home made.env.home
                ++ differs "its imports" read.env.imports made.env.imports
                ++ differs "its custom types" read.env.unions made.env.unions

        entry : Name -> Entry id -> Entry id -> List String
        entry name a b =
            differs (name ++ ": the shape") a.shape b.shape
                ++ differs (name ++ ": the declared type") a.annotation b.annotation
                ++ differs (name ++ ": the classes of its type variables") a.roots b.roots
    in
    envs
        ++ differs "whether it uses Debug" read.usesDebug made.usesDebug
        ++ differs "the globals that its bodies name" (List.map TOpt.toComparableGlobal read.uses) (List.map TOpt.toComparableGlobal made.uses)
        ++ differs "the kernel functions that its bodies name" read.kernels made.kernels
        ++ Dict.merge
            (\name _ acc -> (name ++ ": no such node") :: acc)
            (\name a b acc -> entry name a b ++ acc)
            (\name _ acc -> (name ++ ": missing") :: acc)
            read.globals
            made.globals
            []
