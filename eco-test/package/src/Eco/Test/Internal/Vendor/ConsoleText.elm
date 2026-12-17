-- Vendored from mpizenberg/elm-test-runner 6.0.0 (src/ElmTestRunner/Vendor/ConsoleText.elm), BSD-3-Clause,
-- Copyright (c) 2020, Matthieu Pizenberg; see LICENSE_elm-test-runner beside the Eco.Test.Internal modules
-- (and LICENSE_node-test-runner / LICENSE_xml in Vendor/ for the code those name). Renamed from
-- ElmTestRunner.* to Eco.Test.Internal.*; any other change is marked "eco:" (eco-test/package/README.md).

-- Copied from rtfeldman/node-test-runner : elm/src/Console/Text.elm
-- https://github.com/rtfeldman/node-test-runner/blob/master/elm/src/Console/Text.elm
-- Published under BSD-3-Clause license, see LICENSE_node-test-runner


module Eco.Test.Internal.Vendor.ConsoleText exposing
    ( Color
    , ColorModifier
    , Style
    , Text
    , UseColor(..)
    , concat
    , dark
    , green
    , plain
    , red
    , render
    , underline
    , yellow
    )

import Eco.Test.Internal.Vendor.NodeConsole as Console


type Text
    = Text { background : Color, foreground : Color, style : Style, modifiers : List ColorModifier } String
    | Texts (List Text)


type UseColor
    = UseColor
    | Monochrome


type Color
    = Default
    | Red
    | Green
    | Yellow
    | Black
    | Blue
    | Magenta
    | Cyan
    | White


type ColorModifier
    = Inverted
    | Dark


type Style
    = Normal
    | Bold
    | Underline


render : UseColor -> Text -> String
render useColor txt =
    case txt of
        Text attrs str ->
            case useColor of
                UseColor ->
                    str
                        |> colorizeBackground attrs.background
                        |> colorizeForeground attrs.foreground
                        |> applyModifiers attrs.modifiers
                        |> applyStyle attrs.style

                Monochrome ->
                    str

        Texts texts ->
            List.map (render useColor) texts
                |> String.join ""


concat : List Text -> Text
concat =
    Texts


plain : String -> Text
plain =
    Text { foreground = Default, background = Default, style = Normal, modifiers = [] }



-- FOREGROUND COLORS --


red : String -> Text
red =
    Text { foreground = Red, background = Default, style = Normal, modifiers = [] }


green : String -> Text
green =
    Text { foreground = Green, background = Default, style = Normal, modifiers = [] }


yellow : String -> Text
yellow =
    Text { foreground = Yellow, background = Default, style = Normal, modifiers = [] }


dark : Text -> Text
dark txt =
    case txt of
        Text styles str ->
            Text { styles | modifiers = Dark :: styles.modifiers } str

        Texts texts ->
            Texts (List.map dark texts)



-- STYLES --


underline : Text -> Text
underline txt =
    case txt of
        Text styles str ->
            Text { styles | style = Underline } str

        Texts texts ->
            Texts (List.map dark texts)



-- INTERNAL HELPERS --


colorizeForeground : Color -> String -> String
colorizeForeground color str =
    case color of
        Default ->
            str

        Red ->
            Console.red str

        Green ->
            Console.green str

        Yellow ->
            Console.yellow str

        Black ->
            Console.black str

        Blue ->
            Console.blue str

        Magenta ->
            Console.magenta str

        Cyan ->
            Console.cyan str

        White ->
            Console.white str


colorizeBackground : Color -> String -> String
colorizeBackground color str =
    case color of
        Default ->
            str

        Red ->
            Console.bgRed str

        Green ->
            Console.bgGreen str

        Yellow ->
            Console.bgYellow str

        Black ->
            Console.bgBlack str

        Blue ->
            Console.bgBlue str

        Magenta ->
            Console.bgMagenta str

        Cyan ->
            Console.bgCyan str

        White ->
            Console.bgWhite str


applyStyle : Style -> String -> String
applyStyle style str =
    case style of
        Normal ->
            str

        Bold ->
            Console.bold str

        Underline ->
            Console.underline str


applyModifiers : List ColorModifier -> String -> String
applyModifiers modifiers str =
    List.foldl applyModifiersHelp str modifiers


applyModifiersHelp : ColorModifier -> String -> String
applyModifiersHelp modifier str =
    case modifier of
        Inverted ->
            Console.colorsInverted str

        Dark ->
            Console.dark str
