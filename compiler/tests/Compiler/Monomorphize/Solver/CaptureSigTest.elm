module Compiler.Monomorphize.Solver.CaptureSigTest exposing (suite)

{-| Tests `Engine.parseCaptureSig`, which reads back the capture signature
`Engine.renderCaptureSig` writes into a lambda member's key, so that the stable
spec symbols of NAME\_001 (`Compiler.Monomorphize.Solver.MemberNames`) can name
the signature's members by their keys instead of their ids.

What the tests establish:

  - "round trip": for a signature rendered from captures with a complete set
    (one member named by its family), a partial set, a ⊤ arrow, a set variable
    and a capture with no arrow, `parseCaptureSig` then `printCaptureSig`
    gives the rendered string back.
  - "parsed form": a literal signature parses to the expected entries.
  - "empty and malformed": the empty signature parses to no entries, and
    strings not of the form give `Nothing`.

-}

import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.Engine as Engine exposing (SigMember(..), SigToken(..))
import Expect
import Kv
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.Monomorphize.Solver.Engine.parseCaptureSig"
        [ test "round trip" <|
            \_ ->
                let
                    familyOf =
                        Kv.insert 5 2 Kv.empty

                    intToInt anno =
                        Mono.mFunction anno [ Mono.MInt ] Mono.MInt

                    sig =
                        Engine.renderCaptureSig familyOf
                            [ ( "a", intToInt (Mono.LSet [ 3, 5 ]) )
                            , ( "b", Mono.mFunction (Mono.LPartial [ 7 ]) [ intToInt (Mono.LTop 0) ] Mono.MInt )
                            , ( "c", intToInt (Mono.LVar 1) )
                            , ( "n", Mono.MInt )
                            ]
                in
                Expect.all
                    [ \s -> Expect.notEqual "" s
                    , \s -> Expect.equal (Just s) (Maybe.map Engine.printCaptureSig (Engine.parseCaptureSig s))
                    ]
                    sig
        , test "parsed form" <|
            \_ ->
                Engine.parseCaptureSig "a=[1,f2],?;b=~[]"
                    |> Expect.equal
                        (Just
                            [ ( "a", [ SigSet False [ SigMember 1, SigFamily 2 ], SigUnknown ] )
                            , ( "b", [ SigSet True [] ] )
                            ]
                        )
        , test "empty and malformed" <|
            \_ ->
                List.map Engine.parseCaptureSig [ "", "a", "a=", "a=[1", "a=[x]", "a=?,", "a=??" ]
                    |> Expect.equal [ Just [], Nothing, Nothing, Nothing, Nothing, Nothing, Nothing ]
        ]
