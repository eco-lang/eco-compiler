module Compiler.Monomorphize.Solver.CaptureSigTest exposing (suite)

{-| Tests of `Engine.parseCaptureSig`, which reads back the capture signature that
`Engine.renderCaptureSig` writes into the key of a lambda member.

A capture signature is text that names the function values a lambda captures by ids, which depend on
the order the solver works in. `Compiler.Monomorphize.Solver.MemberNames` parses it to replace those
ids by tokens made from the members' keys, so that a specialization's symbol does not depend on
them. A signature it could not parse would be hashed with its ids, and `MemberNames.nameSpecs` would
then crash.

What the tests establish:

  - "round trip": a signature is rendered from four captures: one with a complete set, one of whose
    members is written by its family; one with a partial set and a ⊤ arrow in its argument; one with
    a set variable; and one with no arrow. `parseCaptureSig` then `printCaptureSig` gives the
    rendered string back.
  - "parsed form": a literal signature parses to the expected entries.
  - "empty and malformed": the empty signature parses to no entries, and six malformed strings give
    `Nothing`.

-}

import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.Engine as Engine exposing (SigMember(..), SigToken(..))
import Expect
import Kv
import Test exposing (Test, describe, test)


{-| The three tests of `Engine.parseCaptureSig`.
-}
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
                Engine.parseCaptureSig "a=[1,f2],?;b=~[];c=!,?"
                    |> Expect.equal
                        (Just
                            [ ( "a", [ SigSet False [ SigMember 1, SigFamily 2 ], SigUnknown ] )
                            , ( "b", [ SigSet True [] ] )
                            , ( "c", [ SigVariable, SigUnknown ] )
                            ]
                        )
        , test "empty and malformed" <|
            \_ ->
                List.map Engine.parseCaptureSig [ "", "a", "a=", "a=[1", "a=[x]", "a=?,", "a=??" ]
                    |> Expect.equal [ Just [], Nothing, Nothing, Nothing, Nothing, Nothing, Nothing ]
        ]
