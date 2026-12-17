-- Vendored from mpizenberg/elm-test-runner 6.0.0 (src/ElmTestRunner/Vendor/FormatColor.elm), BSD-3-Clause,
-- Copyright (c) 2020, Matthieu Pizenberg; see LICENSE_elm-test-runner beside the Eco.Test.Internal modules
-- (and LICENSE_node-test-runner / LICENSE_xml in Vendor/ for the code those name). Renamed from
-- ElmTestRunner.* to Eco.Test.Internal.*; any other change is marked "eco:" (eco-test/package/README.md).

-- Copied from rtfeldman/node-test-runner : elm/src/Test/Reporter/Console/Format/Color.elm
-- https://github.com/rtfeldman/node-test-runner/blob/master/elm/src/Test/Reporter/Console/Format/Color.elm
-- Published under BSD-3-Clause license, see LICENSE_node-test-runner


module Eco.Test.Internal.Vendor.FormatColor exposing (formatEquality)

import Eco.Test.Internal.Vendor.Highlightable as Highlightable exposing (Highlightable(..))
import Eco.Test.Internal.Vendor.NodeConsole as Console


formatEquality : List (Highlightable String) -> List (Highlightable String) -> ( String, String )
formatEquality highlightedExpected highlightedActual =
    let
        formattedExpected =
            highlightedExpected
                |> List.map fromHighlightable
                |> String.join ""

        formattedActual =
            highlightedActual
                |> List.map fromHighlightable
                |> String.join ""
    in
    ( formattedExpected, formattedActual )


fromHighlightable : Highlightable String -> String
fromHighlightable =
    Highlightable.resolve
        -- Cyan seems to look readable with both white and black text on top,
        -- so it should work with both dark and light console themes
        { fromHighlighted = Console.colorsInverted
        , fromPlain = identity
        }
