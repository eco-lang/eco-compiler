module Compiler.GenerateMlir.CtorCensus exposing
    ( Table, empty, build, isOn
    , idForShape, idForBytesFusionJust
    , render
    , levelOf, payloadClass
    )

{-| The constructor census: a count, for each kind of constructor in a program, of
how often a run builds it, which shows what a change to the representation of
constructors could save.

The compiler gives constructors that have fields a _census id_ and attaches it
to the ops that build them. The native runtime counts by id: the values these ops
build on the heap, those they build without a heap object, and those a minor
collection promoted. This module assigns the ids and writes the table that says
what each one stands for; `scripts/ctor-census.py` joins the table with the
counts of a run. Not every op that builds a constructor carries an id: the `Just`
that `Compiler.GenerateMlir.StringSpan` builds does not.

An id stands for a _class_. A class is a constructor, named by its module, type
and name, together with:

  - The type's _level_: 1 for one constructor with at most one field, 2 for one
    constructor with several fields, 3 for several constructors with at most one
    field each, and 4 for the rest.
  - The number of fields of the constructor.
  - The _payload class_, which says something about the only field of a
    constructor (see `payloadClass`). The suffix `+kv` marks a type that kernel
    code can see into (`Compiler.MonoOpt.KernelVisible`).
  - The _tagged label_, which says how `Compiler.MonoOpt.TaggedUnions` would
    represent the constructor, or why it leaves the type alone. It is `-` for a
    type that module makes no decision about, such as one with a single
    constructor.

The type arguments are not part of a class, so instantiations of a type that
agree on all of this share an id.

Ids start at 1. The id 0 stands for no class in the table.

@docs Table, empty, build, isOn
@docs idForShape, idForBytesFusionJust
@docs render
@docs levelOf, payloadClass

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Dict exposing (Dict)
import Set


{-| The census classes of one program.

`byShape` gives the id of a constructor under the key `shapeKey` makes, and that
of the `Just` of bytes decoder fusion under `bytesFusionJustKey`. `rows` lists
the classes that have an id, in order of id, each as the tab-separated columns
`render` prints after it. `on` is whether the census is on.

-}
type alias Table =
    { byShape : Dict String Int
    , rows : List ( Int, String )
    , on : Bool
    }


{-| The table of a program compiled without the census: every lookup gives
`Nothing`.
-}
empty : Table
empty =
    { byShape = Dict.empty, rows = [], on = False }


{-| Returns whether the census is on.
-}
isOn : Table -> Bool
isOn table =
    table.on


{-| The largest census id. The native runtime keeps the id of a heap value in 14
bits of the value's header.
-}
maxId : Int
maxId =
    16383


{-| Returns the level of a custom type with the given constructors, from 1 to 4,
as the module docstring defines it.
-}
levelOf : List Mono.CtorShape -> Int
levelOf shapes =
    case shapes of
        [ one ] ->
            if List.length one.fieldTypes <= 1 then
                1

            else
                2

        _ ->
            if List.all (\s -> List.length s.fieldTypes <= 1) shapes then
                3

            else
                4


{-| Returns the payload class of one constructor of `customType`, whose
constructors are `shapes`. `shapesOf` looks up the constructors of any type.

For a level 1 constructor with a field, the class is `unboxed` when the field is
an `Int`, `Float` or `Char`, and `boxed` otherwise.

For the constructor with a field of `Maybe`, or of another type with exactly one
constructor without fields and one with a single field, the class says whether
the type could be _nullable_, which is to store the field itself in place of an
object holding it. It is `inadm` when the field's type does not allow that,
`spare` when the values of the field's type are taken to clash with the word
tried first for the other constructor, so that another word is needed, and `adm`
otherwise. The answer looks at this field alone, so it can differ from what
`Compiler.MonoOpt.NullableMaybe` chooses for the program.

For any other constructor the class is `-`.

-}
payloadClass : (Mono.MonoType -> Maybe (List Mono.CtorShape)) -> Mono.MonoType -> List Mono.CtorShape -> Mono.CtorShape -> String
payloadClass shapesOf customType shapes shape =
    case ( levelOf shapes, shape.fieldTypes ) of
        ( 1, [ field ] ) ->
            case field of
                Mono.MInt ->
                    "unboxed"

                Mono.MFloat ->
                    "unboxed"

                Mono.MChar ->
                    "unboxed"

                _ ->
                    "boxed"

        ( 3, [ field ] ) ->
            if NullableMaybe.isMaybeType customType then
                NullableMaybe.censusClass shapesOf True field

            else if maybeShaped shapes then
                NullableMaybe.censusClass shapesOf False field

            else
                "-"

        _ ->
            "-"


{-| Returns whether a type has the shape of `Maybe`: two constructors, one without
fields and one with a single field.
-}
maybeShaped : List Mono.CtorShape -> Bool
maybeShaped shapes =
    case List.map (\s -> List.length s.fieldTypes) shapes |> List.sort of
        [ 0, 1 ] ->
            True

        _ ->
            False


{-| Returns the key of a constructor in `Table.byShape`, made from its name and
field types. Lambda sets are not part of the key.
-}
shapeKey : String -> List Mono.MonoType -> String
shapeKey ctorName fieldTypes =
    ctorName ++ "|" ++ String.join "," (List.map Mono.toComparableLayoutType fieldTypes)


{-| Builds the census table of a program, or returns `empty` when the first
argument is `False`.

The other arguments are the kernel-visible types, each as its module and name;
the tagged labels of constructors, by type (`TaggedUnions.censusLabels`); and
the constructors of the program's custom types.

Classes are numbered from 1 in the sorted order of their columns. Constructors
without fields get no class. The table also has a class for the `Just` that
bytes decoder fusion builds, whether or not the program contains one.

When there are more classes than ids, the classes past the last id get 0 and no
row.

-}
build : Bool -> List ( String, String ) -> Mono.LayoutMap (List ( String, String )) -> Mono.LayoutMap (List Mono.CtorShape) -> Table
build on kernelVisible tagCensus ctorShapes =
    if not on then
        empty

    else
        let
            shapesOf t =
                Mono.layoutMapGet t ctorShapes

            kv =
                Set.fromList kernelVisible

            -- Pairs of class key and shape key; the last is the bytes fusion `Just`.
            entries : List ( String, String )
            entries =
                Mono.layoutMapFoldl
                    (\key shapes acc ->
                        case key of
                            Mono.MCustom home typeName _ ->
                                List.filterMap
                                    (\shape ->
                                        if List.isEmpty shape.fieldTypes then
                                            Nothing

                                        else
                                            Just
                                                ( String.join "\t"
                                                    [ String.fromInt (levelOf shapes)
                                                    , ModuleName.toComparableCanonical home
                                                    , typeName
                                                    , shape.name
                                                    , String.fromInt (List.length shape.fieldTypes)
                                                    , payloadClass shapesOf key shapes shape
                                                        ++ (if Set.member ( ModuleName.toComparableCanonical home, typeName ) kv then
                                                                "+kv"

                                                            else
                                                                ""
                                                           )
                                                    , Mono.layoutMapGet key tagCensus
                                                        |> Maybe.andThen (List.filter (\( c, _ ) -> c == shape.name) >> List.head)
                                                        |> Maybe.map Tuple.second
                                                        |> Maybe.withDefault "-"
                                                    ]
                                                , shapeKey shape.name shape.fieldTypes
                                                )
                                    )
                                    shapes
                                    ++ acc

                            _ ->
                                acc
                    )
                    []
                    ctorShapes
                    ++ [ ( bytesFusionJustClass, bytesFusionJustKey ) ]

            classIds : Dict String Int
            classIds =
                entries
                    |> List.map Tuple.first
                    |> List.sort
                    |> List.foldl
                        (\cls acc ->
                            if Dict.member cls acc then
                                acc

                            else
                                let
                                    next =
                                        Dict.size acc + 1
                                in
                                Dict.insert cls
                                    (if next > maxId then
                                        0

                                     else
                                        next
                                    )
                                    acc
                        )
                        Dict.empty

            byShape : Dict String Int
            byShape =
                List.foldl
                    (\( cls, sk ) acc ->
                        if Dict.member sk acc then
                            acc

                        else
                            Dict.insert sk (Dict.get cls classIds |> Maybe.withDefault 0) acc
                    )
                    Dict.empty
                    (List.sortBy Tuple.first entries)
        in
        { byShape = byShape
        , rows =
            Dict.toList classIds
                |> List.filter (\( _, id ) -> id > 0)
                |> List.map (\( cls, id ) -> ( id, cls ))
                |> List.sortBy Tuple.first
        , on = True
        }


{-| The class of a `Just` that bytes decoder fusion builds. Its payload class is
`bf`.
-}
bytesFusionJustClass : String
bytesFusionJustClass =
    String.join "\t" [ "3", ModuleName.toComparableCanonical ModuleName.maybe, "Maybe", "Just", "1", "bf", "-" ]


{-| The key in `Table.byShape` of a `Just` that bytes decoder fusion builds.
-}
bytesFusionJustKey : String
bytesFusionJustKey =
    "Just|<bytes-fusion>"


{-| Returns the census id of the constructor with the given name and field types,
0 when the table does not have it, or `Nothing` when the census is off.

The lookup does not see which type the constructor belongs to. When two types
have constructors with the same name and field types, both get the id of the
class that sorts first.

-}
idForShape : Table -> String -> List Mono.MonoType -> Maybe Int
idForShape table ctorName fieldTypes =
    if table.on then
        Just (Dict.get (shapeKey ctorName fieldTypes) table.byShape |> Maybe.withDefault 0)

    else
        Nothing


{-| Returns the census id of a `Just` that bytes decoder fusion builds, or
`Nothing` when the census is off. Fusion knows the type of the field only as an
MLIR type, so it cannot use `idForShape`.
-}
idForBytesFusionJust : Table -> Maybe Int
idForBytesFusionJust table =
    if table.on then
        Just (Dict.get bytesFusionJustKey table.byShape |> Maybe.withDefault 0)

    else
        Nothing


{-| Writes the table as tab-separated text: a line of column names, then one line
for each class. The columns are `id`, `level`, `home`, `type`, `ctor`, `fields`,
`payload` and `tagged`.
-}
render : Table -> String
render table =
    "id\tlevel\thome\ttype\tctor\tfields\tpayload\ttagged\n"
        ++ String.concat (List.map (\( id, cls ) -> String.fromInt id ++ "\t" ++ cls ++ "\n") table.rows)
