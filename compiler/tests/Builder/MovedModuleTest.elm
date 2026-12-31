module Builder.MovedModuleTest exposing (suite)

{-| A note that a module has only moved makes its artefact count as another one
(`Builder.MovedModule`), so a wrong or damaged note could make a build end early with an old
output. These tests check the bytes of a note. The files are checked by
`test/scripts/check-end-early.py`.

What the tests establish:

  - "round trip": a note comes back as it was for the compiler that wrote it.
  - "another compiler": for another compiler it is no note, nor when that one's hash has another
    length.
  - "damaged": no proper prefix is a note, nor are the bytes with one more, nor with the lowest
    bit of any one byte changed.

-}

import Builder.MovedModule as MovedModule
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Expect
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Builder.MovedModule"
        [ test "round trip" <|
            \_ -> MovedModule.decode "compiler" encoded |> Expect.equal (Just note)
        , test "another compiler" <|
            \_ ->
                List.map (\compiler -> MovedModule.decode compiler encoded) [ "Compiler", "compile", "compilers", "" ]
                    |> Expect.equal [ Nothing, Nothing, Nothing, Nothing ]
        , test "damaged" <|
            \_ ->
                BE.encode (BE.sequence [ BE.bytes encoded, BE.unsignedInt8 48 ])
                    :: List.map (\n -> part 0 n) (List.range 0 (Bytes.width encoded - 1))
                    ++ List.map flipAt (List.range 0 (Bytes.width encoded - 1))
                    |> List.filterMap (MovedModule.decode "compiler")
                    |> Expect.equal []
        ]


note : MovedModule.Note
note =
    { artefact = String.repeat 32 "1", countsAs = String.repeat 32 "2" }


encoded : Bytes
encoded =
    MovedModule.encode "compiler" note


{-| `n` bytes of the note from `from` on.
-}
part : Int -> Int -> Bytes
part from n =
    Maybe.withDefault encoded (BD.decode (BD.map2 (\_ b -> b) (BD.bytes from) (BD.bytes n)) encoded)


{-| The note with the lowest bit of byte `n` changed.
-}
flipAt : Int -> Bytes
flipAt n =
    let
        byte : Int
        byte =
            Maybe.withDefault 0 (BD.decode BD.unsignedInt8 (part n 1))

        changed : Int
        changed =
            if modBy 2 byte == 0 then
                byte + 1

            else
                byte - 1
    in
    BE.encode (BE.sequence [ BE.bytes (part 0 n), BE.unsignedInt8 changed, BE.bytes (part (n + 1) (Bytes.width encoded - n - 1)) ])
