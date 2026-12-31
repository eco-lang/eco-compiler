module Compiler.Facts.Types exposing (Customs, Chosen, customsOf, hashesOf, keysOf, typesOfFunction, absent)

{-| Says of each custom type of a program what was chosen for it and what its layout is made from, so that two builds can be compared type by
type. A part is only concerned by a change of what it asks of a type (rule 2 in plans/per-module-work-skipping.md):

  - before the representations are chosen, what the type is erased to, and which form that has;
  - after that, all that code generation reads of it (`Compiler.GenerateMlir.Layouts.entryOf`): its constructors as declared and after erasure, whether it
    is erased itself, and its form. A new constructor changes that, and need not change the other.

A type is named here by the hash of its layout key (`keysOf`), as the tables of the compiler have one entry for all the types with one key
(`Mono.LayoutMap`), and a part may have the type in another form than the table.

@docs Customs, Chosen, customsOf, hashesOf, keysOf, typesOfFunction, absent

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts exposing (Name)
import Compiler.Facts.Rows as Rows
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))


{-| The representations of a program: the constructors of its custom types as declared, which of these types are erased, the
forms of the others, and the constructors after erasure.
-}
type alias Chosen =
    { declared : Mono.LayoutMap (List Mono.CtorShape)
    , erased : Mono.LayoutMap ()
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( String, Mono.TagForm ))
    , shapes : Mono.LayoutMap (List Mono.CtorShape)
    }


{-| The custom types as rows of a table. `early` has for each type the row of what it is erased to and the form of that. `late` has for each type
that code generation can read anything of its form, its constructors after erasure (`shape`) and as they were declared (`declared`), each with name,
tag and the rows of its fields, and whether the type is erased. A table that does not have the type gives `Nothing`.
-}
type alias Customs =
    { early : List { row : Int, erased : Int, form : String }
    , late : List { row : Int, form : String, shape : Maybe (List ( String, Int, List Int )), declared : Maybe (List ( String, Int, List Int )), erased : Bool }
    }


{-| Returns the custom types, and the table with their rows.
-}
customsOf : Codec.Ctx -> Chosen -> Codec.Tables -> ( Customs, Codec.Tables )
customsOf ctx chosen t0 =
    let
        erasable : EraseWrappers.Erasable
        erasable =
            Mono.layoutMapFoldl
                (\tipe shapes acc ->
                    case ( Mono.layoutMapMember tipe chosen.erased, shapes ) of
                        ( True, [ shape ] ) ->
                            List.map (Tuple.pair tipe) shape.fieldTypes ++ acc

                        _ ->
                            acc
                )
                []
                chosen.declared
                |> EraseWrappers.erasableFromList

        formOf : Mono.MonoType -> String
        formOf tipe =
            Maybe.withDefault "" (Maybe.map Rows.nullableText (Mono.layoutMapGet tipe chosen.nullable))
                ++ Maybe.withDefault "" (Maybe.map Rows.taggedText (Mono.layoutMapGet tipe chosen.tagged))

        ( early, t1 ) =
            Mono.layoutMapFoldl
                (\tipe _ ( acc, t ) ->
                    let
                        erased : Mono.MonoType
                        erased =
                            EraseWrappers.eraseType erasable tipe

                        ( row, ta ) =
                            Codec.filingRow ctx tipe t

                        ( to, tb ) =
                            Codec.filingRow ctx erased ta
                    in
                    ( { row = row, erased = to, form = formOf erased } :: acc, tb )
                )
                ( [], t0 )
                chosen.declared

        fields : List Mono.MonoType -> Codec.Tables -> ( List Int, Codec.Tables )
        fields types t =
            List.foldr (\tipe ( acc, ta ) -> Codec.filingRow ctx tipe ta |> Tuple.mapFirst (\row -> row :: acc)) ( [], t ) types

        shapeOf : List Mono.CtorShape -> Codec.Tables -> ( List ( String, Int, List Int ), Codec.Tables )
        shapeOf shapes t =
            List.foldr (\ctor ( done, tc ) -> fields ctor.fieldTypes tc |> Tuple.mapFirst (\rows -> ( ctor.name, ctor.tag, rows ) :: done)) ( [], t ) shapes

        maybeShape : Maybe (List Mono.CtorShape) -> Codec.Tables -> ( Maybe (List ( String, Int, List Int )), Codec.Tables )
        maybeShape maybeShapes t =
            case maybeShapes of
                Just shapes ->
                    shapeOf shapes t |> Tuple.mapFirst Just

                Nothing ->
                    ( Nothing, t )

        lateOf : Mono.MonoType -> ( List { row : Int, form : String, shape : Maybe (List ( String, Int, List Int )), declared : Maybe (List ( String, Int, List Int )), erased : Bool }, Codec.Tables ) -> ( List { row : Int, form : String, shape : Maybe (List ( String, Int, List Int )), declared : Maybe (List ( String, Int, List Int )), erased : Bool }, Codec.Tables )
        lateOf tipe ( acc, t ) =
            let
                ( row, ta ) =
                    Codec.filingRow ctx tipe t

                ( shape, tb ) =
                    maybeShape (Mono.layoutMapGet tipe chosen.shapes) ta

                ( declared, tc ) =
                    maybeShape (Mono.layoutMapGet tipe chosen.declared) tb
            in
            ( { row = row, form = formOf tipe, shape = shape, declared = declared, erased = Mono.layoutMapMember tipe chosen.erased } :: acc, tc )

        -- Code generation reads the constructors of a type from before wrappers were erased too, and whether the type is erased, so a type that only
        -- the table of the declared constructors has is listed as well.
        ( late, t2 ) =
            Mono.layoutMapFoldl
                (\tipe _ acc ->
                    if Mono.layoutMapMember tipe chosen.shapes then
                        acc

                    else
                        lateOf tipe acc
                )
                (Mono.layoutMapFoldl (\tipe _ acc -> lateOf tipe acc) ( [], t1 ) chosen.shapes)
                chosen.declared
    in
    ( { early = early, late = late }, t2 )


{-| Returns the hash of the layout key of the type of each row, given the hashes of the strings and of the rows. Two types have one key when they differ only
in the lambda sets of their function types and in their type variables (`Mono.eqKeyLayout`): a number variable counts as `Int`, and every other
variable as one and the same. A row that is no type has the hash that it has anyway.
-}
keysOf : Array Name -> Array Name -> Array Row -> Array Name
keysOf strings digests rows =
    let
        textAt : Int -> Name
        textAt i =
            Maybe.withDefault ( 0, 0 ) (Array.get i strings)

        hashed : Row -> Name
        hashed =
            Hashes.digestWith textAt (\_ -> ( 0, 0 ))

        int : Name
        int =
            hashed (Row 0 [] [] [])

        boxed : Name
        boxed =
            hashed (Row 6 [ 0, 2, 0 ] [] [])

        step : Row -> Array Name -> Array Name
        step ((Row tag nums _ kids) as row) acc =
            let
                keyAt : Int -> Name
                keyAt i =
                    Maybe.withDefault ( 0, 0 ) (Array.get i acc)

                own : Name
                own =
                    Maybe.withDefault ( 0, 0 ) (Array.get (Array.length acc) digests)
            in
            Array.push
                (if tag == 6 then
                    if List.take 1 (List.drop 1 nums) == [ 1 ] then
                        int

                    else
                        boxed

                 else if tag == 12 then
                    Hashes.digestWith textAt keyAt (Row 12 [] [] (typesOfFunction row))

                 else if tag >= 7 && tag <= 11 then
                    if List.all (\kid -> keyAt kid == Maybe.withDefault ( 0, 0 ) (Array.get kid digests)) kids then
                        own

                    else
                        Hashes.digestWith textAt keyAt row

                 else
                    own
                )
                acc
    in
    Array.foldl step Array.empty rows


{-| Returns the rows of the arguments and of the result of a function type, which come after the rows of the members of its lambda set.
-}
typesOfFunction : Row -> List Int
typesOfFunction (Row _ nums _ kids) =
    case nums of
        [ kind, members ] ->
            if kind == 2 || kind == 3 then
                List.drop members kids

            else
                kids

        _ ->
            kids


{-| What stands in the place of what is said of a type that a part asks for and that no table has. It is told apart from a type that a table has, so that
a part is found when a table comes to have the type.
-}
absent : Name
absent =
    ( 0, 0 )


{-| Returns for each type the hash of its layout key and the hash of what is said of it, given the hashes of the rows and those of their keys
(`keysOf`). The number is that of the row.
-}
hashesOf : Array Name -> Array Name -> Customs -> { early : List ( Int, ( Name, Name ) ), late : List ( Int, ( Name, Name ) ) }
hashesOf digests keys customs =
    let
        digestAt : Int -> Name
        digestAt row =
            Maybe.withDefault ( 0, 0 ) (Array.get row digests)

        keyAt : Int -> Name
        keyAt row =
            Maybe.withDefault ( 0, 0 ) (Array.get row keys)

        ctorHash : ( String, Int, List Int ) -> StableHash.Wide -> StableHash.Wide
        ctorHash ( name, tag, rows ) h =
            List.foldl (\row -> StableHash.pairW (digestAt row)) (h |> StableHash.stringW name |> StableHash.intW tag |> StableHash.intW (List.length rows)) rows

        shapeHash : Maybe (List ( String, Int, List Int )) -> StableHash.Wide -> StableHash.Wide
        shapeHash maybeShape h =
            case maybeShape of
                Just shape ->
                    List.foldl ctorHash (StableHash.intW (List.length shape) h) shape

                Nothing ->
                    StableHash.intW -1 h

        -- Never the value that stands for a type that no table has.
        said : StableHash.Wide -> Name
        said h =
            case StableHash.finishW h of
                ( 0, 0 ) ->
                    ( 0, 1 )

                name ->
                    name
    in
    { early =
        List.map
            (\custom ->
                ( custom.row
                , ( keyAt custom.row
                  , said (StableHash.initW |> StableHash.pairW (digestAt custom.erased) |> StableHash.stringW custom.form)
                  )
                )
            )
            customs.early
    , late =
        List.map
            (\custom ->
                ( custom.row
                , ( keyAt custom.row
                  , said
                        (StableHash.stringW custom.form StableHash.initW
                            |> shapeHash custom.shape
                            |> shapeHash custom.declared
                            |> StableHash.intW
                                (if custom.erased then
                                    1

                                 else
                                    0
                                )
                        )
                  )
                )
            )
            customs.late
    }
