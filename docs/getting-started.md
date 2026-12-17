# Installation

On Debian based systems you can install the .deb release.
This will install eco to /usr/local/bin:

    sudo dpkg --install eco_0.2.0_amd64.deb

Nightly builds carry a build number in their asset names (for example
`eco_0.2.0.b<N>.g<hash>_amd64.deb`); use the name of the file you downloaded.

On other systems or if you want a local install, you can unpack the .zip or .tar.gz relase.
Unpack it into `/usr/local/` or some other place. For the purposes of this guide, we will assume
you unpacked into `/usr/local/` so adjust paths as necessary.

On macOS (Apple Silicon, macOS 15 or later) the release is the `arm64-darwin` tarball. `eco make`
links your program with Apple's linker, so install the Xcode Command Line Tools once if you do
not have them already (`git` asks for them too):

    xcode-select --install

Then download and unpack the release with `curl`, for example:

    curl -L https://github.com/eco-lang/eco-compiler/releases/download/v0.2.0-nightly/eco-0.2.0-arm64-darwin.tar.gz \
        | sudo tar -xz -C /usr/local

Nothing else is needed: no Homebrew packages and no paths to configure. Download with `curl`
rather than a web browser. A browser marks the download as quarantined, and macOS then refuses to
run `eco` because it is not signed by an Apple-registered developer; if that happens, clear the
mark with `xattr -dr com.apple.quarantine` on the unpacked files.

# Run an example

In the distribution there is a `/share/eco/examples` folder. It holds three projects:

- `system/`: Hello world and small `eco/system` programs (a `cat`, an `ls`, servers and clients);
- `benchmarks/`: compute benchmarks;
- `cpp-ports/`: an Elm program run inside a C++ program, through ports.

Copy that folder to your home dir so you have write access and can build there. Lets build 
and run the hello world example:

    cp -R /usr/local/share/eco/examples ~/
    cd ~/examples/system
    eco make src/Hello.elm --output=hello

Run it:

    ./hello

Or compile and run in one step: `eco run src/Hello.elm`. Arguments for the program go after `--`:
`eco run src/Cat.elm -- README.md`. `eco run` writes no executable; see [eco-run.md](eco-run.md).

# Embedding in a C or C++ program

A program built with `--output=<name>.so` is a library that a C or C++ host runs and talks to
through the program's ports. The headers are in the distribution's `include/eco/` folder;
[embedding.md](embedding.md) shows how to use them. `examples/cpp-ports` is a complete example: a
C++ program that feeds its standard input to an Elm program and writes out what comes back.

    cd ~/examples/cpp-ports
    make
    ./upcase < README.md

# System programs

Eco ships `eco/system`, a package for writing command-line and server programs in Elm: files and
directories, child processes, stdin/stdout/stderr as streams, the terminal, an HTTP server, and
streaming HTTP bodies on top of `elm/http`. Its documentation is in
`/usr/local/share/eco/system/system-kernel/docs.json`, and it is browsable with
`elm-doc-preview` from a checkout of the Eco repository (`cd system-kernel && pnpm run docs`).

A program declares `eco/system` as a dependency in its `elm.json`. Its `main` is a
`Platform.Program` whose flags are `System.Environment`, which Eco builds when the program
starts: `System.simpleProgram` makes a one-shot program that runs a task, and a long-running
program with a model, `update` and subscriptions is an ordinary `Platform.worker` whose `init`
receives the environment:

```elm
module Main exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine "Hello, world!" env.stdout)
```

`env` gives the program its arguments (`env.args`, the full argv with the program name first),
its stdin, stdout and stderr as streams (`Stream.readLine env.stdin` reads a line), the time it
started, the platform and CPU architecture, and the path of the executable.

The `examples/system` folder holds small complete `eco/system` programs:

    cd ~/examples/system
    eco make src/Cat.elm --output=cat
    ./cat elm.json
    eco make src/Ls.elm --output=ls
    ./ls src
    eco make src/Nl.elm --output=nl
    ./nl < elm.json
    eco make src/HttpEcho.elm --output=http-echo
    ./http-echo 8080 &
    curl -d hello http://127.0.0.1:8080/some/path

`examples/benchmarks` is a separate project of compute benchmarks: small workloads (recursion,
allocation, lists, `Dict`, floats, sorting), standard ones (nbody, spectral-norm, fannkuch-redux,
nsieve, merkletrees, lru, fasta) and n-queens. `Bench.elm` times each workload in-process and
checks its result; `./bench --print nbody=1000` shows a standard benchmark's usual output.

    cd ~/examples/benchmarks
    eco make src/Bench.elm --output=bench
    ./bench                   # all workloads; ./bench --list shows them, ./bench fib sort runs two

With the official `elm` compiler and `node` also installed, `node run.mjs` in the same folder builds
the workloads with both compilers and prints a table comparing official Elm (JavaScript), eco's
JavaScript and eco native.

Notes:

- `eco/system` is resolved from the distribution automatically, like `eco/kernel`; `eco install
  eco/system` adds it to an `elm.json`.
- `Socket` and its modules (`Socket.Tcp`, `Socket.Unix`, `Socket.Udp`, `Socket.Tls`,
  `Socket.Address`) give TCP, Unix domain and TLS connections as streams, UDP datagrams, and IPv4/IPv6
  addresses. The examples `TcpEcho.elm`, `UdpEcho.elm` and `TlsGet.elm` show each kind:

      eco make src/TcpEcho.elm --output=tcp-echo && ./tcp-echo 7000
      eco make src/TlsGet.elm --output=tls-get && ./tls-get example.com

- `Http.Server` serves HTTP/1.1 with keep-alive (one request in flight per connection, so
  pipelined requests are answered in order), request size limits and timeouts
  (`Http.Server.listen` and `defaultListenOptions`; `listenOnHost` keeps the defaults),
  and closes gracefully with `Http.Server.close`. Malformed or ambiguous requests are answered 400 and
  the connection closed; there is no lenient parsing mode.
- **https:** give `listen` a certificate chain and private key in `tls` (PEM strings,
  for example read with `FileSystem.readFile`) and the server speaks HTTPS; request URLs then have
  the `https` scheme.
- **HTTP/2:** with `tls` set, `http2 = True` adds HTTP/2 on the same port (the client chooses
  through ALPN; clients without HTTP/2 get HTTP/1.1). There is no HTTP/2 without TLS (h2c), and
  header names arrive in lower case, so look them up case-insensitively. There is no default cap
  on connections or concurrent HTTP/2 streams: set `maxConnections` and `maxConcurrentStreams` on
  a public server.
- **WebSockets:** the `WebSocket` module is a client (`WebSocket.connect` to a `ws://` or `wss://`
  URL) and a server: an `Http.Server` request whose `upgrade` is `Just "websocket"` becomes a
  WebSocket with `Http.Server.upgradeRequest` and `WebSocket.accept` (or, on a raw
  `Socket.Connection`, with `WebSocket.receiveUpgrade`). Messages are `WebSocket.Text` or
  `WebSocket.Binary`, read from `WebSocket.readable` or an `onMessage` subscription and written to
  `WebSocket.writable`; a streamed mode handles messages too large for memory. permessage-deflate
  compression and a ping/pong heartbeat are on by default. The examples `WsEchoServer.elm`
  (optionally with `--tls CERT KEY` for `wss` and `--http2`), `WsChat.elm` (a chat room with a
  browser page) and `WsClient.elm` show both ends:

      eco make src/WsEchoServer.elm --output=ws-echo-server && ./ws-echo-server 9001 &
      eco make src/WsClient.elm --output=ws-client
      ./ws-client ws://127.0.0.1:9001/ hello world
      eco make src/WsChat.elm --output=ws-chat && ./ws-chat 9002   # then open http://127.0.0.1:9002/

- Use `elm/http` for HTTP requests. `Http.Stream` adds request and response bodies as streams for
  when the data is too large, or arrives too slowly, to hold in memory at once.
- The API is a port of [gren-lang/node](https://github.com/gren-lang/node) and gren-lang/core's
  `Stream`, so its documentation and examples largely carry over (with lists for arrays and `()`
  for `{}`, and no permission values).
