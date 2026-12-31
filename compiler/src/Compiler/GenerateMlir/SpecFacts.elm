module Compiler.GenerateMlir.SpecFacts exposing
    ( Facts, Constructor(..), factsOfNode, countsRow
    , shapeOf, isConstant, constantOf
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
choice is made from the facts of all (`Compiler.GenerateMlir.TablesRun`).

@docs Facts, Constructor, factsOfNode, countsRow
@docs shapeOf, isConstant, constantOf

-}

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


{-| The facts of one specialization.

  - `signature` is the types of its parameters and result.
  - `constructor` says which constructor it is, if it is one.
  - `structReturn`, `paramSplit` and `hashed` are for the choice of the functions with a
    `$sret`, `$psplit` and `$hashed` worker.
  - `thunk` is what it asks of others and its body, if it is a value that may be a constant
    thunk.
  - `listTemplate` is for the choice of the `List` functions that become one op.
  - `closures` are its closures as `StableNames.closureUids` gives them, for their
    symbols.
  - `copyable` is whether bytes fusion may copy its body, if it is not recursive.

-}
type alias Facts =
    { signature : Ctx.FuncSignature
    , constructor : Maybe Constructor
    , structReturn : Maybe StructReturn.Row
    , paramSplit : Maybe ParamSplit.Row
    , thunk : Maybe ConstThunks.Thunk
    , hashed : Maybe HashedSpine.Row
    , listTemplate : Maybe ListTemplate.Row
    , closures : List ( Int, Maybe Int )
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
    , structReturn = StructReturn.rowOf config ctorShapes node
    , paramSplit = ParamSplit.rowOf config ctorShapes node
    , thunk = ConstThunks.thunkOf config.constThunks node
    , hashed = HashedSpine.rowOf config node
    , listTemplate = ListTemplate.rowOf config node
    , closures =
        if config.names.stable then
            StableNames.closureUids node

        else
            []
    , copyable = MonoInlineSimplify.isCopyable node
    }


{-| Returns a row `workers <spec> <counts>` with how much there is of each kind of fact for the
choice of workers, thunks and list ops: 1 for a function that could return its result in pieces,
the parameters that could be split, the calls that make a `$hashed` worker and 1 for a function that could get one, 1 for a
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
                [ one facts.structReturn
                , List.length (List.filterMap identity (Maybe.withDefault [] facts.paramSplit))
                , List.length (Maybe.withDefault [] (Maybe.map .seeds facts.hashed))
                , one (Maybe.andThen .eligible facts.hashed)
                , one facts.thunk
                , one facts.listTemplate
                ]
        )



-- ====== CONSTRUCTORS ======


{-| Returns the shape of the constructor that the spec is, if it is one and its type is no enum.
-}
shapeOf : { a | constructor : Maybe Constructor } -> Maybe Mono.CtorShape
shapeOf facts =
    case facts.constructor of
        Just (Ctor _ shape _) ->
            Just shape

        _ ->
            Nothing


{-| Tells whether the spec is a constant by itself: a constructor without fields that is a null-cons constant
or `Maybe`'s `Nothing`.

The null-cons constants are the constructors that `CtorTag.embedsAsNullCons` accepts and those of an enum
(no enum is one of the embedded constants, see `Functions.generateEnum`). `Nothing` is not a null-cons
constructor (see `Compiler.IR.Runtime.CtorTag`), but its spec's whole body is a constant all the same. It is
never an enum, as `Maybe` has `Just a`.

-}
isConstant : { a | constructor : Maybe Constructor } -> Bool
isConstant facts =
    case facts.constructor of
        Just (Ctor home shape _) ->
            List.isEmpty shape.fieldTypes && (CtorTag.embedsAsNullCons home shape.name || isMaybeNothing home shape.name)

        Just (Enum _) ->
            True

        Nothing ->
            False


{-| Returns what a reference to the spec emits in place of a call, if it is a constructor without fields that has a
constant: the null word of a nullable type, given those types, or what `isConstant` accepts. Whether the tag of a
null-cons constant fits is not checked here.
-}
constantOf : Mono.LayoutMap Mono.NullableInfo -> { a | constructor : Maybe Constructor } -> Maybe Ctx.Arity0Ref
constantOf nullable facts =
    case facts.constructor of
        Just (Ctor home shape t) ->
            if not (List.isEmpty shape.fieldTypes) then
                Nothing

            else
                case Mono.layoutMapGet t nullable of
                    Just info ->
                        Just (Ctx.NullWordRef info.nullWord)

                    Nothing ->
                        if CtorTag.embedsAsNullCons home shape.name then
                            Just (Ctx.NullConsRef shape.tag)

                        else if isMaybeNothing home shape.name then
                            Just Ctx.ConstCtorRef

                        else
                            Nothing

        Just (Enum tag) ->
            Just (Ctx.NullConsRef tag)

        Nothing ->
            Nothing


{-| Tells whether the constructor `ctorName` of module `home` is `Maybe`'s
`Nothing`, judged by the module as well as the name, so that a program's own
constructor named `Nothing` does not count.
-}
isMaybeNothing : ModuleName.Canonical -> Name.Name -> Bool
isMaybeNothing home ctorName =
    ctorName == "Nothing" && CtorTag.isEmbeddedConstantCtor home ctorName
