module Compiler.Monomorphize.Solver.StoredNames exposing
    ( Names, Name, Fate(..), Token
    , encodeNames, parseNames
    , Basis, encodeBasis, basisD, importsHash
    )

{-| The steps after the solver's work loop settle the types of the specializations
(_specs_), merge those that have become the same, drop what nothing reaches and give the
rest their names. This module holds what a section of the state file
(`Compiler.Monomorphize.Solver.SpecState`) keeps of the results, for the next build to
decide the same with less work.

The records of a section do not depend on any other section. What is here does: whether
a spec is merged or reached depends on all specs, and a name depends on definitions of
other modules. So the names of a section are stored apart from its records, and each stored value
is used only under a condition of its own (`SpecState.known`).

A name rests on these things:

  - the spec's own record, which has its settled type when no arrow in it has a set variable
    (`Name.hash`);
  - the declared type of the spec's own global, which the record covers
    (`Compiler.Monomorphize.Solver.ReadSet`);
  - for each lambda-set member in the type, and each member in the key of one, the declared
    type of the global it stands for, or the place and the free locals of the lambda it
    comes from and the declared type of the definition that holds the lambda. The hash of that
    definition covers these (`Basis.definitions`).

The module that a spec's code belongs to rests on the imports of all modules as well
(`Basis.imports`).


# The names of a section

@docs Names, Name, Fate, Token
@docs encodeNames, parseNames


# What they rest on

@docs Basis, encodeBasis, basisD, importsHash

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Core.StableHash as SH
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row)
import Compiler.Monomorphize.Solver.SpecDecode as Decode
import Data.Map as DMap
import Fast as BD
import Set
import Utils.Bytes.Encode as UE



-- ====== A SECTION ======


{-| What is stored for a section beside its records. `specs` has an entry for each spec of
the section, in its order, and `members` one for each of its rows that can be a lambda-set
member with a key (`SpecCodec.isMember`).

`customs` are the custom types that the section adds to the table of constructor shapes, as
rows. `rows` and `strings` have what these need and the section does not have, and are
numbered on from its own.

-}
type alias Names =
    { strings : List String
    , rows : List Row
    , customs : List Int
    , specs : List Name
    , members : List (Maybe Token)
    }


{-| What became of a spec.

`effects` is whether its node refers to a kernel function of `Debug`. `hash` is the hash of
its name (`StableNames.hashSpecKey`). It is not there for a spec whose type had a set variable
after the work loop, since the settle passes read other specs to fill that in, nor for one that
was merged into another.
`unit` is the module that the code of a kept spec belongs to where that is not the module
of its global, as the index of a string.
`home` is what a user can choose in the type of the spec (`Compiler.Monomorphize.LambdaFacts.homeType`), and is there only when `hash` is. It rests on nothing
that the hash does not rest on: the definition of the spec, its type, and the keys of the members in that.

-}
type alias Name =
    { fate : Fate
    , effects : Bool
    , hash : Maybe Int
    , unit : Maybe Int
    , home : Maybe Mono.HomeType
    }


{-| Whether a spec is in the graph in the end, was merged into another one, or is reached
by nothing once the others are merged.
-}
type Fate
    = Kept
    | Merged
    | Dropped


{-| The hash in the token of a lambda-set member, and for a lambda the module that a spec
made for it alone belongs to (`Mono.LambdaFacts.unitModules`), as the index of a string.
-}
type alias Token =
    { hash : Int
    , unit : Maybe Int
    }


{-| Writes a hash of `StableHash.finish`, which is below 2^52, so a float holds it exactly.
-}
hashE : Int -> BE.Encoder
hashE h =
    BE.float64 Bytes.LE (toFloat h)


{-| A decoder for a hash written by `hashE`.
-}
hashD : BD.Decoder Int
hashD b off =
    let
        ( o, h ) =
            BD.float64 Bytes.LE b off
    in
    ( o, floor h )


{-| Writes a home type: 0 for `Unfixed`, or one more than the number of parts and then the parts. The first number of a part has its two
marks in its low bits and then the number of its type variables, which are numbered by the parts they are in (`LambdaFacts.renumbered`).
-}
homeE : Mono.HomeType -> BE.Encoder
homeE home =
    let
        bit : Bool -> Int -> Int
        bit set n =
            if set then
                n

            else
                0
    in
    case home of
        Mono.Unfixed ->
            UE.uintV 0

        Mono.Parts parts ->
            BE.sequence
                (UE.uintV (1 + List.length parts)
                    :: List.concatMap
                        (\part -> UE.uintV (bit part.arrow 1 + bit part.declaredArrow 2 + 4 * List.length part.vars) :: List.map UE.uintV part.vars)
                        (LambdaFacts.renumbered parts)
                )


{-| A decoder for a home type written by `homeE`.
-}
homeD : BD.Decoder Mono.HomeType
homeD b off =
    let
        ( o, n ) =
            Decode.tok b off

        numbers : Int -> Int -> List Int -> ( Int, List Int )
        numbers left at acc =
            if left <= 0 || at < 0 then
                ( at, acc )

            else
                let
                    ( next, v ) =
                        Decode.tok b at
                in
                numbers (left - 1) next (v :: acc)

        parts : Int -> Int -> List Mono.TypePart -> ( Int, List Mono.TypePart )
        parts left at acc =
            if left <= 0 || at < 0 then
                ( at, List.reverse acc )

            else
                let
                    ( o1, first ) =
                        Decode.tok b at

                    ( o2, vars ) =
                        numbers (first // 4) o1 []
                in
                parts (left - 1) o2 ({ arrow = modBy 2 first == 1, declaredArrow = modBy 2 (first // 2) == 1, vars = Set.fromList vars } :: acc)
    in
    if n == 0 then
        ( o, Mono.Unfixed )

    else
        Tuple.mapSecond Mono.Parts (parts (n - 1) o [])


{-| Returns the bytes of the names of a section.
-}
encodeNames : Names -> Bytes
encodeNames names =
    let
        flag : Bool -> Int -> Int
        flag set n =
            if set then
                n

            else
                0

        maybeE : (a -> BE.Encoder) -> Maybe a -> List BE.Encoder -> List BE.Encoder
        maybeE e value rest =
            case value of
                Just x ->
                    e x :: rest

                Nothing ->
                    rest

        fateTag : Fate -> Int
        fateTag fate =
            case fate of
                Kept ->
                    0

                Merged ->
                    1

                Dropped ->
                    2

        nameE : Name -> BE.Encoder
        nameE name =
            BE.sequence
                (UE.uintV (fateTag name.fate + flag name.effects 4 + flag (name.hash /= Nothing) 8 + flag (name.unit /= Nothing) 16 + flag (name.home /= Nothing) 32)
                    :: maybeE hashE name.hash (maybeE UE.uintV name.unit (maybeE homeE name.home []))
                )

        tokenE : Maybe Token -> BE.Encoder
        tokenE maybeToken =
            case maybeToken of
                Nothing ->
                    UE.uintV 0

                Just token ->
                    case token.unit of
                        Nothing ->
                            BE.sequence [ UE.uintV 1, hashE token.hash ]

                        Just unit ->
                            BE.sequence [ UE.uintV 2, hashE token.hash, UE.uintV unit ]
    in
    BE.encode
        (BE.sequence
            [ Codec.listE Codec.stringE names.strings
            , Codec.listE Codec.rowEncoder names.rows
            , Codec.listE UE.uintV names.customs
            , Codec.listE nameE names.specs
            , Codec.listE tokenE names.members
            ]
        )


{-| Reads the bytes of `encodeNames`. It returns `Nothing` for bytes that are cut short or
cannot be decoded.
-}
parseNames : Bytes -> Maybe Names
parseNames bytes =
    BD.decode namesD bytes


{-| A decoder for the names of a section, as `encodeNames` writes them.
-}
namesD : BD.Decoder Names
namesD b off =
    let
        ( o1, strings ) =
            Decode.listD Decode.stringD b off

        ( o2, rows ) =
            Decode.listD Decode.rowDecoder b o1

        ( o3, customs ) =
            Decode.toks b o2

        ( o4, specs ) =
            Decode.listD nameD b o3

        ( o5, members ) =
            Decode.listD tokenD b o4
    in
    ( o5, { strings = strings, rows = rows, customs = customs, specs = specs, members = members } )


{-| A decoder for what became of a spec. Its first number has the fate in its two low bits, and then a bit for
`effects`, one that says a hash follows, one that says a unit follows, and one that says a home type does.
-}
nameD : BD.Decoder Name
nameD b off =
    let
        ( o1, flags ) =
            Decode.tok b off

        ( o2, hash ) =
            if modBy 2 (flags // 8) == 1 then
                let
                    ( o, h ) =
                        hashD b o1
                in
                ( o, Just h )

            else
                ( o1, Nothing )

        ( o3, unit ) =
            if modBy 2 (flags // 16) == 1 then
                let
                    ( o, i ) =
                        Decode.tok b o2
                in
                ( o, Just i )

            else
                ( o2, Nothing )

        ( o4, home ) =
            if modBy 2 (flags // 32) == 1 then
                let
                    ( o, h ) =
                        homeD b o3
                in
                ( o, Just h )

            else
                ( o3, Nothing )

        effects : Bool
        effects =
            modBy 2 (flags // 4) == 1
    in
    case modBy 4 flags of
        0 ->
            ( o4, { fate = Kept, effects = effects, hash = hash, unit = unit, home = home } )

        1 ->
            ( o4, { fate = Merged, effects = effects, hash = hash, unit = unit, home = home } )

        2 ->
            ( o4, { fate = Dropped, effects = effects, hash = hash, unit = unit, home = home } )

        _ ->
            ( BD.bad, { fate = Kept, effects = effects, hash = hash, unit = unit, home = home } )


{-| A decoder for the token of a row that can be a member, or `Nothing` where the row has none.
-}
tokenD : BD.Decoder (Maybe Token)
tokenD b off =
    let
        ( o, tag ) =
            Decode.tok b off
    in
    case tag of
        0 ->
            ( o, Nothing )

        1 ->
            let
                ( o1, hash ) =
                    hashD b o
            in
            ( o1, Just { hash = hash, unit = Nothing } )

        2 ->
            let
                ( o1, hash ) =
                    hashD b o

                ( o2, unit ) =
                    Decode.tok b o1
            in
            ( o2, Just { hash = hash, unit = Just unit } )

        _ ->
            ( BD.bad, Nothing )



-- ====== THE BASIS ======


{-| What the names of a whole file rest on beside its records, as it was in the build that
made the file: the hash of all modules' imports, and that of the definition (`ReadSet.staticHash`)
of each global that a member in the file stands for or that has a lambda of one in it, by its
name (`BodyHash.globalName`) and in the order of the names.

A build compares this with its own program. So a stored name is never taken on the word of
another file about what changed.

-}
type alias Basis =
    { imports : ( Int, Int )
    , definitions : List ( String, ( Int, Int ) )
    }


{-| Writes a basis.
-}
encodeBasis : Basis -> BE.Encoder
encodeBasis basis =
    BE.sequence
        [ Codec.wideE basis.imports
        , Codec.listE (\( name, hash ) -> BE.sequence [ Codec.stringE name, Codec.wideE hash ]) basis.definitions
        ]


{-| A decoder for a basis written by `encodeBasis`.
-}
basisD : BD.Decoder Basis
basisD b off =
    let
        ( o1, imports ) =
            Decode.wideD b off

        ( o2, definitions ) =
            Decode.listD definitionD b o1
    in
    ( o2, { imports = imports, definitions = definitions } )


{-| A decoder for a definition of a basis: the name of its global and its hash.
-}
definitionD : BD.Decoder ( String, ( Int, Int ) )
definitionD b off =
    let
        ( o1, name ) =
            Decode.stringD b off

        ( o2, hash ) =
            Decode.wideD b o1
    in
    ( o2, ( name, hash ) )


{-| Returns the hash of which modules each module imports.
-}
importsHash : TypeEnv.GlobalTypeEnv -> ( Int, Int )
importsHash env =
    DMap.foldl
        (\_ moduleEnv acc ->
            List.foldl (\home -> SH.stringW (ModuleName.toComparableCanonical home))
                (acc |> SH.stringW (ModuleName.toComparableCanonical moduleEnv.home) |> SH.wordW (List.length moduleEnv.imports))
                moduleEnv.imports
        )
        SH.initW
        env
        |> SH.finishW
