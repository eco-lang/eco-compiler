module Compiler.Pipeline.KeptOutput exposing
    ( Entry, Hashes, withInputs, encode, decode
    , Program, settingsHash, inputsHash
    , refusal, refusalOf
    )

{-| A build after which nothing has changed can write the output of the last
good build and stop. For that the output is kept in the store of the MLIR
fragment cache (`Compiler.GenerateMlir.Store`), as one entry for each entry
point, together with hashes that say which program and which settings it belongs
to. This module has the form of that entry, its keys, and the condition under
which a build may use it. `Builder.Generate` reads and writes the entry.

A build can end early at two places.

  - _Check 1_ comes before the typed graphs are loaded. The hash of all inputs
    (`inputsHash`) is that of the kept output.
  - _Check 2_ comes after the solver's work loop. The inputs are others, but the
    program is the same: the state file that the build read is the one of the kept
    output, no section of it changed, and so did nothing beside it that the later
    steps read (`Compiler.Monomorphize.Solver.SpecState.Output.program`).

**The entry is one file, written once, last, and only by a build that succeeded.**
So the hashes and the output in it always belong together, and a build that fails
or is killed leaves the entry of the build before. The state file is written in the
middle of a build, before most of the checks. That is why the entry names the state
file it was made with: after a build that failed, the state file is another one,
and check 2 does not hold.


# The entry

@docs Entry, Hashes, withInputs, encode, decode


# The keys

@docs Program, settingsHash, inputsHash


# When a build may end early

@docs refusal, refusalOf

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Slices as Slices
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Dict exposing (Dict)



-- ====== THE ENTRY ======


{-| The output of a build and what it was made from.

`inputs` is the `inputsHash` of the build and `settings` its `settingsHash`.
`state` is the hash of the state file with which the build ended, whether it wrote
the file or left it as it was, and `program` the hash of what else the steps
after the work loop read (`SpecState.Output.program`). `output` is the file that was
written, an MLIR bundle in bytecode.

-}
type alias Entry =
    { hashes : Hashes
    , output : Bytes
    }


{-| The hashes that say what a kept output belongs to.
-}
type alias Hashes =
    { inputs : String
    , settings : String
    , state : String
    , program : String
    }


{-| Returns the entry for a build with other inputs whose program is the same.
-}
withInputs : String -> Entry -> Entry
withInputs inputs entry =
    let
        hashes : Hashes
        hashes =
            entry.hashes
    in
    { entry | hashes = { hashes | inputs = inputs } }


{-| The version of the entry's layout and of what its hashes cover. It must be raised
when either changes.
-}
formatVersion : Int
formatVersion =
    2


{-| Returns the payload of the entry. Each hash has 32 characters.
-}
encode : Entry -> Bytes
encode entry =
    BE.encode
        (BE.sequence
            [ BE.unsignedInt32 Bytes.LE formatVersion
            , BE.string entry.hashes.inputs
            , BE.string entry.hashes.settings
            , BE.string entry.hashes.state
            , BE.string entry.hashes.program
            , BE.unsignedInt32 Bytes.LE (Bytes.width entry.output)
            , BE.bytes entry.output
            ]
        )


{-| Reads what `encode` writes, and nothing else: not another version, and not bytes
that are too few or too many. An entry without an output is refused too, since no build
has an empty one. That the output is the one that was written is checked by the store, whose
entries carry the hash of their payload (`Compiler.GenerateMlir.Store.decodeEntry`).
-}
decode : Bytes -> Maybe Entry
decode payload =
    let
        headerWidth : Int
        headerWidth =
            4 + 4 * 32 + 4

        rest : ( Int, Int ) -> BD.Decoder Bytes
        rest ( version, width ) =
            if version == formatVersion && width > 0 && headerWidth + width == Bytes.width payload then
                BD.bytes width

            else
                BD.fail

        hashes : BD.Decoder ( Int, Bytes -> Entry )
        hashes =
            BD.map5 (\version inputs settings state program -> ( version, Entry (Hashes inputs settings state program) ))
                (BD.unsignedInt32 Bytes.LE)
                (BD.string 32)
                (BD.string 32)
                (BD.string 32)
                (BD.string 32)
    in
    BD.decode
        (BD.map2 Tuple.pair hashes (BD.unsignedInt32 Bytes.LE)
            |> BD.andThen (\( ( version, entry ), width ) -> BD.map entry (rest ( version, width )))
        )
        payload



-- ====== THE KEYS ======


{-| What a build is of, beside its modules: the settings, whether the project may use
`Debug`, the module whose `main` the program starts from, and the names of all the
modules the build was started with, in the order they were given.
-}
type alias Program =
    { config : Config.EcoConfig
    , debugAllowed : Bool
    , entryHome : ModuleName.Canonical
    , roots : List ModuleName.Raw
    }


{-| Returns the hash of everything but the modules and packages that the output, or
whether the build succeeds, depends on.

It covers the stamp of the store (`Slices.stamp`: the compiler and `Config.hash`), the
settings that `Config.hash` leaves out and that can make a build fail
(`mono.limits`), and the fields of `Program`. The settings that both leave out change
neither, or `refusal` does not let a build with them end early. That holds only while
`Config.hash` has a token for a setting in every mode in which a pass reads it: a limit
whose token is written under one switch and that is read under another too would be
left out here as well (`test/scripts/check-config-hash-coverage.py`).

The form of the output is in it by name, since only bytecode is kept.

-}
settingsHash : Program -> String
settingsHash program =
    let
        (ModuleName.Canonical ( author, project ) entry) =
            program.entryHome

        limits : Config.SpecLimits
        limits =
            program.config.mono.limits
    in
    hashLines
        ([ "kept output"
         , "form bytecode"
         , "stamp " ++ Slices.stamp program.config
         , "limits " ++ String.fromInt limits.specTypeNodes ++ " " ++ String.fromInt limits.specBreadth
         , "debug "
            ++ (if program.debugAllowed then
                    "allowed"

                else
                    "refused"
               )
         , "entry " ++ author ++ "/" ++ project ++ " " ++ entry
         ]
            ++ List.map (\name -> "root " ++ name) program.roots
        )


{-| Returns the hash of all inputs of a build: its `settingsHash`, the hashes of the
packages' typed artefacts, and that of the typed artefact of each module of the
project, by the module's name.
-}
inputsHash : String -> String -> Dict String String -> String
inputsHash settings packages modules =
    hashLines
        ("inputs"
            :: settings
            :: ("packages " ++ packages)
            :: Dict.foldr (\name hash acc -> (hash ++ " " ++ name) :: acc) [] modules
        )


{-| Returns the hash of some lines, none of which has a line break in it.
-}
hashLines : List String -> String
hashLines lines =
    Slices.hashBytes (BE.encode (BE.string (String.join "\n" lines)))



-- ====== WHEN A BUILD MAY END EARLY ======


{-| Returns why a build with these settings neither ends early nor keeps its output,
in one word for the `--stats` line, or `Nothing` when it may.

It may only when both caches are on in the ordinary way, no order is shuffled, every
setting of `test` is at its default but those that change nothing that a build writes
(`SpecState.withoutForced`; `stubCheck` is one of them, and has to check), and no report, census, dump or validator is on.
Those settings are not in the stamp, or not meant to change the output, so a build that
is made to check or to report something would otherwise be given the kept output and
check nothing (BUILD\_003).

-}
refusal : Config.EcoConfig -> Maybe String
refusal config =
    if not config.incremental then
        Just "incremental-off"

    else if not config.endEarly then
        Just "end-early-off"

    else
        refusalOf config


{-| Returns the reason of those in `refusal` that any build has to do all of its work for,
also when ending early is turned off by itself.
-}
refusalOf : Config.EcoConfig -> Maybe String
refusalOf config =
    if config.test.shuffle /= 0 || config.test.shuffleSolver then
        Just "shuffle"

    else if config.test.stubCheck || SpecState.withoutForced config.test /= Config.default.test then
        Just "test-setting"

    else if reports config then
        Just "report"

    else if SpecState.modeFor config /= Config.CacheOn then
        Just "state-file-mode"

    else if Slices.unitCacheMode config /= Config.CacheOn then
        Just "unit-cache-mode"

    else
        Nothing


{-| Tells whether a report, census, dump or validator is on. The borrow settings count
as one, since none of them is in `Config.hash`.
-}
reports : Config.EcoConfig -> Bool
reports config =
    List.any identity
        [ config.inline.report
        , config.cafMemo.census
        , config.mono.diffDump
        , config.mono.validate
        , config.mono.stagingReport
        , config.mono.lss.report
        , config.mono.lss.qCensus
        , config.mono.lss.arrowCensus
        , config.mono.lss.stamp.census
        , config.borrow /= Config.default.borrow
        , config.list.report
        , config.hashedCensus
        , config.constThunksReport
        , config.cse.report
        , config.gc.report
        , config.repr.census /= Nothing
        , config.repr.validate
        , config.names.monoKeys
        , not (String.isEmpty config.names.monoKeysDump)
        , not (String.isEmpty config.names.dump)
        , not (String.isEmpty config.names.unitsDump)
        , not (String.isEmpty config.names.slicesDump)
        ]
