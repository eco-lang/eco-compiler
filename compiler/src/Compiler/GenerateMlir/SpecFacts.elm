module Compiler.GenerateMlir.SpecFacts exposing
    ( Facts, factsOfNode, collect, countsRow
    , CtorTables, ctorTables
    )

{-| Before code is generated for any function, some choices are made for the whole program:
which functions return their result in pieces, which constants are copied to where they
are used, and so on (`Compiler.GenerateMlir.Backend.buildContext`). Each depends on many
functions. If a build is to generate only what an edit changed, those choices have to be
made without the code of all the others.

So they are made from _facts_. The facts of a specialization are all that the choices
need of its node. They are found from the node alone (`factsOfNode`), given the settings
and the constructors of the types it mentions, so they can be kept from an earlier build.
What depends on another specialization is left open in them, and is settled when the
choice is made from the facts of all.

@docs Facts, factsOfNode, collect, countsRow
@docs CtorTables, ctorTables

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.ConstThunks as ConstThunks
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.ParamSplit as ParamSplit
import Compiler.GenerateMlir.StructReturn as StructReturn
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Kv exposing (Kv)


{-| The facts of one specialization.

  - `signature` is the types of its parameters and result.
  - `constructor` says which constructor it is, if it is one.
  - `structReturn`, `paramSplit` and `hashed` are for the choice of the functions with a
    `$sret`, `$psplit` and `$hashed` worker.
  - `thunk` is its body, if it is a value that may be a constant thunk.
  - `listTemplate` is for the choice of the `List` functions that become one op.
  - `closures` are the uids of its closures in the order that numbers them.
  - `copyable` is whether bytes fusion may copy its body, if it is not recursive.

-}
type alias Facts =
    { signature : Ctx.FuncSignature
    , constructor : Maybe Constructor
    , structReturn : StructReturn.Facts
    , paramSplit : ParamSplit.Facts
    , thunk : Maybe Mono.MonoExpr
    , hashed : HashedSpine.Facts
    , listTemplate : Maybe ListTemplate.Facts
    , closures : List Int
    , copyable : Bool
    }


{-| A constructor: that of a type with fields somewhere, with its home, its shape and the
type of the specialization, or that of an enum, with its tag.
-}
type Constructor
    = Ctor ModuleName.Canonical Mono.CtorShape Mono.MonoType
    | Enum Int


{-| Returns the facts of a node. `ctorShapes` gives the constructors of the types it
mentions.
-}
factsOfNode : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Facts
factsOfNode config ctorShapes node =
    { signature = Ctx.extractNodeSignature node
    , constructor =
        case node of
            Mono.MonoCtor home shape t ->
                Just (Ctor home shape t)

            Mono.MonoEnum _ _ tag _ ->
                Just (Enum tag)

            _ ->
                Nothing
    , structReturn = StructReturn.factsOf config ctorShapes node
    , paramSplit = ParamSplit.factsOf config ctorShapes node
    , thunk = ConstThunks.factsOf config.constThunks node
    , hashed = HashedSpine.factsOf config node
    , listTemplate = ListTemplate.factsOf config node
    , closures =
        if config.names.stable then
            StableNames.closureUids node

        else
            []
    , copyable = MonoInlineSimplify.isCopyable node
    }


{-| Returns the facts of each node of a graph, by SpecId.
-}
collect : Config.EcoConfig -> Mono.MonoGraph -> Array (Maybe Facts)
collect config (Mono.MonoGraph { nodes, ctorShapes }) =
    Array.map (Maybe.map (factsOfNode config ctorShapes)) nodes



{-| Returns a row `workers <spec> <counts>` with how much there is of each kind of fact for the
choice of workers, thunks and list ops: 1 for a function that could return its result in pieces,
the calls it makes in `let`s, the parameters that could be split and the calls that could use
that, the calls that make a `$hashed` worker and 1 for a function that could get one, 1 for a
constant body, and 1 for a function that could be a list op.
-}
countsRow : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Int -> Mono.MonoNode -> String
countsRow config ctorShapes specId node =
    let
        facts : Facts
        facts =
            factsOfNode config ctorShapes node

        one : Maybe a -> Int
        one m =
            if m == Nothing then
                0

            else
                1
    in
    String.join "\t"
        ("workers"
            :: String.fromInt specId
            :: List.map String.fromInt
                [ one facts.structReturn.candidate
                , List.length facts.structReturn.letCalls
                , List.length (List.filterMap identity facts.paramSplit.params)
                , List.length facts.paramSplit.sites
                , List.length facts.hashed.seeds
                , one facts.hashed.eligible
                , one facts.thunk
                , one facts.listTemplate
                ]
        )



-- ====== CONSTRUCTORS ======


{-| Four tables of constructor specs, by SpecId.

`ctorBySpec` is the constructor's shape. Enum constructors are not in it.

`nullConsBySpec` is the tag of a constructor that is a null-cons constant: each
nullary one that `CtorTag.embedsAsNullCons` accepts, and each enum one (no enum is one
of the embedded constants, see `Functions.generateEnum`). Whether the tag fits in a
null-cons constant is not checked here.

`constCtorBySpec` has the specs of `Maybe`'s `Nothing`, each with the name `"Nothing"`.
`Nothing` is not a null-cons constructor (see `Compiler.IR.Runtime.CtorTag`), but its
spec's whole body is a constant all the same. It is never an enum, as `Maybe` has
`Just a`.

`nullWordBySpec` is the null word of a nullable type's nullary constructor.

A reference to a spec in one of the last three can be emitted as the constant instead of
a call.

-}
type alias CtorTables =
    { ctorBySpec : Kv Int Mono.CtorShape
    , nullConsBySpec : Kv Int Int
    , constCtorBySpec : Kv Int String
    , nullWordBySpec : Kv Int Mono.NullWord
    }


{-| Builds the constructor tables from the facts of the nodes, by SpecId, and the nullable
types.
-}
ctorTables : Mono.LayoutMap Mono.NullableInfo -> Array (Maybe Facts) -> CtorTables
ctorTables nullable facts =
    let
        add : Int -> Constructor -> CtorTables -> CtorTables
        add specId constructor acc =
            case constructor of
                Ctor home shape t ->
                    let
                        shaped : CtorTables
                        shaped =
                            { acc | ctorBySpec = Kv.insert specId shape acc.ctorBySpec }
                    in
                    if List.isEmpty shape.fieldTypes then
                        addNullary specId home shape t shaped

                    else
                        shaped

                Enum tag ->
                    { acc | nullConsBySpec = Kv.insert specId tag acc.nullConsBySpec }

        addNullary : Int -> ModuleName.Canonical -> Mono.CtorShape -> Mono.MonoType -> CtorTables -> CtorTables
        addNullary specId home shape t acc =
            { acc
                | nullConsBySpec =
                    if CtorTag.embedsAsNullCons home shape.name then
                        Kv.insert specId shape.tag acc.nullConsBySpec

                    else
                        acc.nullConsBySpec
                , constCtorBySpec =
                    if isMaybeNothing home shape.name then
                        Kv.insert specId "Nothing" acc.constCtorBySpec

                    else
                        acc.constCtorBySpec
                , nullWordBySpec =
                    case Mono.layoutMapGet t nullable of
                        Just info ->
                            Kv.insert specId info.nullWord acc.nullWordBySpec

                        Nothing ->
                            acc.nullWordBySpec
            }
    in
    Array.foldl
        (\maybeFacts ( specId, acc ) ->
            case Maybe.andThen .constructor maybeFacts of
                Just constructor ->
                    ( specId + 1, add specId constructor acc )

                Nothing ->
                    ( specId + 1, acc )
        )
        ( 0
        , { ctorBySpec = Kv.empty
          , nullConsBySpec = Kv.empty
          , constCtorBySpec = Kv.empty
          , nullWordBySpec = Kv.empty
          }
        )
        facts
        |> Tuple.second


{-| Tells whether the constructor `ctorName` of module `home` is `Maybe`'s
`Nothing`, judged by the module as well as the name, so that a program's own
constructor named `Nothing` does not count.
-}
isMaybeNothing : ModuleName.Canonical -> Name.Name -> Bool
isMaybeNothing home ctorName =
    ctorName == "Nothing" && CtorTag.isEmbeddedConstantCtor home ctorName
