module TaggedUnionConstantPayloadTest exposing (main)

{-| A constructor whose field is an empty value stays different from the constructors without
fields.

The field is `""`, `[]`, `True` or `False`, `()`, or a record that holds `""`. Each value is printed
and matched with `case`. The constructor with the field is declared first, except in `T2`, where it
is between the two others.

The expected output is that of `elm make` and node.


## eco

These types can be tagged unions (`Compiler.MonoOpt.TaggedUnions`), in which a constructor with one
field can be _bare_: its value is the field's word with the constructor's index added. The values
above other than the record are constant words, and so are the constructors without fields. The
index in the word says which constructor a value was built with.

-}

-- CHECK: t1: ([J1 "",J1 "x",N1,O1],["J1 ","J1 x","N1","O1"])
-- CHECK: t2: ([J2 "",J2 "x",N2,O2],["J2 ","J2 x","N2","O2"])
-- CHECK: t3: ([J3 [],J3 [1],N3,O3],["J3 0","J3 1","N3","O3"])
-- CHECK: t4: ([J4 True,J4 False,N4,O4],["J4 T","J4 F","N4","O4"])
-- CHECK: t5: ([J5 (),N5,O5],["J5","N5","O5"])
-- CHECK: t6: ([J6 { a = "" },N6,O6],["J6 ","N6","O6"])

import Html exposing (text)


{-| A String field, in the first constructor.
-}
type T1
    = J1 String
    | N1
    | O1


{-| A String field, in the second constructor.
-}
type T2
    = N2
    | J2 String
    | O2


{-| A List field, which can be `[]`.
-}
type T3
    = J3 (List Int)
    | N3
    | O3


{-| A Bool field, whose two values are both constant words.
-}
type T4
    = J4 Bool
    | N4
    | O4


{-| A `()` field.
-}
type T5
    = J5 ()
    | N5
    | O5


{-| A field that is a record, and so not a constant word.
-}
type T6
    = J6 { a : String }
    | N6
    | O6


{-| Returns the constructor's name, followed by the String of `J1`.
-}
s1 : T1 -> String
s1 t =
    case t of
        J1 s ->
            "J1 " ++ s

        N1 ->
            "N1"

        O1 ->
            "O1"


{-| Returns the constructor's name, followed by the String of `J2`.
-}
s2 : T2 -> String
s2 t =
    case t of
        J2 s ->
            "J2 " ++ s

        N2 ->
            "N2"

        O2 ->
            "O2"


{-| Returns the constructor's name, followed by the length of the list of `J3`.
-}
s3 : T3 -> String
s3 t =
    case t of
        J3 l ->
            "J3 " ++ String.fromInt (List.length l)

        N3 ->
            "N3"

        O3 ->
            "O3"


{-| Returns the constructor's name, followed by a letter for the Bool of `J4`.
-}
s4 : T4 -> String
s4 t =
    case t of
        J4 b ->
            if b then
                "J4 T"

            else
                "J4 F"

        N4 ->
            "N4"

        O4 ->
            "O4"


{-| Returns the constructor's name.
-}
s5 : T5 -> String
s5 t =
    case t of
        J5 () ->
            "J5"

        N5 ->
            "N5"

        O5 ->
            "O5"


{-| Returns the constructor's name, followed by the String in the record of `J6`.
-}
s6 : T6 -> String
s6 t =
    case t of
        J6 r ->
            "J6 " ++ r.a

        N6 ->
            "N6"

        O6 ->
            "O6"


main =
    let
        _ =
            Debug.log "t1" ( [ J1 "", J1 "x", N1, O1 ], List.map s1 [ J1 "", J1 "x", N1, O1 ] )

        _ =
            Debug.log "t2" ( [ J2 "", J2 "x", N2, O2 ], List.map s2 [ J2 "", J2 "x", N2, O2 ] )

        _ =
            Debug.log "t3" ( [ J3 [], J3 [ 1 ], N3, O3 ], List.map s3 [ J3 [], J3 [ 1 ], N3, O3 ] )

        _ =
            Debug.log "t4" ( [ J4 True, J4 False, N4, O4 ], List.map s4 [ J4 True, J4 False, N4, O4 ] )

        _ =
            Debug.log "t5" ( [ J5 (), N5, O5 ], List.map s5 [ J5 (), N5, O5 ] )

        _ =
            Debug.log "t6" ( [ J6 { a = "" }, N6, O6 ], List.map s6 [ J6 { a = "" }, N6, O6 ] )
    in
    text ""
