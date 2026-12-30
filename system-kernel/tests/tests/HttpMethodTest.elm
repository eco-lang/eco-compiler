module HttpMethodTest exposing (suite)

{-| Tests `Http.Method.fromString` and `Http.Method.toString`. The compiler cannot see that a method
is paired with the wrong name, so such a mistake would go unnoticed without them.

What the tests establish:

  - Each of the nine methods with a constructor, `OPTIONS` included, has the constructor's name, and
    that name reads back as the method.
  - `fromString` matches exactly: `get`, in the wrong case, and `PROPFIND`, which has no
    constructor, give `UNKNOWN` with the name as given.
  - `toString` of an `UNKNOWN` gives its name back.

-}

import Expect
import Http.Method as Method exposing (Method(..))
import Test exposing (Test, describe, test)


{-| The nine methods that have a constructor of their own, each with its name.
-}
listed : List ( Method, String )
listed =
    [ ( GET, "GET" )
    , ( HEAD, "HEAD" )
    , ( POST, "POST" )
    , ( PUT, "PUT" )
    , ( DELETE, "DELETE" )
    , ( CONNECT, "CONNECT" )
    , ( OPTIONS, "OPTIONS" )
    , ( TRACE, "TRACE" )
    , ( PATCH, "PATCH" )
    ]


{-| One test for each listed method, then the ones for `OPTIONS` alone and for names without a
constructor.
-}
suite : Test
suite =
    describe "Http.Method"
        [ describe "listed methods"
            (List.map
                (\( method, name ) ->
                    test name <|
                        \_ ->
                            Expect.all
                                [ \_ -> Method.toString method |> Expect.equal name
                                , \_ -> Method.fromString name |> Expect.equal method
                                ]
                                ()
                )
                listed
            )
        , test "OPTIONS is its own constructor, not UNKNOWN" <|
            \_ -> Method.fromString "OPTIONS" |> Expect.equal OPTIONS
        , test "names match exactly: another case is UNKNOWN" <|
            \_ -> Method.fromString "get" |> Expect.equal (UNKNOWN "get")
        , test "an unlisted method is UNKNOWN with its name" <|
            \_ -> Method.fromString "PROPFIND" |> Expect.equal (UNKNOWN "PROPFIND")
        , test "toString of UNKNOWN gives the name back" <|
            \_ -> Method.toString (UNKNOWN "PROPFIND") |> Expect.equal "PROPFIND"
        ]
