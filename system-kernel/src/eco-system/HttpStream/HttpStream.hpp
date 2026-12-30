//===- HttpStream.hpp - eco/system kernel module HttpStream ---------------===//
//
// `Http.Stream` in Elm makes an HTTP request whose body may be a stream, and gets the head of the response while its
// body is still arriving, as a stream. This component is the Elm-facing half of the C++ kernel for that. It turns the
// Elm request into an `HttpRequestSpec`, starts a transfer on `HttpStreamService`, which runs it, and turns the one
// `HttpEvent` that answers the transfer into an Elm value.
//
// A request body is one of three kinds: none (0), Bytes (1), or a stream (2), given as the stream table's id of a
// Readable, a stream's reading end. A stream body is piped into the transfer's upload side. A response body reaches Elm
// as a new Readable over the transfer's download side. That Readable shares ownership of the transfer, and cancelling
// it aborts the transfer if it is still running.
//
// The task never fails. Each outcome, a transport failure included, is a success value whose first field is the
// `HttpOutcome` number. A C++ exception that this component catches is not an outcome: it ends the process.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_STREAM_HTTP_STREAM_HPP
#define ECO_SYSTEM_HTTP_STREAM_HTTP_STREAM_HPP

#include "eco-system/Core/Core.hpp"

namespace Eco::System {

/// Starts the HTTP request that `captured` describes, and arranges for `resume` to be called with a Task holding the
/// result. It is the body of a `makeAsyncBinding`, and must be called on the eco thread.
///
/// `captured` is `( ( request, headers ), ( body, discardNon2xx ) )`, three tuples whose slots are all boxed:
///   * `request` is `( method, url, timeoutMs )`. `HttpRequestSpec::timeoutMs` says what the timeout covers. A
///     negative one is taken as 0, meaning none.
///   * `headers` is a list of elm/http `Header` values.
///   * `body` is `( bodyKind, contentType, ( bytes, streamId ) )`. `bytes` is used only for kind 1 and `streamId` only
///     for kind 2.
///   * `discardNon2xx` is a Bool, with the meaning of `HttpRequestSpec::discardNon2xx`.
/// The Int slots of `request` and `body` may be raw or boxed.
///
/// The task succeeds with `( kind, badUrl, ( ( status, statusText, url ), headers, bodyStreamId ) )`. `kind` is the
/// `HttpOutcome` number, and `badUrl` is the request's URL for BadUrl and otherwise empty. For BadStatus and
/// GoodStatus, `url` is the final URL after redirects, `headers` has the response's fields as `( name, value )` pairs
/// in arrival order with the names lower-cased, and `bodyStreamId` is a new Readable over the response body. For the
/// other kinds the head fields are empty or 0, and `bodyStreamId` is -1.
///
/// Two requests are refused: `resume` is called before this function returns, nothing is sent, and a stream body is
/// left as it was.
///   * A method that is not an HTTP token, such as an empty one or one with a space, gives BadUrl.
///   * A stream body whose Readable is already being read (by a parked read, a pipe or a subscription reader) gives
///     NetworkError.
///
/// A stream id that names no stream is not refused. The request is sent with an empty body, unless the stream had
/// failed and the stream table still keeps its reason. The transfer is then aborted, as it is for a Readable in the
/// table that has already failed, and the outcome is normally NetworkError.
///
/// Returns the kill handle, which gives up the task and aborts the transfer if it is still running, or `()` when the
/// request was refused.
HPointer httpStreamSendBody(HPointer captured, HPointer resume);

} // namespace Eco::System

#endif // ECO_SYSTEM_HTTP_STREAM_HTTP_STREAM_HPP
