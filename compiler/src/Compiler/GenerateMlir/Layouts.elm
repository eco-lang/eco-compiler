module Compiler.GenerateMlir.Layouts exposing
    ( Layouts, empty, fromCtorShapes, withReprInfo
    , ctorShapes, nullable, tagForm, isTagged
    , Guard, withGuard
    , Entry, entryOf, allCtorShapes, laidOutTypes, describedShapes, describedNullable, describedTagForms, isErasedWrapper, eraseType
    )

{-| Code generation asks how the values of a custom type are represented: which
constructors the type has, with which fields, whether it is nullable or a tagged union.
The answers are the type's _layout_. This module holds the layouts of the program's
types, and every read of one goes through it.

There are two kinds of reader, and each has functions of its own.

  - Code that generates the output of a unit (`Compiler.GenerateMlir.Units`) uses
    `ctorShapes`, `nullable`, `tagForm` and `isTagged`. What they return can reach the
    unit's fragment, so it must be covered by the unit's key
    (`Compiler.GenerateMlir.Slices`). Each takes the name of its reader. With a guard
    set (`withGuard`), a read of a layout that the key does not cover stops the compiler.
  - Code whose reads do not reach a fragment of specs, or that makes the key itself, uses
    the functions from `entryOf` on. These are the registration of types, the type
    descriptors, the slices and the facts of the loop check.

A layout is made of five tables, all of them keyed by `Mono.LayoutMap`. `ctorShapes` is
that of the graph. `printShapes`, `erasedKeys`, `nullable` and `tagged` are those of
`Mono.ReprInfo`.

@docs Layouts, empty, fromCtorShapes, withReprInfo
@docs ctorShapes, nullable, tagForm, isTagged
@docs Guard, withGuard
@docs Entry, entryOf, allCtorShapes, laidOutTypes, describedShapes, describedNullable, describedTagForms, isErasedWrapper, eraseType

-}

import Compiler.Core.Name as Name
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import System.Crash exposing (crash)


{-| The layouts of the program's custom types.
-}
type Layouts
    = Layouts Tables (Maybe Guard)


{-| The five tables of layouts, and `erasable`, the erased wrapper types in the form
`EraseWrappers.eraseType` takes.
-}
type alias Tables =
    { ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , printShapes : Mono.LayoutMap (List Mono.CtorShape)
    , erasedKeys : Mono.LayoutMap ()
    , erasable : EraseWrappers.Erasable
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    }


{-| No layouts.
-}
empty : Layouts
empty =
    fromCtorShapes Mono.layoutMapEmpty


{-| Returns the layouts of a program that represents every type in the ordinary way,
from the constructors of its types.
-}
fromCtorShapes : Mono.LayoutMap (List Mono.CtorShape) -> Layouts
fromCtorShapes shapes =
    Layouts
        { ctorShapes = shapes
        , printShapes = Mono.layoutMapEmpty
        , erasedKeys = Mono.layoutMapEmpty
        , erasable = EraseWrappers.erasableFromList []
        , nullable = Mono.layoutMapEmpty
        , tagged = Mono.layoutMapEmpty
        }
        Nothing


{-| Returns the layouts with the graph's tables of changed representations in place of
those they had, and without a guard.
-}
withReprInfo : Mono.ReprInfo -> Layouts -> Layouts
withReprInfo repr (Layouts l _) =
    Layouts
        { l
            | printShapes = repr.printShapes
            , erasedKeys = repr.erasedKeys
            , erasable = erasableOf repr
            , nullable = repr.nullable
            , tagged = repr.tagged
        }
        Nothing


{-| Returns the erased wrapper types, each with its field's type from before
erasure, in the form `EraseWrappers.eraseType` takes.
-}
erasableOf : Mono.ReprInfo -> EraseWrappers.Erasable
erasableOf repr =
    Mono.layoutMapFoldl
        (\key _ acc ->
            case Mono.layoutMapGet key repr.printShapes of
                Just [ { fieldTypes } ] ->
                    case fieldTypes of
                        [ field ] ->
                            ( key, field ) :: acc

                        _ ->
                            acc

                _ ->
                    acc
        )
        []
        repr.erasedKeys
        |> EraseWrappers.erasableFromList



-- ====== READS THAT CAN REACH A FRAGMENT ======


{-| Returns the constructors of the type `t`, or `Nothing` when it is not a custom type
or its constructors are not known.
-}
ctorShapes : String -> Mono.MonoType -> Layouts -> Maybe (List Mono.CtorShape)
ctorShapes reader t layouts =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t (readBy reader t layouts).ctorShapes

        _ ->
            Nothing


{-| Returns how `t` is represented when `Compiler.MonoOpt.NullableMaybe` made it
nullable, and `Nothing` otherwise.
-}
nullable : String -> Mono.MonoType -> Layouts -> Maybe Mono.NullableInfo
nullable reader t layouts =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t (readBy reader t layouts).nullable

        _ ->
            Nothing


{-| Returns the tag and form of the constructor `ctorName` of `t` when `t` is a
tagged union (`Mono.TagForm`), and `Nothing` when it is not or has no such
constructor.
-}
tagForm : String -> Mono.MonoType -> Name.Name -> Layouts -> Maybe ( Int, Mono.TagForm )
tagForm reader t ctorName layouts =
    case t of
        Mono.MCustom _ _ _ ->
            let
                l : Tables
                l =
                    readBy reader t layouts
            in
            case Mono.layoutMapGet t l.tagged of
                Just forms ->
                    case ( List.filter (\( n, _ ) -> n == ctorName) forms, Mono.layoutMapGet t l.ctorShapes ) of
                        ( ( _, form ) :: _, Just shapes ) ->
                            case List.filter (\sh -> sh.name == ctorName) shapes of
                                sh :: _ ->
                                    Just ( sh.tag, form )

                                [] ->
                                    Nothing

                        _ ->
                            Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns whether `t` is a tagged union (`Mono.TagForm`).
-}
isTagged : String -> Mono.MonoType -> Layouts -> Bool
isTagged reader t layouts =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapMember t (readBy reader t layouts).tagged

        _ ->
            False


{-| Returns the tables, for the reader `reader` to look the custom type `t` up in. Stops
the compiler when there is a guard and `t` is not one of its types.
-}
readBy : String -> Mono.MonoType -> Layouts -> Tables
readBy reader t (Layouts l maybeGuard) =
    case maybeGuard of
        Nothing ->
            l

        Just guard ->
            if Mono.layoutMapMember t guard.types then
                l

            else
                crash
                    ("layout guard: the unit "
                        ++ guard.unit
                        ++ ": "
                        ++ reader
                        ++ " reads the layout of "
                        ++ Mono.monoTypeToDebugString t
                        ++ " ("
                        ++ Mono.toComparableLayoutType t
                        ++ ")"
                        ++ ", which the unit's key does not cover (CGEN_118; Compiler.GenerateMlir.Slices)"
                    )



-- ====== THE GUARD ======


{-| The layouts that the code of the unit `unit` may read: those of the custom types in
`types`, which are the types whose layout is in the unit's key
(`Slices.typesWithLayout`).
-}
type alias Guard =
    { unit : String
    , types : Mono.LayoutMap ()
    }


{-| Returns the layouts with the guard given, or with none.

`ctorShapes`, `nullable`, `tagForm` and `isTagged` then stop the compiler when they are
asked for a custom type that the guard does not have. The functions for other readers do
not ask the guard.

-}
withGuard : Maybe Guard -> Layouts -> Layouts
withGuard guard (Layouts l _) =
    Layouts l guard



-- ====== READS THAT DO NOT ======


{-| The layout of one custom type: what each of the five tables has for it.
-}
type alias Entry =
    { ctorShapes : Maybe (List Mono.CtorShape)
    , printShapes : Maybe (List Mono.CtorShape)
    , erased : Bool
    , nullable : Maybe Mono.NullableInfo
    , tagged : Maybe (List ( Name.Name, Mono.TagForm ))
    }


{-| Returns the whole layout of the custom type `t`, which `Slices.layoutHash` hashes.
-}
entryOf : Mono.MonoType -> Layouts -> Entry
entryOf t (Layouts l _) =
    { ctorShapes = Mono.layoutMapGet t l.ctorShapes
    , printShapes = Mono.layoutMapGet t l.printShapes
    , erased = Mono.layoutMapMember t l.erasedKeys
    , nullable = Mono.layoutMapGet t l.nullable
    , tagged = Mono.layoutMapGet t l.tagged
    }


{-| Returns the constructors of all types, as `fromCtorShapes` was given them.
-}
allCtorShapes : Layouts -> Mono.LayoutMap (List Mono.CtorShape)
allCtorShapes (Layouts l _) =
    l.ctorShapes


{-| Returns the types that any of the five tables has. For every other type, `entryOf`
gives an entry with nothing in it.
-}
laidOutTypes : Layouts -> Mono.LayoutMap ()
laidOutTypes (Layouts l _) =
    let
        addKeys : Mono.LayoutMap v -> Mono.LayoutMap () -> Mono.LayoutMap ()
        addKeys table acc0 =
            Mono.layoutMapFoldl
                (\t _ acc ->
                    if Mono.layoutMapMember t acc then
                        acc

                    else
                        Mono.layoutMapInsert t () acc
                )
                acc0
                table
    in
    Mono.layoutMapMap (\_ _ -> ()) l.ctorShapes
        |> addKeys l.printShapes
        |> addKeys l.erasedKeys
        |> addKeys l.nullable
        |> addKeys l.tagged


{-| Returns the constructors that the custom type `t` is described with to the runtime:
from `printShapes` when it has the type, which are those from before wrapper types were
erased, else from `ctorShapes`. The list is empty when neither has it.
-}
describedShapes : Mono.MonoType -> Layouts -> List Mono.CtorShape
describedShapes t (Layouts l _) =
    case Mono.layoutMapGet t l.printShapes of
        Just shapes ->
            shapes

        Nothing ->
            Mono.layoutMapGet t l.ctorShapes |> Maybe.withDefault []


{-| Returns the constructor forms of `printType`, a registered type that can
mention erased wrapper types, when its erased form is a tagged union. Returns
`Nothing` otherwise, and also when `printType` is itself an erased wrapper.
-}
describedTagForms : Mono.MonoType -> Layouts -> Maybe (List ( Name.Name, Mono.TagForm ))
describedTagForms printType layouts =
    case printType of
        Mono.MCustom _ _ _ ->
            if isErasedWrapper printType layouts then
                Nothing

            else
                Mono.layoutMapGet (eraseType printType layouts) (tablesOf layouts).tagged

        _ ->
            Nothing


{-| Returns how `printType`, a registered type that can mention erased wrapper
types, is represented when its erased form is nullable. The lookup needs the
erased form, since `nullable` holds `Maybe String` and not `Maybe (Box String)`.

Returns `Nothing` for any other type, and when `printType` is itself an erased wrapper. Its field's type
carries the representation, so `type W = W (Maybe String)` is described as a
wrapper although its erased form is nullable.

-}
describedNullable : Mono.MonoType -> Layouts -> Maybe Mono.NullableInfo
describedNullable printType layouts =
    case printType of
        Mono.MCustom _ _ _ ->
            if isErasedWrapper printType layouts then
                Nothing

            else
                Mono.layoutMapGet (eraseType printType layouts) (tablesOf layouts).nullable

        _ ->
            Nothing


{-| Returns whether `t` is a wrapper type that was erased
(`Compiler.MonoOpt.EraseWrappers`).
-}
isErasedWrapper : Mono.MonoType -> Layouts -> Bool
isErasedWrapper t (Layouts l _) =
    Mono.layoutMapMember t l.erasedKeys


{-| Returns `t` with every erased wrapper type in it replaced by the type of its field.
-}
eraseType : Mono.MonoType -> Layouts -> Mono.MonoType
eraseType t (Layouts l _) =
    EraseWrappers.eraseType l.erasable t


tablesOf : Layouts -> Tables
tablesOf (Layouts l _) =
    l
