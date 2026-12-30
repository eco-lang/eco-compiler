module DestructuredOpenFunctionTest exposing (main)

{-| Functions taken out of a tuple by a `let` pattern work on records with more fields than
the functions name.

Each `let` takes apart a literal pair that holds `.a`, `.b`, `.c` or `.z`. The accessor is used on
a record with one or two fields more, whose fields before and after the one read have other types
in two of the programs. Some pairs also hold a function that updates the field. In `names` the
accessor is given to `List.map`.


## eco

Only a use says which record type the accessor is for. When the accessor's type was closed before
its uses were looked at, `.b` was read as the only field of the record, so `names` gave 5, and
the others crashed.

-}

-- CHECK: both: (1,{ a = 99, b = 2 })
-- CHECK: last: (2,{ a = 1, z = 99 })
-- CHECK: second: (2,{ a = "s", b = 99, c = 1.5 })
-- CHECK: third: ("old",{ a = "s", b = 2, c = "new" })
-- CHECK: names: 7

import Html exposing (text)


both : { a : Int, b : Int } -> ( Int, { a : Int, b : Int } )
both rec =
    let
        ( get, set ) =
            ( .a, \x m -> { m | a = x } )
    in
    ( get rec, set 99 rec )


last : { a : Int, z : Int } -> ( Int, { a : Int, z : Int } )
last rec =
    let
        ( get, set ) =
            ( .z, \x m -> { m | z = x } )
    in
    ( get rec, set 99 rec )


second : { a : String, b : Int, c : Float } -> ( Int, { a : String, b : Int, c : Float } )
second rec =
    let
        ( get, set ) =
            ( .b, \x m -> { m | b = x } )
    in
    ( get rec, set 99 rec )


third : { a : String, b : Int, c : String } -> ( String, { a : String, b : Int, c : String } )
third rec =
    let
        ( get, set ) =
            ( .c, \x m -> { m | c = x } )
    in
    ( get rec, set "new" rec )


names : List { a : Int, b : Int } -> Int
names recs =
    let
        ( get, same ) =
            ( .b, \x -> x )
    in
    List.sum (List.map get recs) + same 1


main =
    let
        _ =
            Debug.log "both" (both { a = 1, b = 2 })

        _ =
            Debug.log "last" (last { a = 1, z = 2 })

        _ =
            Debug.log "second" (second { a = "s", b = 2, c = 1.5 })

        _ =
            Debug.log "third" (third { a = "s", b = 2, c = "old" })

        _ =
            Debug.log "names" (names [ { a = 1, b = 2 }, { a = 3, b = 4 } ])
    in
    text "done"
