# eco/system

POSIX-style system programming for eco programs: files, processes,
streams, the terminal, HTTP servers, sockets and WebSockets, from Elm.

`eco/system` is the public system API for programs compiled with the eco compiler. (eco's own
`eco/kernel` package is the compiler's internal IO layer and is not meant for applications.) For
an HTTP client, use [elm/http](https://package.elm-lang.org/packages/elm/http/latest/);
`Http.Stream` adds streaming request and response bodies on top of it.

> **Status:** every module is implemented for eco's native backend and tested on Linux and macOS
> (CI builds the package and runs its E2E suite on both). Windows is not supported yet: CI builds
> the package there, but its tests do not run on Windows, and most IO functions report `ENOTSUP`
> or stop with a "not supported on Windows yet" message. On the JS target (Node), every module works and passes the
> same tests as the native backend, with small documented differences (for example, error
> descriptions use Node's wording), except `Dynamic` and `Json.Auto`, which are native
> only: under JavaScript they compile and run, but `Dynamic.isSupported` is `False`, `Dynamic.to` returns
> `Err NotSupported`, every type is opaque, `Json.Auto.encode` gives one placeholder object and
> `Json.Auto.decoder` always fails. See `plans/eco-system-library.md` in the eco repository for the design and the
> remaining follow-ups.

## Modules

- `System`: the program environment (args, start time, stdin/stdout/stderr, platform), simple
  programs, exit codes and signals. A program is a `Platform.Program System.Environment model
  msg`: `System.program` for a program with a model, `System.simpleProgram` for one task.
- `Stream`: readable and writable streams, reading lines, piping, and best-effort logging.
- `Stream.Transformation`: building transformations, text encoding and compression.
- `FileSystem`, `FileSystem.Handle`, `Path`: files, directories, links, metadata, durable and
  exclusive writes, file handles for random access, and paths.
- `ChildProcess`: running and spawning child processes.
- `Terminal`: terminal size, raw mode, the window title and resize events.
- `Http.Server`: an HTTP server (HTTP/1.1 with keep-alive, request limits and timeouts, HTTPS,
  HTTP/2 over TLS, and WebSocket upgrades) and its responses. `setBodyAsHtml` answers with a page
  built with elm/html, serialized straight into the response.
- `Html.Dom`: a transparent view of `Html`/`Svg` values and their HTML serialization.
- `Http.Stream`: streaming request and response bodies for elm/http (Node and native only; it does
  not run in the browser).
- `Socket`, `Socket.Address`, `Socket.Tcp`, `Socket.Unix`, `Socket.Udp`, `Socket.Tls`: TCP, Unix
  domain and TLS connections (TLS on OpenSSL 3 natively), UDP datagrams, IPv4/IPv6 addresses and
  name lookup. Native socket IO runs non-blocking on one shared event loop (epoll on Linux, kqueue
  on macOS).
- `WebSocket`: WebSocket clients (`ws://`, `wss://`, optionally over HTTP/2) and servers (RFC 6455)
  on accepted `Socket` connections and on `Http.Server` (`Http.Server.upgradeRequest` over HTTP/1.1,
  plain or TLS, and over HTTP/2: RFC 8441), with whole or streamed messages, a ping/pong heartbeat,
  and permessage-deflate compression (RFC 7692; on by default, without context takeover). Checked
  locally against the Autobahn|Testsuite (`test/conformance/` in the eco repository).
- `SeqDict`, `SeqSet`: a Dict and a Set whose keys can be any value `==` can compare, not only
  `comparable` ones, and whose `toList`, `foldl` and the rest go in insertion order. The API and
  behaviour are [lamdera/containers](https://github.com/lamdera/containers)'s (without its
  lamdera/codecs encoders). The implementation is eco's (plans/seq-data-structures-performance.md in
  the eco repository): a canonical hash trie keyed by `FNV.hash` whose slots are tagged words, and an
  insertion-order `Array`, the two sharing one `Entry` object per key. `Bitmap` counts trie bits
  (a hardware popcount natively, `src/eco-system/Bitmap/`), and the trie nodes are elm/core's
  `JsArray`s, through the `JsArray` module (`src/JsArray.elm`) over elm/core's own `JsArray` kernel.
  Its `unsafeInsert` and `removeIndex` are eco's additions to that kernel, in elm-kernel-cpp and, for
  JavaScript, the kernel override `compiler/kernel-overrides/JsArrayEdit.js` in the eco repository.
  `SeqDict.map` builds the new entries in Elm and copies the trie in the `SeqDictTrie` kernel
  (`src/eco-system/SeqDictTrie/`, `src/Eco/Kernel/SeqDictTrie.js`), which builds slots in the form
  the compiler chose for the result's type.
  Removing an entry leaves a hole in the insertion-order `Array`, so the compiler gives
  `SeqDict_elm_builtin` a reserved constructor tag (0xFFFB natively, -3 in JavaScript) and `==`
  compares two SeqDicts by their entries in insertion order on both backends.
- `Hash`: `Hash.hashed` makes a value that carries its hash, by content as `==` compares it
  (`FNV.hash` underneath: `src/eco-system/FNV/FNVExports.cpp`, and `src/Eco/Kernel/FNV.js` in
  JavaScript), so that hashing it again, or anything built from it, walks nothing. The hash itself is
  never shown: `==`, `HashedSet`, `HashedDict`, `SeqDict`, `SeqSet` and `Kv` use it.
- `Dynamic` (native only): a value of any type as one type, `Dynamic`, recovered with
  a type check (`Dynamic.from`, `Dynamic.to`), taken apart one level at a time (`inspect`, `field`,
  `ctorName`, `elements`) and printed (`toString`); and types as values (`Dynamic.witness`,
  `describe`, `typeName`). It reads the type table the compiler emits for `Debug.toString`
  (plans/dynamic.md in the eco repository): the compiler passes each `from` and `witness` its type's
  id, and rejects a witness of a type with a function in it. `src/eco-system/Dynamic/`, and
  `src/Eco/Kernel/Dynamic.js` (stubs) in JavaScript.
- `Json.Auto` (native only): JSON for any type without a hand-written encoder or decoder:
  `Json.Auto.encode` gives any value as a `Json.Encode.Value` and `Json.Auto.decoder` decodes one at the
  type it is used at, by one mapping (records as objects, custom types as `{"tag":..,"contents":..}`,
  Maybe as `null` or the value, ...; the module's documentation has it). An encoded array or object is a
  view of the value, made in O(1), and decodes back at its own type in O(1); `==` on Values compares JSON.
  Built on `Dynamic` (plans/json-value-native-representation.md in the eco repository):
  `src/eco-system/JsonAuto/`, over the runtime's `allocator/JsonMapping.hpp`, and
  `src/Eco/Kernel/JsonAuto.js` (stubs) in JavaScript.

## Example

```elm
module Main exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine "Hello, world!" env.stdout)
```

## Acknowledgements

This package began as a copy of Gren's standard libraries, gren-lang/core and gren-lang/node,
used with the permission of their author, **Robin Heggelund Hansen**. Its `Stream` model of
reading, writing and piping data is one of Robin's notable innovations in Gren, and `eco/system`
is built around it. Many thanks to Robin.

## License

BSD-3-Clause; see `LICENSE`. This package is derived from gren-lang/node and gren-lang/core
(Copyright 2022-present The Gren CONTRIBUTORS), which are themselves derived from Elm
(Copyright 2014-2022 Evan Czaplicki).

### Bundled third-party code

The native (C++) implementation compiles these libraries into its archives (they are downloaded
at build time, pinned by SHA-256, and are not part of this repository):

- **llhttp** 9.2.1 (`Http.Server`, HTTP/1.1 parsing), MIT License,
  Copyright Fedor Indutny, 2018. <https://github.com/nodejs/llhttp>
- **nghttp2** 1.70.0 (`Http.Server`, HTTP/2, and the `WebSocket` client over HTTP/2; the library
  sources only), MIT License,
  Copyright (c) 2012, 2014, 2015, 2016 Tatsuhiro Tsujikawa and
  Copyright (c) 2012, 2014, 2015, 2016 nghttp2 contributors. <https://nghttp2.org>

Both are distributed under the MIT License:

    Permission is hereby granted, free of charge, to any person obtaining a copy of this software
    and associated documentation files (the "Software"), to deal in the Software without
    restriction, including without limitation the rights to use, copy, modify, merge, publish,
    distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all copies or
    substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
    BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
    NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
    DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

`SeqDict`, `SeqSet`, `FNV` and `JsArray` (Elm), and the JavaScript of `unsafeInsert` and `removeIndex`
(`compiler/kernel-overrides/JsArrayEdit.js` in the eco repository), are derived from
[lamdera/containers](https://github.com/lamdera/containers), distributed under this license:

    Copyright (c) 2018, Robin Heggelund Hansen
    All rights reserved.

    Redistribution and use in source and binary forms, with or without modification, are permitted
    provided that the following conditions are met:

        * Redistributions of source code must retain the above copyright notice, this list of
          conditions and the following disclaimer.

        * Redistributions in binary form must reproduce the above copyright notice, this list of
          conditions and the following disclaimer in the documentation and/or other materials
          provided with the distribution.

        * Neither the name of Robin Heggelund Hansen nor the names of other contributors may be
          used to endorse or promote products derived from this software without specific prior
          written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR
    IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
    FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
    CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
    DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
    WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY
    WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
