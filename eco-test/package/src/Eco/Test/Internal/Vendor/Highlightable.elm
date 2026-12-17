-- Vendored from mpizenberg/elm-test-runner 6.0.0 (src/ElmTestRunner/Vendor/Highlightable.elm), BSD-3-Clause,
-- Copyright (c) 2020, Matthieu Pizenberg; see LICENSE_elm-test-runner beside the Eco.Test.Internal modules
-- (and LICENSE_node-test-runner / LICENSE_xml in Vendor/ for the code those name). Renamed from
-- ElmTestRunner.* to Eco.Test.Internal.*; any other change is marked "eco:" (eco-test/package/README.md).

-- Copied from rtfeldman/node-test-runner : elm/src/Test/Reporter/Highlightable.elm
-- https://github.com/rtfeldman/node-test-runner/blob/master/elm/src/Test/Reporter/Highlightable.elm
-- Published under BSD-3-Clause license, see LICENSE_node-test-runner


module Eco.Test.Internal.Vendor.Highlightable exposing (Highlightable, diffLists, map, resolve)

import Eco.Test.Internal.Vendor.Diff as Diff exposing (Change(..))


type Highlightable a
    = Highlighted a
    | Plain a


resolve : { fromHighlighted : a -> b, fromPlain : a -> b } -> Highlightable a -> b
resolve { fromHighlighted, fromPlain } highlightable =
    case highlightable of
        Highlighted val ->
            fromHighlighted val

        Plain val ->
            fromPlain val


diffLists : List a -> List a -> List (Highlightable a)
diffLists expected actual =
    -- TODO make sure this looks reasonable for multiline strings
    Diff.diff expected actual
        |> List.concatMap fromDiff


map : (a -> b) -> Highlightable a -> Highlightable b
map transform highlightable =
    case highlightable of
        Highlighted val ->
            Highlighted (transform val)

        Plain val ->
            Plain (transform val)


fromDiff : Change a -> List (Highlightable a)
fromDiff diff =
    case diff of
        Added _ ->
            []

        Removed char ->
            [ Highlighted char ]

        NoChange char ->
            [ Plain char ]
