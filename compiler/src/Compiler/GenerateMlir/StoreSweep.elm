module Compiler.GenerateMlir.StoreSweep exposing
    ( Use, sweep, Report, render
    , Generation, push, encodeManifest, decodeManifest
    , Named, readNamed
    , Item, Rank(..), overLimit
    )

{-| Removes from the MLIR fragment cache (`Compiler.GenerateMlir.Store`) what no
build needs any more.

**Manifests.** For each entry point the store has one manifest, which names the
entries and fragments that its last three different builds used, newest first. A
build that used what the newest one did changes nothing, so rebuilding without an
edit does not push the build before an edit out.

**What goes**, once a build has written its output:

  - in the stamp the build used, every file that no manifest names and that was
    last used longer ago than the grace period;
  - every other stamp that is not among the last three used, after the same
    grace period; and one of those three after thirty days without use. A stamp is
    one compiler and configuration, so a new compiler leaves an old stamp behind;
  - when the store is still larger than its limit, the files used longest ago
    until it is not, first those no manifest names, then those of other stamps
    and of earlier builds. **What this build used stays**, even if that alone is over the
    limit.

**When a file was last used** is not always the file's own time. A build sets the time
of a file when it writes it, and when it takes one that its manifest does not name.
For most of what it takes it leaves the time alone, which saves two file operations for
each unit, because no file goes for its age while a manifest names it. So a named file was
last used at its own time or that of the newest manifest that names it, whichever is
later, and a file of another stamp at its own time or that of the stamp's newest manifest.
What drops out of the last three builds of its entry point can have an old time, and then
goes at once.

**A sweep cannot do harm beyond a slower build.** A file that is gone counts as
missing, and is made again. So a build that runs at the same time needs no lock:
what it has taken it has read whole, and what it has written is younger than the
grace period. When a manifest is lost, so is the protection of the files it named, and
those with an old time go with the next sweep.

**When.** A build that wrote nothing and changed no manifest made nothing old, and
does not sweep; it only sets the time of its manifest, which is when its stamp
was last used.

**How.** Only files with the names that the store gives files are removed, each by
its own path; anything else in the directory is left alone. A directory is
removed when it is empty.

@docs Use, sweep, Report, render


# Manifests

@docs Generation, push, encodeManifest, decodeManifest
@docs Named, readNamed


# The limit

@docs Item, Rank, overLimit

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.GenerateMlir.Store as Store
import Dict exposing (Dict)
import Set exposing (Set)
import System.IO exposing (FilePath)
import Task exposing (Task)
import Time
import Utils.Main as Utils


{-| What a build used of the store: the names of the entries and of the fragments
it found there or wrote, and whether it wrote any.
-}
type alias Use =
    { store : Store.Store
    , entries : List String
    , fragments : List String
    , wrote : Bool
    }


{-| What a sweep did: whether it ran; the files and bytes the store has after it;
the files and bytes no manifest named, those removed for the size limit, and the
stamps removed; and how long it took.
-}
type alias Report =
    { ran : Bool
    , kept : Int
    , keptBytes : Int
    , dead : Int
    , deadBytes : Int
    , limited : Int
    , limitedBytes : Int
    , stamps : Int
    , ms : Int
    }


{-| The counts as `--stats` prints them.
-}
render : Report -> String
render r =
    [ ( "ran"
      , if r.ran then
            1

        else
            0
      )
    , ( "kept", r.kept )
    , ( "keptBytes", r.keptBytes )
    , ( "dead", r.dead )
    , ( "deadBytes", r.deadBytes )
    , ( "limited", r.limited )
    , ( "limitedBytes", r.limitedBytes )
    , ( "stamps", r.stamps )
    , ( "ms", r.ms )
    ]
        |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
        |> String.join " "


{-| How many different builds of an entry point a manifest names, and how many
stamps are kept.
-}
generations : Int
generations =
    3


{-| After how long without use a manifest, or a stamp among the last three, goes.
-}
idleMs : Int
idleMs =
    30 * 24 * 60 * 60 * 1000



-- ====== MANIFESTS ======


{-| What one build used: the names of its entries and of its fragments, each
ascending without repeats.
-}
type alias Generation =
    { entries : List String
    , fragments : List String
    }


{-| Puts what a build used in front of the builds before it. A build that used
the same takes the place of the earlier one.
-}
push : Generation -> List Generation -> List Generation
push new old =
    List.take generations (new :: List.filter (\g -> g /= new) old)


{-| The payload of a manifest. Every name has 32 characters.
-}
encodeManifest : List Generation -> Bytes
encodeManifest gens =
    let
        names : List String -> List BE.Encoder
        names xs =
            BE.unsignedInt32 Bytes.LE (List.length xs) :: List.map BE.string xs
    in
    BE.encode
        (BE.sequence
            (BE.unsignedInt32 Bytes.LE (List.length gens)
                :: List.concatMap (\g -> names g.entries ++ names g.fragments) gens
            )
        )


{-| Reads what `encodeManifest` writes.
-}
decodeManifest : Bytes -> Maybe (List Generation)
decodeManifest payload =
    let
        counted : BD.Decoder a -> BD.Decoder (List a)
        counted item =
            BD.unsignedInt32 Bytes.LE
                |> BD.andThen
                    (\count ->
                        BD.loop ( count, [] )
                            (\( left, acc ) ->
                                if left <= 0 then
                                    BD.succeed (BD.Done (List.reverse acc))

                                else
                                    BD.map (\x -> BD.Loop ( left - 1, x :: acc )) item
                            )
                    )
    in
    BD.decode (counted (BD.map2 Generation (counted (BD.string 32)) (counted (BD.string 32)))) payload


{-| The entries and the fragments that some generation of a manifest names.
-}
type alias Named =
    { entries : Set String
    , fragments : Set String
    }


{-| Reads what the manifest of the entry point `entry` names, which is nothing when
there is no manifest or it is damaged.
-}
readNamed : Store.Store -> String -> Task Never Named
readNamed store entry =
    readManifest store entry
        |> Task.map
            (\gens ->
                { entries = Set.fromList (List.concatMap .entries gens)
                , fragments = Set.fromList (List.concatMap .fragments gens)
                }
            )


{-| Reads the manifest of the entry point `entry`. One that is missing or damaged has no
generations.
-}
readManifest : Store.Store -> String -> Task Never (List Generation)
readManifest store entry =
    Store.readEntry store Store.ManifestEntry entry decodeManifest
        |> Task.map
            (\found ->
                case found of
                    Store.Found gens ->
                        gens

                    _ ->
                        []
            )



-- ====== THE LIMIT ======


{-| A file of the store that the size limit may remove. `modified` is when it was last
used, which can be later than the time of the file.
-}
type alias Item =
    { path : FilePath
    , bytes : Int
    , modified : Int
    , rank : Rank
    }


{-| Who names a file: no manifest, one of another stamp or of an earlier build, or
this build.
-}
type Rank
    = Unnamed
    | Earlier
    | InUse


rankOrder : Rank -> Int
rankOrder rank =
    case rank of
        Unnamed ->
            0

        Earlier ->
            1

        InUse ->
            2


{-| The files to remove so that the rest are at most `limit` bytes together, or
as near to it as removing everything this build does not use gets.
-}
overLimit : Int -> List Item -> List Item
overLimit limit items =
    let
        go : Int -> List Item -> List Item -> List Item
        go over left acc =
            case left of
                item :: rest ->
                    if over <= 0 then
                        acc

                    else
                        go (over - item.bytes) rest (item :: acc)

                [] ->
                    acc

        excess : Int
        excess =
            bytesOf items - limit
    in
    if excess <= 0 then
        []

    else
        items
            |> List.filter (\item -> item.rank /= InUse)
            |> List.sortBy (\item -> ( rankOrder item.rank, item.modified, item.path ))
            |> (\candidates -> go excess candidates [])


bytesOf : List Item -> Int
bytesOf items =
    List.foldl (\item n -> n + item.bytes) 0 items



-- ====== THE SWEEP ======


{-| Records in the manifest of the entry point `entry` what a build used, and
sweeps the store at `root` when the build wrote something or used something else
than the build before. With a limit of 0 it only writes the manifest.
-}
sweep : Config.CacheLimits -> FilePath -> String -> Use -> Task Never Report
sweep limits root entry use =
    let
        new : Generation
        new =
            { entries = Set.toList (Set.fromList use.entries), fragments = Set.toList (Set.fromList use.fragments) }
    in
    Time.now
        |> Task.andThen
            (\start ->
                readManifest use.store entry
                    |> Task.andThen
                        (\old ->
                            let
                                gensNow : List Generation
                                gensNow =
                                    push new old

                                same : Bool
                                same =
                                    gensNow == old
                            in
                            (if same then
                                Store.touchEntry use.store Store.ManifestEntry entry

                             else
                                Store.writeEntry use.store Store.ManifestEntry entry (encodeManifest gensNow)
                                    |> Task.map (\_ -> ())
                            )
                                |> Task.andThen
                                    (\_ ->
                                        if limits.maxKB <= 0 || (same && not use.wrote) then
                                            Task.succeed idle

                                        else
                                            sweepAll limits root entry use.store new
                                    )
                        )
                    |> Task.andThen
                        (\report ->
                            Time.now
                                |> Task.map (\end -> { report | ms = Time.posixToMillis end - Time.posixToMillis start })
                        )
            )


idle : Report
idle =
    { ran = False, kept = 0, keptBytes = 0, dead = 0, deadBytes = 0, limited = 0, limitedBytes = 0, stamps = 0, ms = 0 }


{-| A stamp's directory beside the one in use, and when it was last used.
-}
type alias OldStamp =
    { dir : FilePath
    , used : Int
    }


sweepAll : Config.CacheLimits -> FilePath -> String -> Store.Store -> Generation -> Task Never Report
sweepAll limits root entry store current =
    let
        graceBefore : Int
        graceBefore =
            store.opened - limits.graceMinutes * 60 * 1000

        idleBefore : Int
        idleBefore =
            store.opened - idleMs

        isRetired : Int -> OldStamp -> Bool
        isRetired place stamp =
            stamp.used
                < (if place < generations - 1 then
                    idleBefore

                   else
                    graceBefore
                  )
    in
    Task.map2 Tuple.pair
        (currentItems idleBefore entry store current)
        (oldStamps root store.stamp)
        |> Task.andThen
            (\( items, stamps ) ->
                let
                    ( retired, others ) =
                        stamps
                            |> List.sortBy (\s -> ( negate s.used, s.dir ))
                            |> List.indexedMap (\place s -> ( isRetired place s, s ))
                            |> List.partition Tuple.first
                            |> Tuple.mapBoth (List.map Tuple.second) (List.map Tuple.second)

                    ( dead, live ) =
                        List.partition (\item -> item.rank == Unnamed && item.modified < graceBefore) items
                in
                Task.map2 (\a b -> ( List.concat a, List.concat b ))
                    (Utils.listTraverse (\s -> filesOf s.dir |> Task.andThen (itemsOf (\_ -> { rank = Unnamed, used = s.used }))) retired)
                    (Utils.listTraverse (\s -> filesOf s.dir |> Task.andThen (itemsOf (\_ -> { rank = Earlier, used = s.used }))) others)
                    |> Task.andThen
                        (\( retiredItems, otherItems ) ->
                            let
                                gone : List Item
                                gone =
                                    dead ++ retiredItems

                                rest : List Item
                                rest =
                                    live ++ otherItems

                                limited : List Item
                                limited =
                                    overLimit (limits.maxKB * 1024) rest
                            in
                            removeAll gone
                                |> Task.andThen (\_ -> removeAll limited)
                                |> Task.andThen (\_ -> Utils.listTraverse_ (\s -> removeStampDirectory s.dir) retired)
                                |> Task.map
                                    (\_ ->
                                        { ran = True
                                        , kept = List.length rest - List.length limited
                                        , keptBytes = bytesOf rest - bytesOf limited
                                        , dead = List.length gone
                                        , deadBytes = bytesOf gone
                                        , limited = List.length limited
                                        , limitedBytes = bytesOf limited
                                        , stamps = List.length retired
                                        , ms = 0
                                        }
                                    )
                        )
            )


removeAll : List Item -> Task Never ()
removeAll items =
    Utils.listTraverse_ (\item -> Utils.dirRemoveFileIfPossible item.path) items


{-| The files of the stamp in use, ranked by the manifests of all its entry points.
A manifest that no build used since `idleBefore` names nothing.
-}
currentItems : Int -> String -> Store.Store -> Generation -> Task Never (List Item)
currentItems idleBefore entry store current =
    let
        manifestNames : List String -> List String
        manifestNames names =
            List.filter ((/=) entry) (List.filterMap (stripExtension ".ecum") names)

        pathOfManifest : String -> FilePath
        pathOfManifest name =
            store.dir ++ "/man/" ++ name ++ ".ecum"

        -- The manifest and when it was last used.
        readAt : String -> Task Never ( Int, List Generation )
        readAt name =
            Task.map2 (\info gens -> ( Maybe.withDefault 0 (Maybe.map .modified info), gens ))
                (Utils.dirFileInfo (pathOfManifest name))
                (readManifest store name)

        readOther : String -> Task Never ( Int, List Generation )
        readOther name =
            Utils.dirModifiedBefore idleBefore (pathOfManifest name)
                |> Task.andThen
                    (\old ->
                        if old then
                            Task.succeed ( 0, [] )

                        else
                            readAt name
                    )
    in
    Utils.dirEntriesIfPossible (store.dir ++ "/man")
        |> Task.andThen (\names -> Utils.listTraverse readOther (manifestNames (List.map Tuple.first names)))
        |> Task.andThen
            (\others ->
                readAt entry
                    |> Task.map (\own -> own :: others)
            )
        |> Task.andThen
            (\manifests ->
                let
                    -- Each named file with the time of the newest manifest that names it.
                    named : Dict FilePath Int
                    named =
                        manifests
                            |> List.sortBy Tuple.first
                            |> List.foldl (\( used, gens ) acc -> List.foldl (addPaths used) acc gens) Dict.empty

                    inUse : Dict FilePath Int
                    inUse =
                        addPaths store.opened current Dict.empty

                    addPaths : Int -> Generation -> Dict FilePath Int -> Dict FilePath Int
                    addPaths used g acc =
                        List.foldl (\k -> Dict.insert (Store.pathOf store "key" k ".ecuk") used)
                            (List.foldl (\h -> Dict.insert (Store.pathOf store "frag" h ".mlirbc") used) acc g.fragments)
                            g.entries

                    statusOf : FilePath -> Status
                    statusOf path =
                        if Dict.member path inUse || path == pathOfManifest entry then
                            { rank = InUse, used = store.opened }

                        else
                            case Dict.get path named of
                                Just used ->
                                    { rank = Earlier, used = used }

                                Nothing ->
                                    { rank = Unnamed, used = 0 }
                in
                filesOf store.dir |> Task.andThen (itemsOf statusOf)
            )
        |> Task.map (List.map (keepManifest idleBefore))


{-| Another entry point's manifest is in no manifest, but stays while it is not
idle: it counts as a file of an earlier build.
-}
keepManifest : Int -> Item -> Item
keepManifest idleBefore item =
    if item.rank == Unnamed && String.endsWith ".ecum" item.path && item.modified >= idleBefore then
        { item | rank = Earlier }

    else
        item


{-| What is known of a file without looking at it: who names it, and when what names it
was last used, or 0.
-}
type alias Status =
    { rank : Rank
    , used : Int
    }


itemsOf : (FilePath -> Status) -> List FilePath -> Task Never (List Item)
itemsOf statusOf paths =
    let
        itemOf : FilePath -> Utils.FileInfo -> Item
        itemOf path info =
            let
                status : Status
                status =
                    statusOf path
            in
            { path = path, bytes = info.bytes, modified = max info.modified status.used, rank = status.rank }
    in
    Utils.listTraverse
        (\path -> Utils.dirFileInfo path |> Task.map (Maybe.map (itemOf path)))
        paths
        |> Task.map (List.filterMap identity)


{-| Every other stamp's directory. A stamp was last used when its newest manifest
was, or, without one, when its directory last changed.
-}
oldStamps : FilePath -> String -> Task Never (List OldStamp)
oldStamps root inUse =
    let
        timeOf : FilePath -> Task Never Int
        timeOf path =
            Utils.dirFileInfo path |> Task.map (\info -> Maybe.withDefault 0 (Maybe.map .modified info))

        lastUse : FilePath -> Task Never OldStamp
        lastUse dir =
            Utils.dirEntriesIfPossible (dir ++ "/man")
                |> Task.andThen
                    (\names ->
                        case List.filter (\n -> stripExtension ".ecum" n /= Nothing) (List.map Tuple.first names) of
                            [] ->
                                timeOf dir

                            manifests ->
                                Utils.listTraverse (\n -> timeOf (dir ++ "/man/" ++ n)) manifests
                                    |> Task.map (\times -> Maybe.withDefault 0 (List.maximum times))
                    )
                |> Task.map (OldStamp dir)
    in
    Utils.dirEntriesIfPossible root
        |> Task.andThen
            (\entries ->
                entries
                    |> List.filter (\( name, isDirectory ) -> isDirectory && isHash name && name /= inUse)
                    |> Utils.listTraverse (\( name, _ ) -> lastUse (root ++ "/" ++ name))
            )


{-| The paths of all files the store made in a stamp's directory, temporary ones
that a build left behind included.
-}
filesOf : FilePath -> Task Never (List FilePath)
filesOf dir =
    let
        named : String -> FilePath -> Task Never (List FilePath)
        named extension folder =
            Utils.dirEntriesIfPossible folder
                |> Task.map
                    (List.filterMap
                        (\( name, isDirectory ) ->
                            if not isDirectory && stripExtension extension (withoutTemporary name) /= Nothing then
                                Just (folder ++ "/" ++ name)

                            else
                                Nothing
                        )
                    )

        nested : String -> FilePath -> Task Never (List FilePath)
        nested extension folder =
            subdirectories folder |> Task.andThen (Utils.listTraverse (named extension)) |> Task.map List.concat
    in
    Task.map3 (\a b c -> a ++ b ++ c)
        (nested ".ecuk" (dir ++ "/key"))
        (nested ".mlirbc" (dir ++ "/frag"))
        (named ".ecum" (dir ++ "/man"))


{-| The directories `<xx>` in a stamp's `key` or `frag`.
-}
subdirectories : FilePath -> Task Never (List FilePath)
subdirectories folder =
    Utils.dirEntriesIfPossible folder
        |> Task.map
            (List.filterMap
                (\( name, isDirectory ) ->
                    if isDirectory && String.length name == 2 && String.all Char.isHexDigit name then
                        Just (folder ++ "/" ++ name)

                    else
                        Nothing
                )
            )


{-| Removes the directories of a stamp whose files are gone. One that is not empty
stays, and so does what it is in.
-}
removeStampDirectory : FilePath -> Task Never ()
removeStampDirectory dir =
    let
        folders : List FilePath
        folders =
            [ dir ++ "/key", dir ++ "/frag" ]
    in
    Utils.listTraverse subdirectories folders
        |> Task.andThen
            (\nested ->
                Utils.listTraverse_ (\path -> Utils.dirRemoveEmptyDirectory path |> Task.map (\_ -> ()))
                    (List.concat nested ++ folders ++ [ dir ++ "/man", dir ])
            )



-- ====== NAMES ======


{-| Whether a name is a hash in hex digits, as stamps, keys and fragments are.
-}
isHash : String -> Bool
isHash name =
    String.length name == 32 && String.all Char.isHexDigit name


{-| The hash that a file's name without its extension is.
-}
stripExtension : String -> String -> Maybe String
stripExtension extension name =
    let
        stem : String
        stem =
            String.dropRight (String.length extension) name
    in
    if String.endsWith extension name && isHash stem then
        Just stem

    else
        Nothing


{-| A name without the ending `.tmp-<n>` that a file has while it is written
(`Utils.writeBytesAtomic`).
-}
withoutTemporary : String -> String
withoutTemporary name =
    case String.indexes ".tmp-" name of
        i :: _ ->
            String.left i name

        [] ->
            name
