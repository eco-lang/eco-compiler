module Http.Method exposing (Method(..), toString, fromString)

{-| The method of an HTTP request, shared by the server and the client side of this package.

A request from [`Http.Server`](Http-Server) has a [`Method`](#Method), and so does one made with
[`Http.Stream`](Http-Stream). The type has a module of its own so that a program that only sends
requests need not import the server module to name a method.

    import Http.Method exposing (Method(..))

    Http.Method.toString OPTIONS
    --> "OPTIONS"

@docs Method, toString, fromString

-}


{-| An HTTP method.

Each constructor but `UNKNOWN` is the method of that name.

`UNKNOWN` holds the name of a method that has no constructor here, for example `UNKNOWN "PROPFIND"`.
The compiler does not check the name: `UNKNOWN "GET"` is a different value from `GET`, though
[`toString`](#toString) gives the same name for both.

-}
type Method
    = GET
    | HEAD
    | POST
    | PUT
    | DELETE
    | CONNECT
    | OPTIONS
    | TRACE
    | PATCH
    | UNKNOWN String


{-| Returns the name of a method, for example `"GET"`. `UNKNOWN name` gives `name`.

    Http.Method.toString PATCH
    --> "PATCH"

    Http.Method.toString (UNKNOWN "PROPFIND")
    --> "PROPFIND"

-}
toString : Method -> String
toString method =
    case method of
        GET ->
            "GET"

        HEAD ->
            "HEAD"

        POST ->
            "POST"

        PUT ->
            "PUT"

        DELETE ->
            "DELETE"

        CONNECT ->
            "CONNECT"

        OPTIONS ->
            "OPTIONS"

        TRACE ->
            "TRACE"

        PATCH ->
            "PATCH"

        UNKNOWN name ->
            name


{-| Returns the method named `name`.

The name is matched exactly, upper and lower case included: `"GET"` gives `GET`, while `"get"` gives
`UNKNOWN "get"`. A name that is not that of a method with its own constructor gives `UNKNOWN name`,
so [`toString`](#toString) gives back the name that `fromString` was given.

    Http.Method.fromString "OPTIONS"
    --> OPTIONS

    Http.Method.fromString "get"
    --> UNKNOWN "get"

-}
fromString : String -> Method
fromString name =
    case name of
        "GET" ->
            GET

        "HEAD" ->
            HEAD

        "POST" ->
            POST

        "PUT" ->
            PUT

        "DELETE" ->
            DELETE

        "CONNECT" ->
            CONNECT

        "OPTIONS" ->
            OPTIONS

        "TRACE" ->
            TRACE

        "PATCH" ->
            PATCH

        _ ->
            UNKNOWN name
