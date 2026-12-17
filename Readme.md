See [docs/getting-started.md](docs/getting-started.md).
# eco

eco is a native compiler and runtime for the [Elm](https://elm-lang.org/) 
programming language. Eco compiles Elm to native x86_64 and Apple Silicon (arm64) binaries via MLIR
and LLVM. The compiler front-end is itself written in Elm. There is a C++ backend 
for the MLIR and LLVM portion.

## Status

The overall status of the 0.2.0 release is alpha, reflecting the immaturity of 
the code at this time. There will be bugs (please find some!), possible ever 
severe ones. The bundled kernel IO code is an internal compile API exposed for
convenience; experiment with it but don't get too comfortable and don't rely
on it. A more complete set of IO APIs will follow and replace this API.

The full pipeline works today: Elm source compiles through a typed AST,
whole-program monomorphisation and optimisation, a custom MLIR dialect, and
LLVM down to native binaries (AOT) or JIT execution, backed by a
generational garbage collector and effect-manager runtime. Linux x86_64,
macOS arm64 (Apple Silicon) and Windows x86_64 are all supported — see
[docs/building.md](docs/building.md),
[docs/building-macos.md](docs/building-macos.md) and
[docs/building-windows.md](docs/building-windows.md).

The compiler is capable of building itself, which is a complex ~240K LOC 
program, which goes along way towards proving the implementation is real-world
capable.

## Documentation

- [Getting Started](docs/getting-started.md) - Getting started with the release bundle.
- [Building](docs/building.md) — Docker images, distribution bundles, the dev
  environment, CMake presets, and building on a Linux host.
- [Building on macOS](docs/building-macos.md) — Apple Silicon native build:
  Xcode CLT, brew deps, mac presets, AOT bundle.
- [Building on Windows](docs/building-windows.md) — Windows x86_64 native build:
  MSVC Build Tools, clang-cl, win presets, `eco.exe` bundle.
- [Testing](docs/testing.md) — the elm-test, end-to-end, and stress suites.
- [Bootstrap](docs/bootstrap.md) — the 9-stage self-compilation pipeline.
- [Build targets](docs/build-targets.md) — reference for every CMake target.
- [Options and flags](docs/options.md) — every CLI flag, environment variable,
  `eco-config.json` key, heap/GC setting and CMake option, with defaults.
- [JVM backend](docs/jvm-backend.md) — running elm/core programs on a JVM with
  `eco-jvmc`: building, compiling one program by hand, and the `jvm-e2e` gate.

## Getting Started

Dowload a Release from [eco-compiler Github repo](https://github.com/eco-lang/eco-compiler), 
then follow the getting started instructions.

See [docs/getting-started.md](docs/getting-started.md).

## Development Environment

The recommended path is the Docker dev image, which bundles LLVM/MLIR, the C++
toolchain, and the Elm tooling. eco builds against the llvm-project commit that
Modular MAX pins, and against that MAX; both versions live in
[`deps/versions.env`](deps/versions.env) (`scripts/deps.sh show` prints them).
Build the images (the LLVM image is pulled prebuilt from GHCR), then build and
test:

```bash
# Pull the pinned LLVM/MLIR and build the dev images (see docs/building.md).
local-dev/build-images.sh

# Configure and run the full build + test suite inside the image.
docker run --rm -v "$PWD":/work eco-dev bash -c \
  "cmake --preset build && cmake --build build --target full"
```

The configure step also installs the pinned [Modular MAX](https://www.modular.com/max)
(with uv, from PyPI) on Linux glibc and macOS arm64, for eco's tensor work. eco
loads it only when used and never ships it; MAX comes under its own licence,
and eco turns MAX's telemetry off unless `MODULAR_TELEMETRY_ENABLED` is set.

Once the compiler is bootstrapped, compile and run an Elm program with the
unified `eco` binary — a drop-in replacement for `elm make`:

```bash
cd examples
eco make src/Hello.elm --output=hello   # → native ELF executable
./hello                                  # → Hello World!
eco run src/Hello.elm                    # compile and run in memory, no executable
```

## Acknowledgements and Lineage

The Eco compiler frontend is forked from
[Guida](https://github.com/guida-lang/compiler), an Elm compiler port. Guida is
itself a port of the original [Elm compiler](https://github.com/elm/compiler)
by Evan Czaplicki.
