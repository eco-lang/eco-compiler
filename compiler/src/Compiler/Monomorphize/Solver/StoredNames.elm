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
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.StableHash as SH
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row)
import Data.Map as DMap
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

-}
type alias Name =
    { fate : Fate
    , effects : Bool
    , hash : Maybe Int
    , unit : Maybe Int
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


hashD : BD.Decoder Int
hashD =
    BD.map floor (BD.float64 Bytes.LE)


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
                (UE.uintV (fateTag name.fate + flag name.effects 4 + flag (name.hash /= Nothing) 8 + flag (name.unit /= Nothing) 16)
                    :: maybeE hashE name.hash (maybeE UE.uintV name.unit [])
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
    let
        when : Bool -> BD.Decoder a -> BD.Decoder (Maybe a)
        when present d =
            if present then
                BD.map Just d

            else
                BD.succeed Nothing

        fateD : Int -> BD.Decoder Fate
        fateD tag =
            case tag of
                0 ->
                    BD.succeed Kept

                1 ->
                    BD.succeed Merged

                2 ->
                    BD.succeed Dropped

                _ ->
                    BD.fail

        bit : Int -> Int -> Bool
        bit n flags =
            modBy 2 (flags // n) == 1

        nameD : BD.Decoder Name
        nameD =
            Codec.tok
                |> BD.andThen
                    (\flags ->
                        BD.map3 (\fate hash unit -> { fate = fate, effects = bit 4 flags, hash = hash, unit = unit })
                            (fateD (modBy 4 flags))
                            (when (bit 8 flags) hashD)
                            (when (bit 16 flags) Codec.tok)
                    )

        tokenD : BD.Decoder (Maybe Token)
        tokenD =
            Codec.tok
                |> BD.andThen
                    (\tag ->
                        case tag of
                            0 ->
                                BD.succeed Nothing

                            1 ->
                                BD.map (\hash -> Just { hash = hash, unit = Nothing }) hashD

                            2 ->
                                BD.map2 (\hash unit -> Just { hash = hash, unit = Just unit }) hashD Codec.tok

                            _ ->
                                BD.fail
                    )
    in
    BD.decode
        (BD.map5 Names
            (Codec.listD Codec.stringD)
            (Codec.listD Codec.rowDecoder)
            (Codec.listD Codec.tok)
            (Codec.listD nameD)
            (Codec.listD tokenD)
        )
        bytes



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
basisD =
    BD.map2 Basis Codec.wideD (Codec.listD (BD.map2 Tuple.pair Codec.stringD Codec.wideD))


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
