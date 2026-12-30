module Http.Server.Internal exposing (Body(..), Response(..))

{-| A response must belong to a request, so a program must not be able to make one from nothing.
This module holds the constructors of the response type, and the package does not expose it.
`Http.Server` imports them to build and take apart responses, while a program using the package
sees `Http.Server.Response` only as an alias it cannot open.

A response answers one request. It carries that request's _response key_: the kernel's id for a
request that is waiting for an answer. A key is good for one answer at most, and for none once
`Http.Server.upgradeRequest` has taken the request over, so a second `send` of the same response, or
a `send` after an upgrade, writes nothing.

A string or HTML body is turned into bytes only when the response is sent, not when it is set.

-}

import Bytes exposing (Bytes)
import Html.Dom as Dom


{-| An HTTP response being built for one request.

`key` is the response key of the request the response answers. `headers` pairs each header name
with all of its values.

-}
type Response
    = Response
        { key : Int
        , status : Int
        , headers : List ( String, List String )
        , body : Body
        }


{-| The body of a response: a string, bytes or HTML.

A `StringBody` is sent encoded as UTF-8. How a lone surrogate, half of a surrogate pair, is encoded
depends on the kernel.

The bytes of a `BytesBody` are sent unchanged.

An `HtmlBody` is sent as the HTML text of its node, encoded as a `StringBody` is. `Html.Dom`
describes that text, and `Http.Server.setBodyAsHtml` what the server adds to the response with it.

-}
type Body
    = StringBody String
    | BytesBody Bytes
    | HtmlBody Dom.Node
