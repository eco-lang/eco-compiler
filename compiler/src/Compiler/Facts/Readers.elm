module Compiler.Facts.Readers exposing (Readers, Reader, Asks, asksOf, withoutPlace, encode, decode)

{-| The file that says which parts of the program ask for what. The index names it, and a build that has found a change reads it to see
which parts the change concerns.

It has nothing that the parts do not have. But there are hundreds of parts, and to read them all takes longer than to redo a few.

@docs Readers, Reader, Asks, asksOf, withoutPlace, encode, decode

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Facts.Parts as Parts exposing (Name)
import Compiler.Monomorphize.Solver.SpecCodec as Codec


{-| The readers.

  - `types` are the custom types before the representations were chosen, each by the hash of its layout key (`Compiler.Facts.Types.keysOf`), with a hash of
    what was chosen for it. A type that a part asks for and that the tables of the build did not have is listed too, with `Compiler.Facts.Types.absent`.
  - `layouts` are the custom types after that, with a hash of what decides their layout, and the absent ones likewise.
  - `members` are the members of lambda sets, by hash, each with what it stands for if it is no lambda, as a position in `origins`.
  - `fits` are the types of local variables with a lambda set of one member that stands for a global: the member, as a position in `members`, and the key of the type
    (`Compiler.Facts.Shapes`).
  - `erased` are the types that are another one once wrappers are erased (`Compiler.Facts.Shapes.Erased`).
  - `parts` are in the order of the index.

-}
type alias Readers =
    { types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , origins : List String
    , members : List ( Int, Int )
    , fits : List ( Int, Name )
    , erased : List ( Name, Maybe Name )
    , parts : List Reader
    }


{-| What a part asks for. `types`, `layouts`, `members` and `fits` are positions in these lists. `early` and `late` are
the specializations of other parts that it asks for, as positions in the names of the index: those that a step before the end of inlining asks for, and
those that a later one does. `lost` counts what it asks for that has no place in any of these lists. A part with any is concerned by every change.
-}
type alias Reader =
    { types : List Int
    , layouts : List Int
    , members : List Int
    , fits : List Int
    , early : List Int
    , late : List Int
    , lost : Int
    }


{-| What a part asks for, in terms that are the same in every build: custom types by the hashes of their layout keys, members of lambda sets by their hashes,
the fits with the hash of the member, and specializations by their names. `lost` counts what had no such form.
-}
type alias Asks =
    { types : List Name
    , layouts : List Name
    , members : List Int
    , fits : List ( Int, Name )
    , early : List Name
    , late : List Name
    , lost : Int
    }


{-| Counts what the parts of a file ask for that no list can say: `lost` are the asks that have no place at all, by which their parts are concerned by every
change, and `absent` the types and layouts that are asked for and that no table of the build has (`Compiler.Facts.Types.absent`).
-}
withoutPlace : Readers -> { lost : Int, absent : Int }
withoutPlace readers =
    { lost = List.sum (List.map .lost readers.parts)
    , absent = List.length (List.filter (\( _, said ) -> said == ( 0, 0 )) (readers.types ++ readers.layouts))
    }


{-| Returns what a part of a file asks for. `names` are the names of the specializations in the order of the index that names the file.
-}
asksOf : Readers -> Array Name -> Reader -> Asks
asksOf readers names reader =
    let
        types : Array Name
        types =
            Array.fromList (List.map Tuple.first readers.types)

        layouts : Array Name
        layouts =
            Array.fromList (List.map Tuple.first readers.layouts)

        members : Array Int
        members =
            Array.fromList (List.map Tuple.first readers.members)

        fits : Array ( Int, Name )
        fits =
            Array.fromList readers.fits

        -- What is at these positions, and how many of them are not in the list.
        at : Array a -> List Int -> ( List a, Int )
        at items positions =
            List.foldr
                (\i ( found, lost ) ->
                    case Array.get i items of
                        Just item ->
                            ( item :: found, lost )

                        Nothing ->
                            ( found, lost + 1 )
                )
                ( [], 0 )
                positions

        ( typesAsked, a ) =
            at types reader.types

        ( layoutsAsked, b ) =
            at layouts reader.layouts

        ( membersAsked, c ) =
            at members reader.members

        ( fitsFound, d ) =
            at fits reader.fits

        ( fitsAsked, e ) =
            List.foldr
                (\( member, key ) ( found, lost ) ->
                    case Array.get member members of
                        Just hash ->
                            ( ( hash, key ) :: found, lost )

                        Nothing ->
                            ( found, lost + 1 )
                )
                ( [], 0 )
                fitsFound

        ( early, f ) =
            at names reader.early

        ( late, g ) =
            at names reader.late
    in
    { types = typesAsked
    , layouts = layoutsAsked
    , members = membersAsked
    , fits = fitsAsked
    , early = early
    , late = late
    , lost = reader.lost + a + b + c + d + e + f + g
    }


{-| Writes the file.
-}
encode : Readers -> Bytes
encode readers =
    let
        pairE : ( Name, Name ) -> BE.Encoder
        pairE ( a, b ) =
            BE.sequence [ Parts.nameE a, Parts.nameE b ]
    in
    BE.encode
        (BE.sequence
            [ Codec.u Parts.formatVersion
            , Codec.listE pairE readers.types
            , Codec.listE pairE readers.layouts
            , Codec.listE Codec.stringE readers.origins
            , Codec.listE (\( member, origin ) -> BE.sequence [ Parts.memberHashE member, Codec.u origin ]) readers.members
            , Codec.listE (\( member, key ) -> BE.sequence [ Codec.u member, Parts.nameE key ]) readers.fits
            , Codec.listE (\( tipe, left ) -> BE.sequence [ Parts.nameE tipe, Parts.nameE (Maybe.withDefault ( 0, 0 ) left) ]) readers.erased
            , Codec.listE (\part -> BE.sequence (List.map (Codec.listE Codec.u) [ part.types, part.layouts, part.members, part.fits, part.early, part.late ] ++ [ Codec.u part.lost ])) readers.parts
            ]
        )


{-| Reads the file, or gives `Nothing` for bytes that are not one of this format.
-}
decode : Bytes -> Maybe Readers
decode =
    let
        pairD : BD.Decoder ( Name, Name )
        pairD =
            BD.map2 Tuple.pair Parts.nameD Parts.nameD

        numbersD : BD.Decoder (List Int)
        numbersD =
            Codec.listD Codec.tok

        leftOf : Name -> Maybe Name
        leftOf left =
            if left == ( 0, 0 ) then
                Nothing

            else
                Just left
    in
    BD.decode
        (Parts.versioned
            (BD.map4 Readers
                (Codec.listD pairD)
                (Codec.listD pairD)
                (Codec.listD Codec.stringD)
                (Codec.listD (BD.map2 Tuple.pair Parts.memberHashD Codec.tok))
                |> BD.andThen
                    (\readers ->
                        BD.map3 readers
                            (Codec.listD (BD.map2 Tuple.pair Codec.tok Parts.nameD))
                            (Codec.listD (BD.map2 (\tipe left -> ( tipe, leftOf left )) Parts.nameD Parts.nameD))
                            (Codec.listD (BD.map3 (\reader late lost -> reader late lost) (BD.map5 Reader numbersD numbersD numbersD numbersD numbersD) numbersD Codec.tok))
                    )
            )
        )
