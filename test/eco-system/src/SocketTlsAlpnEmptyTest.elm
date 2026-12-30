module SocketTlsAlpnEmptyTest exposing (main)

{-| ALPN is the part of a TLS handshake in which client and server agree on a protocol by name, and
a name may not be empty. A client that offers `""` must get an error, `SocketError InvalidInput`,
and not a crash.

The case is a trap for the native kernel. The literal `""` is a constant held in the word itself,
not an object on the heap, so code that reads the list of names (`listToStringVector` in
eco-kernel/src/eco-kernel/KernelHelpers.hpp) must not follow it as a pointer: that would fail an
assertion or, with assertions off, read arbitrary memory. The name then reaches the check of its
length, which refuses it with `EINVAL`, as the JavaScript kernel does (Eco/Kernel/Tls.js).

-}

-- CHECK: empty alpn name: err SocketError InvalidInput
-- EXIT: 0

import SocketTestHelp as H
import SocketTlsHelp as T
import System
import Task exposing (Task)


{-| The one case, a label and a task giving its outcome: a client offers the empty name to a server
that offers none.
-}
cases : List ( String, Task String String )
cases =
    [ ( "empty alpn name", T.tryCase (T.server []) (T.trusted "localhost" [ "" ]) )
    ]


main : Platform.Program System.Environment () ()
main =
    H.program
        (\_ ->
            List.foldl
                (\( name, run ) acc ->
                    acc |> Task.andThen (\lines -> run |> Task.map (\line -> lines ++ [ name ++ ": " ++ line ]))
                )
                (Task.succeed [])
                cases
        )
