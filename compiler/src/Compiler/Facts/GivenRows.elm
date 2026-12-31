module Compiler.Facts.GivenRows exposing
    ( Rows, orElse
    , Scope(..), Mixed, tableOf, finalTableOf, indexTableOf, rowsOf, isMixed, isOwn, idOf, keptIds, membersTable, wholeOf
    )

{-| The rows that the steps after monomorphization make their tables from, when they are given and not taken from the nodes of the program.

A row is what a step takes from the node of one specialization. A step can take it from the node itself, or it can be
given the row that an earlier build made of the same node (`Compiler.Facts.Rows`). The tables that it makes from the rows
are the same either way.

A build that runs the steps on a part of the program has both (`Mixed`): the nodes of the part, and rows of an earlier build for
specializations outside it. `tableOf` makes the table of a step from the two.

@docs Rows, orElse
@docs Scope, Mixed, tableOf, finalTableOf, indexTableOf, rowsOf, isMixed, isOwn, idOf, keptIds, membersTable, wholeOf

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.MemberArity as MemberArity
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Set exposing (Set)


{-| The rows by SpecId.

  - `verdicts` has for each lambda in a node its member and how it gets its home.
  - `calls` has the calls of a node, and `Nothing` where they are not known.
  - `summaries` and `constructors` are for the inliner and the folding of `case`.
  - `splits` says which definitions are split in two.
  - `signatures` and `instances` are of the nodes before calls are stamped, and `arities` and `callees` of those after.
  - `ctors` has an entry for each node that is a constructor or a value of an enumeration in the final program.
  - `scope` says which specializations the rows are of.

-}
type alias Rows =
    { verdicts : Array (Maybe (List ( Int, LambdaHome.Verdict )))
    , calls : Array (Maybe (List Mono.SpecId))
    , summaries : Array (Maybe InlineSimplify.Summary)
    , constructors : Array (Maybe KnownCtorCase.KnownCtor)
    , splits : Array (Maybe Bool)
    , signatures : Array (Maybe AbiCloning.Signature)
    , instances : Array (Maybe Instances.Facts)
    , arities : Array (Maybe MemberArity.Facts)
    , callees : Array (Maybe CallStaging.Callee)
    , ctors : Array (Maybe ())
    , scope : Scope
    }


{-| Which specializations the rows are of. `Whole`: all of the program, and the nodes of all are loaded too. `Mixed`: those that have no
node in this build, or whose node is not to be used for them.
-}
type Scope
    = Whole
    | Beside Mixed


{-| Rows of an earlier build beside the nodes of a part of the program.

  - A specialization is the build's _own_ when its rows are made from its node: it is in `own`, or it has a number from `from` on, which
    a step of this build has given it. `given` is the number of specializations that the monomorphizer made. One with a number from there on
    that is own and has no node is not in the program any more.
  - Of any other specialization the rows of the earlier build count, also when its node is loaded: it is only there for what a step makes of
    it for others. `read` has those whose rows in the files of the parts were read. The rows that the index has are there for all.
  - `live` has the other specializations that the final program of the earlier build had, and `final` those of them that are in `read`. One that
    is not in `live` has no rows of the steps after the unused specializations were dropped. That says nothing of this build's program, which may
    use it: it is not loaded for these steps.
  - `allRead` says that `read` has every specialization that is not own. When it has not, `incomplete` has the members of lambda sets of which a
    specialization that is neither own nor in `read` says something in its rows: what the whole program says of such a member is not known.
  - `named` has the specializations that the steps after the monomorphizer made in the earlier build, by symbol. They have
    numbers already, so that the rows can name them. A step that makes one of them again gives it that number.

-}
type alias Mixed =
    { own : BitSet
    , given : Int
    , from : Int
    , read : BitSet
    , live : BitSet
    , final : BitSet
    , allRead : Bool
    , incomplete : Set Int
    , named : Dict String Mono.SpecId
    }


{-| Returns the rows of a sort that are given, or else those that `make` makes.
-}
orElse : (() -> a) -> (Rows -> a) -> Maybe Rows -> a
orElse make given maybeRows =
    case maybeRows of
        Just rows ->
            given rows

        Nothing ->
            make ()


{-| Tells whether the rows are beside the nodes of a part of the program.
-}
isMixed : Maybe Rows -> Bool
isMixed maybeRows =
    case Maybe.map .scope maybeRows of
        Just (Beside _) ->
            True

        Just Whole ->
            False

        Nothing ->
            False


{-| Tells whether the rows of a specialization are made from its node in this build. Without rows, and with rows of the whole program, all are.
-}
isOwn : Maybe Rows -> Mono.SpecId -> Bool
isOwn maybeRows specId =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            specId >= mixed.from || BitSet.member specId mixed.own

        Just Whole ->
            True

        Nothing ->
            True


{-| Returns the number that is kept for a specialization with this symbol that a step after the monomorphizer made in the earlier build.
-}
idOf : Maybe Rows -> String -> Maybe Mono.SpecId
idOf maybeRows symbol =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            Dict.get symbol mixed.named

        Just Whole ->
            Nothing

        Nothing ->
            Nothing


{-| Returns all the numbers that are kept for specializations of the earlier build (`idOf`), by symbol.
-}
keptIds : Maybe Rows -> Dict String Mono.SpecId
keptIds maybeRows =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            mixed.named

        Just Whole ->
            Dict.empty

        Nothing ->
            Dict.empty


{-| Returns the table with the name `name` by member of lambda sets that `rows` makes from the rows of all specializations, given the graph. Beside a
part of the program the table has what the whole program says of a member when the rows of every specialization that holds it were read: of the members in
`Mixed.incomplete` it says that they are not loaded.
-}
membersTable : Maybe Rows -> Mono.MonoGraph -> String -> (() -> Dict Int a) -> Reads.MemberTable a
membersTable maybeRows graph name rows =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            if mixed.allRead then
                Reads.membersMade (Reads.tablesOf graph) name rows

            else
                Reads.membersExcept name mixed.incomplete (Reads.membersMade (Reads.tablesOf graph) name rows)

        Just Whole ->
            Reads.membersMade (Reads.loadedOf graph) name rows

        Nothing ->
            Reads.membersMade (Reads.loadedOf graph) name rows


{-| Returns what is loaded of a table that is made from something that every build has of the whole program, given what is loaded of the graph: the tables
of the monomorphizer, or rows of which the index has what the table is made of. Beside a part of the program all of it is loaded.
-}
wholeOf : Maybe Rows -> Mono.MonoGraph -> Reads.Loaded
wholeOf maybeRows graph =
    case Maybe.map .scope maybeRows of
        Just (Beside _) ->
            Reads.tablesOf graph

        Just Whole ->
            Reads.loadedOf graph

        Nothing ->
            Reads.loadedOf graph


{-| Returns the rows of a sort for a step, by SpecId: those that `make` makes of the nodes of the graph, or those that are given. Beside a part of
the program it is the first for the build's own specializations and the second for the others.
-}
rowsOf : (() -> Array (Maybe a)) -> (Rows -> Array (Maybe a)) -> Maybe Rows -> Array (Maybe a)
rowsOf make given maybeRows =
    case maybeRows of
        Nothing ->
            make ()

        Just rows ->
            case rows.scope of
                Whole ->
                    given rows

                Beside mixed ->
                    let
                        made : Array (Maybe a)
                        made =
                            make ()

                        stored : Array (Maybe a)
                        stored =
                            given rows
                    in
                    Array.initialize (max (Array.length made) (Array.length stored))
                        (\specId ->
                            if specId >= mixed.from || BitSet.member specId mixed.own then
                                Array.get specId made |> Maybe.andThen identity

                            else
                                Array.get specId stored |> Maybe.andThen identity
                        )


{-| Returns the table with the name `name` of the rows of a sort (`rowsOf`). `loaded` is what is loaded of the graph. Beside a part of the
program a specialization that is not the build's own is loaded when its rows were read.
-}
tableOf : Reads.Loaded -> String -> (() -> Array (Maybe a)) -> (Rows -> Array (Maybe a)) -> Maybe Rows -> Reads.SpecTable a
tableOf loaded name make given maybeRows =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            Reads.fromMixed loaded { own = mixed.own, given = mixed.given, from = mixed.from, read = mixed.read } name (rowsOf make given maybeRows)

        Just Whole ->
            Reads.fromAll loaded name (rowsOf make given maybeRows)

        Nothing ->
            Reads.fromAll loaded name (make ())


{-| Returns the table of rows of a sort that a step makes after the unused specializations were dropped. Beside a part of the program a specialization
that is not the build's own is loaded when its rows were read and the final program of the earlier build had it. Otherwise as `tableOf`.
-}
finalTableOf : Reads.Loaded -> String -> (() -> Array (Maybe a)) -> (Rows -> Array (Maybe a)) -> Maybe Rows -> Reads.SpecTable a
finalTableOf loaded name make given maybeRows =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            Reads.fromMixed loaded { own = mixed.own, given = mixed.given, from = mixed.from, read = mixed.final } name (rowsOf make given maybeRows)

        _ ->
            tableOf loaded name make given maybeRows


{-| Returns the table of rows of a sort that the index of the earlier build has for the specializations of its final program. They are there for every one of
these that is not the build's own, whichever files were read. Otherwise as `tableOf`.
-}
indexTableOf : Mono.MonoGraph -> String -> (() -> Array (Maybe a)) -> (Rows -> Array (Maybe a)) -> Maybe Rows -> Reads.SpecTable a
indexTableOf graph name make given maybeRows =
    case Maybe.map .scope maybeRows of
        Just (Beside mixed) ->
            Reads.fromMixed (Reads.loadedOf graph) { own = mixed.own, given = mixed.given, from = mixed.from, read = mixed.live } name (rowsOf make given maybeRows)

        Just Whole ->
            Reads.fromAll (Reads.loadedOf graph) name (rowsOf make given maybeRows)

        Nothing ->
            Reads.fromAll (Reads.loadedOf graph) name (make ())
