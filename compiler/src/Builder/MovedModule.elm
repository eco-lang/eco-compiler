module Builder.MovedModule exposing (Note, encode, decode, compiledAgain, countedAs)

{-| When an edit only moves the definitions of a module, its typed artifact changes and
the program does not (`Compiler.IR.Typed.Placeless`). A build that ends early when nothing
has changed (`Compiler.Pipeline.KeptOutput`) must be told that such a module has not
changed, and compares hashes of artifacts.

So when a module whose source changed is compiled, the new artifact is compared with the
old one. If only positions differ, a _note_ is written beside the `.ecot` file: the artifact
with this hash counts as the one with that hash. A chain of such edits leads back to the
first artifact of the chain.

A note belongs to the artifact whose hash it has. One that is left from an earlier artifact,
or cannot be read, says nothing, and the artifact then counts as itself.

@docs Note, encode, decode, compiledAgain, countedAs

-}

import Builder.Stuff as Stuff
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Typed.Placeless as Placeless
import Eco.Hash
import System.IO exposing (FilePath)
import Task exposing (Task)
import Utils.Main as Utils


{-| The artifact with the hash `artefact` counts as the one with the hash `countsAs`.
-}
type alias Note =
    { artefact : String
    , countsAs : String
    }


{-| What a note's file starts with: the name of the format, its version, and the hash of
the compiler, which decides what an artifact is.
-}
header : String -> String
header compiler =
    "eco-moved 1 " ++ compiler ++ "\n"


{-| Returns the bytes of a note that the compiler with the hash `compiler` writes. They end
with a hash of all that is before it.
-}
encode : String -> Note -> Bytes
encode compiler note =
    let
        text : String
        text =
            header compiler ++ note.artefact ++ note.countsAs
    in
    BE.encode (BE.string (text ++ hashText text))


{-| Reads what `encode` writes for the same compiler, and nothing else.
-}
decode : String -> Bytes -> Maybe Note
decode compiler bytes =
    let
        take : Int -> Int -> String -> String
        take from n =
            String.slice from (from + n)

        start : Int
        start =
            String.length (header compiler)
    in
    BD.decode (BD.string (Bytes.width bytes)) bytes
        |> Maybe.andThen
            (\text ->
                if
                    (String.length text == start + 96)
                        && (String.left start text == header compiler)
                        && (String.right 32 text == hashText (String.dropRight 32 text))
                then
                    Just { artefact = take start 32 text, countsAs = take (start + 32) 32 text }

                else
                    Nothing
            )


hashText : String -> String
hashText text =
    Eco.Hash.bytes128 (BE.encode (BE.string text))


{-| Notes that a module has only moved, if so: `old` has the bytes of its `.ecot` file
before it was compiled again, and `new` those of the file now. Without a hash of the
compiler nothing is noted, and a note that cannot be written is left out.
-}
compiledAgain : FilePath -> Maybe String -> ModuleName.Raw -> Bytes -> Bytes -> Task Never ()
compiledAgain root maybeBuildDir name old new =
    let
        ( oldHash, newHash ) =
            ( Eco.Hash.bytes128 old, Eco.Hash.bytes128 new )
    in
    if oldHash == newHash || Eco.Hash.executableHash == "" || not (Placeless.sameButPlaces old new) then
        Task.succeed ()

    else
        countedAs root maybeBuildDir name oldHash
            |> Task.andThen
                (\first ->
                    Utils.writeBytesAtomicUnsynced (Stuff.movedWithBuildDir root maybeBuildDir name)
                        (encode Eco.Hash.executableHash { artefact = newHash, countsAs = first })
                        |> Task.map (\_ -> ())
                        |> Task.onError (\_ -> Task.succeed ())
                )


{-| Returns the hash that the artifact of module `name` with the hash `artefact` counts
as: the one its note has, or its own.
-}
countedAs : FilePath -> Maybe String -> ModuleName.Raw -> String -> Task Never String
countedAs root maybeBuildDir name artefact =
    Utils.readBytesIfPossible (Stuff.movedWithBuildDir root maybeBuildDir name)
        |> Task.map
            (\maybeBytes ->
                case Maybe.andThen (decode Eco.Hash.executableHash) maybeBytes of
                    Just note ->
                        if note.artefact == artefact then
                            note.countsAs

                        else
                            artefact

                    Nothing ->
                        artefact
            )
