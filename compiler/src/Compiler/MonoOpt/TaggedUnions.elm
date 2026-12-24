module Compiler.MonoOpt.TaggedUnions exposing
    ( TagChoice, CtorForm(..), choose, censusLabels, taggedForms, renderStats
    )

{-| Chooses which custom types become _tagged unions_, so that some of their
constructors need no heap object.

Each word of a tagged union carries, in bits 43 to 52, the declaration index of
the constructor it was built with. A test for a constructor then reads the word
and not the heap. A constructor with one field can go further: when the words of
that field never use those bits, the value can be the field's own word with the
index added. Such a constructor is called _bare_, and it is what the choice is
for: a type gets tagged only when it has one.

This module makes the choice and rewrites nothing. `taggedForms` gives it in the
form code generation reads, and `censusLabels` in the form the constructor
census (`Compiler.GenerateMlir.CtorCensus`) reports.


# Which types

A type with two or more constructors is tagged unless one of these reasons
holds. The first that does is the one reported.

  - `kernel-owned`: it is one of the types `Compiler.IR.Kernel.Visibility` lists
    as owned by the kernel.
  - `maybe`: it is `Maybe`.
  - `kernel-visible`: kernel code can see into this instantiation of it.
  - `too-many-ctors`: it has more constructors than the bits can number, which is
    1,024.
  - `nullable`: `Compiler.MonoOpt.NullableMaybe` chose it already.
  - `nullable-payload`: it is the field of a nullable type.
  - `meets`: one of the given meets pairs it with a type of another layout. A
    _meet_ is a place where one value is seen at two types
    (`Compiler.Monomorphize.RepresentationMeets`).
  - `no-bare`: none of its constructors can be bare.

Whether a constructor can be bare depends on which types are tagged, because the
words of a tagged union use the bits. So the choice starts with every type that
the other reasons allow, drops those without a bare constructor, and repeats
with the smaller set until none is dropped. A dropped type is not tried again,
even if a later drop would have let one of its constructors be bare.

@docs TagChoice, CtorForm, choose, censusLabels, taggedForms, renderStats

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Dict


{-| How one constructor of a tagged union is represented.

`Nullary` is a constructor without fields. Its value is a constant word that
holds the index.

`Bare` is a constructor with one field whose value is the field's word with the
index added, with no object of its own.

`Boxed` is a constructor stored in a heap object, with the index added to the
word that points to it. It carries the reason it is not `Bare`:

  - `alloc-fields`: it has several fields.
  - `alloc-unboxed`: its field is an `Int`, `Float` or `Char`, stored raw.
  - `alloc-var`: the type of its field is a type variable.
  - `alloc-nested`: its field is a tagged union itself.
  - `alloc-constant-type`: its field is of a custom type that has a constructor
    without fields, is nullable, is kernel-owned, or is not in the table of
    constructors.

-}
type CtorForm
    = Nullary
    | Bare
    | Boxed String


{-| The decision for each type with two or more constructors: the forms of its
constructors when it is tagged, or else the reason it is not, as the module
docstring lists them.
-}
type alias TagChoice =
    Mono.LayoutMap (Result String (List ( String, CtorForm )))


{-| Chooses the tagged unions among the types in `ctorShapes`, by the rules in
the module docstring.

The table must be the one left after erasure, and `nullable` the nullable types
chosen from it. Any of the `meets` that pairs two types of different layout
excludes both, so meets that do no harm have to be left out by the caller.

-}
choose :
    KernelVisible.KvSet
    -> List RepresentationMeets.Meet
    -> Mono.LayoutMap Mono.NullableInfo
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> TagChoice
choose kv meets nullable ctorShapes =
    let
        nullablePayloads : Mono.LayoutSet
        nullablePayloads =
            Mono.layoutMapFoldl
                (\key _ acc ->
                    case Mono.layoutMapGet key ctorShapes of
                        Just shapes ->
                            List.foldl
                                (\s a ->
                                    case s.fieldTypes of
                                        [ f ] ->
                                            Mono.layoutSetInsert f a

                                        _ ->
                                            a
                                )
                                acc
                                shapes

                        Nothing ->
                            acc
                )
                Mono.layoutSetEmpty
                nullable

        meetsOther : Mono.LayoutSet
        meetsOther =
            List.foldl
                (\m acc ->
                    if Mono.eqKeyLayout m.a m.b then
                        acc

                    else
                        acc |> Mono.layoutSetInsert m.a |> Mono.layoutSetInsert m.b
                )
                Mono.layoutSetEmpty
                meets

        exclusion : Mono.MonoType -> List Mono.CtorShape -> Maybe String
        exclusion key shapes =
            case key of
                Mono.MCustom home name _ ->
                    if Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name then
                        Just "kernel-owned"

                    else if NullableMaybe.isMaybeType key then
                        Just "maybe"

                    else if KernelVisible.isVisibleInstance kv key then
                        Just "kernel-visible"

                    else if List.length shapes > Mono.nullWordMaxIndex + 1 then
                        Just "too-many-ctors"

                    else if Mono.layoutMapMember key nullable then
                        Just "nullable"

                    else if Mono.layoutSetMember key nullablePayloads then
                        Just "nullable-payload"

                    else if Mono.layoutSetMember key meetsOther then
                        Just "meets"

                    else
                        Nothing

                _ ->
                    Just "not-custom"

        multi : List ( Mono.MonoType, List Mono.CtorShape )
        multi =
            Mono.layoutMapFoldl
                (\key shapes acc ->
                    if List.length shapes >= 2 then
                        ( key, shapes ) :: acc

                    else
                        acc
                )
                []
                ctorShapes

        ( excluded, candidates0 ) =
            List.foldr
                (\( key, shapes ) ( exc, cands ) ->
                    case exclusion key shapes of
                        Just reason ->
                            ( ( key, reason ) :: exc, cands )

                        Nothing ->
                            ( exc, ( key, shapes ) :: cands )
                )
                ( [], [] )
                multi

        fieldForm : Mono.LayoutSet -> Mono.MonoType -> CtorForm
        fieldForm tagged f =
            case f of
                Mono.MInt ->
                    Boxed "alloc-unboxed"

                Mono.MFloat ->
                    Boxed "alloc-unboxed"

                Mono.MChar ->
                    Boxed "alloc-unboxed"

                Mono.MVar _ _ ->
                    Boxed "alloc-var"

                Mono.MCustom home name _ ->
                    if Mono.layoutSetMember f tagged then
                        Boxed "alloc-nested"

                    else if
                        Mono.layoutMapMember f nullable
                            || Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name
                            || (Mono.layoutMapGet f ctorShapes
                                    |> Maybe.map (List.any (\s -> List.isEmpty s.fieldTypes))
                                    |> Maybe.withDefault True
                               )
                    then
                        Boxed "alloc-constant-type"

                    else
                        Bare

                _ ->
                    Bare

        formsOf : Mono.LayoutSet -> List Mono.CtorShape -> List ( String, CtorForm )
        formsOf tagged shapes =
            List.map
                (\s ->
                    ( s.name
                    , case s.fieldTypes of
                        [] ->
                            Nullary

                        [ f ] ->
                            fieldForm tagged f

                        _ ->
                            Boxed "alloc-fields"
                    )
                )
                shapes

        fixpoint : List ( Mono.MonoType, List Mono.CtorShape ) -> List ( Mono.MonoType, List ( String, CtorForm ) )
        fixpoint cands =
            let
                candSet =
                    Mono.layoutSetFromList (List.map Tuple.first cands)

                withForms =
                    List.map (\( key, shapes ) -> ( key, shapes, formsOf candSet shapes )) cands

                kept =
                    List.filter (\( _, _, forms ) -> List.any (\( _, form ) -> form == Bare) forms) withForms
            in
            if List.length kept == List.length cands then
                List.map (\( key, _, forms ) -> ( key, forms )) withForms

            else
                fixpoint (List.map (\( key, shapes, _ ) -> ( key, shapes )) kept)

        chosen : List ( Mono.MonoType, List ( String, CtorForm ) )
        chosen =
            fixpoint candidates0

        taggedSet =
            Mono.layoutSetFromList (List.map Tuple.first chosen)

        noBare : List ( Mono.MonoType, String )
        noBare =
            List.filterMap
                (\( key, _ ) ->
                    if Mono.layoutSetMember key taggedSet then
                        Nothing

                    else
                        Just ( key, "no-bare" )
                )
                candidates0
    in
    List.foldl (\( key, forms ) acc -> Mono.layoutMapInsert key (Ok forms) acc)
        (List.foldl (\( key, reason ) acc -> Mono.layoutMapInsert key (Err reason) acc) Mono.layoutMapEmpty (excluded ++ noBare))
        chosen


{-| Returns a label for each constructor of the types in a choice. For a tagged
union it is `nullary`, `bare` or the reason `Boxed` carries. For any other type
it is `excluded-` followed by the reason the type is not tagged.
-}
censusLabels : Mono.LayoutMap (List Mono.CtorShape) -> TagChoice -> Mono.LayoutMap (List ( String, String ))
censusLabels ctorShapes choice =
    Mono.layoutMapFoldl
        (\key decision acc ->
            let
                labels =
                    case decision of
                        Ok forms ->
                            List.map
                                (\( ctor, form ) ->
                                    ( ctor
                                    , case form of
                                        Nullary ->
                                            "nullary"

                                        Bare ->
                                            "bare"

                                        Boxed reason ->
                                            reason
                                    )
                                )
                                forms

                        Err reason ->
                            Mono.layoutMapGet key ctorShapes
                                |> Maybe.withDefault []
                                |> List.map (\s -> ( s.name, "excluded-" ++ reason ))
            in
            Mono.layoutMapInsert key labels acc
        )
        Mono.layoutMapEmpty
        choice


{-| Returns the tagged unions of a choice with the forms of their constructors, as
`Mono.ReprInfo` holds them for code generation. The reasons are dropped.
-}
taggedForms : TagChoice -> Mono.LayoutMap (List ( String, Mono.TagForm ))
taggedForms choice =
    Mono.layoutMapFoldl
        (\key decision acc ->
            case decision of
                Ok forms ->
                    Mono.layoutMapInsert key
                        (List.map
                            (\( ctor, form ) ->
                                ( ctor
                                , case form of
                                    Nullary ->
                                        Mono.TagNullary

                                    Bare ->
                                        Mono.TagBare

                                    Boxed _ ->
                                        Mono.TagBoxed
                                )
                            )
                            forms
                        )
                        acc

                Err _ ->
                    acc
        )
        Mono.layoutMapEmpty
        choice


{-| Returns a one-line summary of a choice: how many types are tagged, how many
bare constructors they have, and how many types each reason excluded.
-}
renderStats : TagChoice -> String
renderStats choice =
    let
        ( tagged, bare, reasons ) =
            Mono.layoutMapFoldl
                (\_ decision ( t, b, rs ) ->
                    case decision of
                        Ok forms ->
                            ( t + 1, b + List.length (List.filter (\( _, f ) -> f == Bare) forms), rs )

                        Err reason ->
                            ( t, b, Dict.update reason (\n -> Just (Maybe.withDefault 0 n + 1)) rs )
                )
                ( 0, 0, Dict.empty )
                choice
    in
    "tagged-unions: "
        ++ String.fromInt tagged
        ++ " types, "
        ++ String.fromInt bare
        ++ " bare constructors; excluded "
        ++ String.join ", " (List.map (\( r, n ) -> r ++ " " ++ String.fromInt n) (Dict.toList reasons))
