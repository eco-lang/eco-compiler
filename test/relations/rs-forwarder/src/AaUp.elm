module AaUp exposing (up)


up : Char -> Char
up c =
    if c == 'q' then
        c

    else
        Char.toUpper c
