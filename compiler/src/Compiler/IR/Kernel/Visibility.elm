module Compiler.IR.Kernel.Visibility exposing
    ( TypeRef, KernelUse(..)
    , kernelOwned, isKernelOwned, checkedSafe
    , kernelUse, unlistedKernels, kernelMaybes, managerUses, fixedTypes
    , opaqueTypes, functionBearingTypes
    )

{-| A pass may change how a custom type is represented only if no kernel depends
on how its values are represented. The compiler cannot see into a kernel, so
this module records, by hand, which types kernels depend on.

Two kinds of table hold this. Some are about types:

  - `kernelOwned` lists types whose representation never changes, in any
    program. A `Maybe` of one never becomes nullable either, because a kernel
    may choose the word its value is, and that can be the empty constant that
    would stand for `Nothing`.
  - `checkedSafe` lists types that a script reports as ones a kernel might
    build, but that need no place in `kernelOwned`, each with the reason.
  - `opaqueTypes` and `functionBearingTypes` list types whose values must not be
    read by the type's declaration. That is a separate question from ownership:
    `Dict` is kernel-owned and is not opaque.
  - `fixedTypes` lists the other types that keep the ordinary form because C++
    builds or reads them, although Elm code makes values of them too.

The others are about code:

  - `kernelUse` says what each kernel function does with custom values.
  - `managerUses` lists, for an effect manager, types it reads or builds.

Which types must be left alone follows from the first kind alone, in
`Compiler.MonoOpt.KernelVisible.isFixed`, and does not depend on what a program
uses. The tables about code say what the first kind must hold. A program that uses a
kernel or a manager without an entry is a compile error, because nobody has said
which of its types are safe.

A forgotten entry must not go unnoticed, so every build of the compiler runs
test/scripts/check-kernel-visibility.py. It compares the tables with the Elm
source of the packages that can have kernels, and fails when a kernel function
or an effect manager has no entry, or names a type that is in no list of the first
kind. `kernelMaybes` is there for that script. It cannot tell whether an entry is true:
only reading the C++ can.

The `.cpp` files named in the comments are native C++ sources.

@docs TypeRef, KernelUse
@docs kernelOwned, isKernelOwned, checkedSafe
@docs kernelUse, unlistedKernels, kernelMaybes, managerUses, fixedTypes
@docs opaqueTypes, functionBearingTypes

-}

import Dict exposing (Dict)
import Set exposing (Set)


{-| The name of a custom type: its home module, as
`ModuleName.toComparableCanonical` writes it (`"elm/core:Platform"`), then the
type's own name.
-}
type alias TypeRef =
    ( String, String )


{-| What a kernel function does with custom values.

`Transparent` means it depends on the representation of no custom type that a
pass could change. It may still build a kernel-owned one, such as a `Task`, move
custom values, or walk them generically as a comparison does.

`Inspects` lists types it builds or looks inside. The list can leave out a
kernel-owned type: `Stream.read` returns a `Task`, but lists only `Bytes`.

-}
type KernelUse
    = Transparent
    | Inspects (List TypeRef)


{-| The types whose values must not be taken apart by following the type's
declaration. For most, the declaration is a dummy, such as
`type Decoder a = Decoder`, that says nothing about the values. The type table
flags them as opaque, so `Dynamic.inspect` gives `SOpaque` for such a value and
`Json.Auto` writes a sentinel in its place.

Being kernel-owned does not put a type here: `Dict` and `Time.Posix`, whose
values match their declarations, are absent. So are `Bytes` and
`Json.Encode.Value`, which the type table recognises as builtins.

-}
opaqueTypes : Set TypeRef
opaqueTypes =
    Set.union functionBearingTypes <|
        Set.fromList
            [ ( "elm/core:Platform", "ProcessId" )
            , ( "elm/core:Elm.JsArray", "JsArray" )
            , ( "elm/regex:Regex", "Regex" )
            , ( "elm/browser:Browser.Navigation", "Key" )
            , ( "elm/file:File", "File" )
            , ( "elm/http:Http", "Body" )
            , ( "elm/http:Http", "Part" )
            , ( "elm/http:Http", "Header" )
            , ( "eco/system:SeqDict", "SeqDict" )
            , ( "eco/system:JsArray", "JsArray" )
            , ( "eco/system:FileSystem.Handle", "Handle" )
            , ( "eco/system:Http.Server", "Server" )

            -- A tensor object, built and read by the kernel (TensorExports.cpp).
            , ( "eco/experimental:Tensor", "Tensor" )

            -- Tensors of Floats, built and read by
            -- elm-explorations-kernel/src/linear-algebra/MJSExports.cpp.
            , ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" )
            , ( "elm-explorations/linear-algebra:Math.Vector2", "Vec2" )
            , ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" )
            , ( "elm-explorations/linear-algebra:Math.Vector4", "Vec4" )

            -- Dummy declarations: `Bigger` and `Smaller` are only type arguments of `Resize`, and no
            -- value of `Texture` exists natively or on the JVM, where loading one fails
            -- (TextureExports.cpp).
            , ( "elm-explorations/webgl:WebGL.Texture", "Bigger" )
            , ( "elm-explorations/webgl:WebGL.Texture", "Smaller" )
            , ( "elm-explorations/webgl:WebGL.Texture", "Texture" )
            ]


{-| The `opaqueTypes` that a check for whether a type contains a function must
treat as containing one. A `Cmd`, for example, can hold taggers, and its
declaration does not show it.
-}
functionBearingTypes : Set TypeRef
functionBearingTypes =
    Set.fromList
        [ ( "elm/core:Platform.Cmd", "Cmd" )
        , ( "elm/core:Platform.Sub", "Sub" )
        , ( "elm/core:Platform", "Task" )
        , ( "elm/core:Platform", "Router" )
        , ( "elm/core:Platform", "Program" )
        , ( "elm/json:Json.Decode", "Decoder" )
        , ( "elm/bytes:Bytes.Decode", "Decoder" )
        , ( "elm/virtual-dom:VirtualDom", "Node" )
        , ( "elm/virtual-dom:VirtualDom", "Attribute" )
        , ( "elm/http:Http", "Expect" )
        , ( "elm/http:Http", "Resolver" )
        , ( "eco/system:Http.Stream", "Expect" )
        , ( "eco/system:Http.Stream", "Resolver" )
        , ( "eco/system:Html.Dom", "Handler" )
        , ( "eco/system:Html.Dom", "Tagger" )
        -- WebGLExports.cpp builds an Entity of its settings, shaders, mesh and uniforms, and the
        -- uniforms are of any type. A Shader holds only its source and the names of its attributes
        -- and uniforms.
        , ( "elm-explorations/webgl:WebGL", "Entity" )
        , ( "elm-explorations/webgl:WebGL", "Shader" )

        -- An Operation is the `() -> a` closure itself (BenchmarkExports.cpp, Benchmark.java).
        , ( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" )
        ]


{-| Returns whether the type `home`.`name` is in `kernelOwned`.
-}
isKernelOwned : String -> String -> Bool
isKernelOwned home name =
    Set.member ( home, name ) kernelOwned


{-| The types whose representation never changes. Among them are types whose
values a kernel builds or reads, and types that compiler or kernel code
recognises by name or by a reserved constructor tag.

Every type with one constructor that `scripts/check-kernel-opaque.py` finds, in
a module that imports a kernel module, is either here or in `checkedSafe`.

-}
kernelOwned : Set TypeRef
kernelOwned =
    Set.fromList
        [ -- Byte fusion (GenerateMlir/BytesFusion/Reify.elm) recognises its constructor by name, and a
          -- decode that is not fused reads its field 0 (GenerateMlir/Expr.elm).
          ( "elm/bytes:Bytes.Decode", "Decoder" )

        -- JsonExports.cpp builds Arrays, and RuntimeExports.cpp prints them.
        , ( "elm/core:Array", "Array" )

        -- A Dict node and a SeqDict have reserved constructor tags (IR/Runtime/CtorTag.elm), by which
        -- Utils.cpp and ValueHash.cpp recognise them; HttpExports.cpp also builds Dict nodes.
        , ( "elm/core:Dict", "Dict" )
        , ( "eco/system:SeqDict", "SeqDict" )

        -- SeqDict's trie types are not here: the C++ that walks a trie accepts a `Slot` that is a
        -- tagged word and a `Maybe (Entry k v)` that is nullable as well as the plain forms.
        -- Among the rest are dummy declarations of values kernels make, and types kernels build or
        -- read.
        , ( "eco/system:ChildProcess", "MyCmd" )
        , ( "eco/system:FileSystem", "Event" )
        , ( "eco/system:FileSystem", "MySub" )
        , ( "eco/system:FileSystem.Handle", "Handle" )
        , ( "eco/system:FileSystem.Handle", "ReadAccess" )
        , ( "eco/system:FileSystem.Handle", "WriteAccess" )

        -- DynamicExports.cpp builds and reads a Dynamic. It also builds a Witness, as a Custom
        -- holding one unboxed Int, which Elm code reads.
        , ( "eco/experimental:Dynamic.Internal", "Dynamic" )
        , ( "eco/experimental:Dynamic.Internal", "Witness" )

        -- A tensor object, built and read by the kernel (TensorExports.cpp).
        , ( "eco/experimental:Tensor", "Tensor" )

        -- FNVExports.cpp builds and reads a Hashed, which ValueHash.cpp, Utils.cpp and
        -- RuntimeExports.cpp also recognise.
        , ( "eco/system:Hash", "Hashed" )
        , ( "eco/system:Html.Dom", "Handler" )
        , ( "eco/system:Html.Dom", "Tagger" )
        , ( "eco/system:Http.Server", "Error" )
        , ( "eco/system:Http.Server", "Event" )
        , ( "eco/system:Http.Server", "MyCmd" )
        , ( "eco/system:Http.Server", "MySub" )
        , ( "eco/system:Http.Server", "Server" )
        , ( "eco/system:Http.Stream", "Expect" )
        , ( "eco/system:Http.Stream", "Resolver" )
        , ( "eco/system:JsArray", "JsArray" )
        , ( "eco/system:Socket", "Event" )
        , ( "eco/system:Socket", "MySub" )
        , ( "eco/system:Socket.Udp", "Event" )
        , ( "eco/system:Socket.Udp", "MySub" )
        , ( "eco/system:System", "MyCmd" )
        , ( "eco/system:Terminal", "Event" )
        , ( "eco/system:Terminal", "MySub" )
        , ( "eco/system:WebSocket", "Streamed" )
        , ( "eco/system:WebSocket", "Whole" )

        -- An Operation is the `() -> a` closure itself (BenchmarkExports.cpp, Benchmark.java).
        , ( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" )

        -- Tensors of Floats, built and read by
        -- elm-explorations-kernel/src/linear-algebra/MJSExports.cpp.
        , ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" )
        , ( "elm-explorations/linear-algebra:Math.Vector2", "Vec2" )
        , ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" )
        , ( "elm-explorations/linear-algebra:Math.Vector4", "Vec4" )

        -- WebGLExports.cpp builds both, with fields their declarations do not show.
        , ( "elm-explorations/webgl:WebGL", "Entity" )
        , ( "elm-explorations/webgl:WebGL", "Shader" )
        , ( "elm-explorations/webgl:WebGL.Texture", "Bigger" )

        -- TextureExports.cpp builds LoadError.
        , ( "elm-explorations/webgl:WebGL.Texture", "Error" )
        , ( "elm-explorations/webgl:WebGL.Texture", "Resize" )
        , ( "elm-explorations/webgl:WebGL.Texture", "Smaller" )
        , ( "elm-explorations/webgl:WebGL.Texture", "Texture" )
        , ( "elm-explorations/webgl:WebGL.Texture", "Wrap" )

        -- BrowserExports.cpp builds NotFound.
        , ( "elm/browser:Browser.Dom", "Error" )
        , ( "elm/browser:Browser.Events", "MySub" )
        , ( "elm/browser:Browser.Navigation", "Key" )
        , ( "elm/browser:Debugger.Main", "Popout" )
        , ( "elm/bytes:Bytes", "Bytes" )
        , ( "elm/core:Elm.JsArray", "JsArray" )
        , ( "elm/core:Platform", "ProcessId" )
        , ( "elm/core:Platform", "Program" )
        , ( "elm/core:Platform", "Router" )
        , ( "elm/core:Platform", "Task" )
        , ( "elm/core:Platform.Cmd", "Cmd" )
        , ( "elm/core:Platform.Sub", "Sub" )

        -- TaskEffectManager.cpp reads and rebuilds Perform.
        , ( "elm/core:Task", "MyCmd" )
        , ( "elm/file:File", "File" )
        , ( "elm/http:Http", "Body" )
        , ( "elm/http:Http", "Expect" )
        , ( "elm/http:Http", "Header" )
        , ( "elm/http:Http", "MySub" )
        , ( "elm/http:Http", "Part" )
        , ( "elm/http:Http", "Resolver" )
        , ( "elm/json:Json.Decode", "Decoder" )
        , ( "elm/json:Json.Encode", "Value" )
        , ( "elm/regex:Regex", "Regex" )

        -- TimeEffectManager.cpp reads and rebuilds MySub and builds Posix; TimeExports.cpp builds Zone.
        , ( "elm/time:Time", "MySub" )
        , ( "elm/time:Time", "Posix" )
        , ( "elm/time:Time", "Zone" )
        , ( "elm/virtual-dom:VirtualDom", "Attribute" )
        , ( "elm/virtual-dom:VirtualDom", "Node" )
        ]


{-| The types that `scripts/check-kernel-opaque.py` finds but that need no place
in `kernelOwned`, each with the reason. The script looks for types with one
constructor, declared in a module that imports a kernel module.
-}
checkedSafe : List ( TypeRef, String )
checkedSafe =
    [ ( ( "elm/core:Basics", "Int" ), "primitive" )
    , ( ( "elm/core:Basics", "Float" ), "primitive" )
    , ( ( "elm/core:Basics", "Never" ), "uninhabited" )
    , ( ( "elm/core:Char", "Char" ), "primitive" )
    , ( ( "elm/core:String", "String" ), "primitive" )
    , ( ( "elm/parser:Parser.Advanced", "Parser" ), "Elm.Kernel.Parser takes and returns strings, ints and tuples only (ParserExports.cpp)" )
    , ( ( "elm/parser:Parser.Advanced", "Token" ), "built and read by Elm code only" )
    , ( ( "eco/kernel:Eco.MVar", "MVar" ), "MVarExports.cpp:30 takes the raw Int id; Elm code wraps it" )
    , ( ( "eco/experimental:Dynamic.Internal", "Type" ), "built and read by Elm code only; DynamicExports.cpp takes and returns its Int id" )
    , ( ( "elm-explorations/test:Test.Html.Internal.Inert", "Node" ), "built and read by Elm code only; HtmlAsJsonExports.cpp reads the VirtualDom Node it wraps, never the wrapper" )
    , ( ( "elm-explorations/test:Test.Runner", "Runnable" ), "built and read by Elm code only; TestExports.cpp's runThunk takes the thunk inside it" )
    , ( ( "elm-explorations/test:Test.Runner", "Simplifiable" ), "built and read by Elm code only" )
    , ( ( "eco/test:Eco.Test.Worker", "Msg" ), "built and read by Elm code only; TestRunnerExports.cpp takes and returns Ints, Floats, Strings and tuples" )
    ]


{-| What each kernel function does with custom values, by home and name. The key
leaves out whether the kernel is `Elm` or `Eco`, so two functions that differ
only in that would share an entry.

The compiler only asks whether a kernel function has an entry
(`Compiler.MonoOpt.KernelVisible.unknownNative`). What the entry says is for
test/scripts/check-kernel-visibility.py. The functions left out on purpose are in
`unlistedKernels`.

-}
kernelUse : Dict ( String, String ) KernelUse
kernelUse =
    Dict.fromList
        (List.concatMap (\( home, names ) -> List.map (\n -> ( ( home, n ), Transparent )) names) transparentKernels
            ++ List.concat inspectingKernels
            ++ browserProgramKernels
        )


{-| The kernel functions that are `Transparent`, by home.
-}
transparentKernels : List ( String, List String )
transparentKernels =
    [ -- Basics: elm-kernel/src/core/BasicsExports.cpp
      ( "Basics", [ "acos", "add", "and", "asin", "atan", "atan2", "ceiling", "cos", "e", "fdiv", "floor", "idiv", "isInfinite", "isNaN", "log", "modBy", "mul", "not", "or", "pi", "pow", "remainderBy", "round", "sin", "sqrt", "sub", "tan", "toFloat", "truncate", "xor" ] )
    , -- Bitmap: system-kernel/src/eco-system/Bitmap/BitmapExports.cpp
      ( "Bitmap", [ "index", "popCount32" ] )
    , -- Bitwise: elm-kernel/src/core/BitwiseExports.cpp
      ( "Bitwise", [ "and", "complement", "or", "shiftLeftBy", "shiftRightBy", "shiftRightZfBy", "xor" ] )
    , -- Browser: elm-kernel/src/browser/BrowserExports.cpp
      ( "Browser", [ "decodeEvent", "doc", "getViewport", "go", "load", "now", "on", "pushUrl", "rAF", "reload", "replaceUrl", "setViewport", "visibilityInfo", "window", "withWindow" ] )
    , -- Bytes: elm-kernel/src/bytes/BytesExports.cpp
      ( "Bytes", [ "decodeFailure", "getStringWidth" ] )
    , -- Char: elm-kernel/src/core/CharExports.cpp
      ( "Char", [ "fromCode", "toCode", "toLocaleLower", "toLocaleUpper", "toLower", "toUpper" ] )
    , -- Crash: eco-kernel/src/eco-kernel/CrashExports.cpp
      -- Reads only the message.
      ( "Crash", [ "crash" ] )
    , -- Debug: elm-kernel/src/core/DebugExports.cpp
      -- `log` and `toString` print by the type table, which describes the representation each type
      -- has, or without type information; `todo` reads only its message.
      ( "Debug", [ "log", "toString", "todo" ] )
    , -- Debugger: elm-kernel/src/browser/BrowserExports.cpp
      ( "Debugger", [ "download", "init", "isOpen", "messageToString", "open", "scroll", "upload" ] )
    , -- FNV: system-kernel/src/eco-system/FNV/FNVExports.cpp
      ( "FNV", [ "hash" ] )
    , -- Dynamic: experimental-kernel/src/eco-experimental/Dynamic/DynamicExports.cpp
      -- These take and return only Ints, Strings, a Bool, and Lists of Ints or of Strings.
      ( "Dynamic", [ "isSupported", "typeKind", "typeName", "typeArgs", "fieldNames", "fieldTypes", "ctorNames", "ctorArgs", "functionArgs" ] )
    , -- SeqDictTrie: system-kernel/src/eco-system/SeqDictTrie/SeqDictTrieExports.cpp
      -- Copies a SeqDict's trie. It reads every representation of `Slot` and `Maybe (Entry k v)`, and
      -- builds slots in the form of the sample slot it is passed.
      ( "SeqDictTrie", [ "remap" ] )
    , -- File: elm-kernel/src/file/FileExports.cpp
      ( "File", [ "decoder", "download", "downloadUrl", "lastModified", "makeBytesSafeForInternetExplorer", "mime", "name", "size", "toBytes", "toString", "toUrl", "uploadOne", "uploadOneOrMore" ] )
    , -- FileSystem: system-kernel/src/eco-system/FileSystem/FileSystemExports.cpp
      ( "FileSystem", [ "access", "chmod", "chown", "close", "copyFile", "currentWorkingDirectory", "devNull", "fchmod", "fchown", "fdatasync", "fstat", "fsync", "ftruncate", "futimes", "homeDirectory", "link", "listDirectory", "makeDirectory", "makeTempDirectory", "open", "readFileStream", "readLink", "realpath", "remove", "rename", "stat", "symlink", "tmpDirectory", "truncate", "unlink", "utimes", "writeFileStream" ] )
    , -- GC: eco-kernel/src/eco-kernel/GCExports.cpp
      ( "GC", [ "majorGC", "minorGC" ] )
    , -- HtmlAsJson: elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp
      -- `eventHandler` returns its argument, and `taggerFunction` applies the tagger to its argument.
      ( "HtmlAsJson", [ "eventHandler", "taggerFunction" ] )
    , -- Hash: eco-kernel/src/eco-kernel/HashExports.cpp
      ( "Hash", [ "bytes128", "executableHash", "string64", "stringWithSeed" ] )
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      ( "Http", [ "bytesToBlob", "toDataView", "toFormData" ] )
    , -- HttpServer: system-kernel/src/eco-system/HttpServer/HttpServerExports.cpp
      ( "HttpServer", [ "closeServer", "createServer", "takeUpgrade" ] )
    , -- List: elm-kernel/src/core/ListExports.cpp
      -- `append`, `concat`, `drop`, `reverse` and `take` are not named in elm/core.
      ( "List", [ "append", "concat", "cons", "drop", "fromArray", "map2", "map3", "map4", "map5", "reverse", "sortBy", "take", "toArray" ] )
    , -- MVar: eco-kernel/src/eco-kernel/MVarExports.cpp
      -- `put` keeps the value outside the heap without looking inside it, and `read` and `take` hand it
      -- back in a Task.
      ( "MVar", [ "drop", "new", "put", "read", "take" ] )
    , -- NativeDriver: eco-kernel/src/eco-kernel/NativeDriverExports.cpp
      ( "NativeDriver", [ "lowerAndLink", "lowerToJar", "processId", "runJit", "runSupported" ] )
    , -- Platform: elm-kernel/src/core/PlatformExports.cpp
      -- `leaf`, which only the code of a port calls, keeps the payload as it is. The runtime and the host
      -- read and build payloads by the description of their type, in whatever form the type has.
      ( "Platform", [ "leaf" ] )
    , -- Parser: elm-kernel/src/parser/ParserExports.cpp
      ( "Parser", [ "chompBase10", "consumeBase", "consumeBase16", "findSubString", "isAsciiCode", "isSubChar", "isSubString" ] )
    , -- Regex: elm-kernel/src/regex/RegexExports.cpp
      ( "Regex", [ "infinity" ] )
    , -- Socket: system-kernel/src/eco-system/Socket/SocketExports.cpp, system-kernel/src/eco-system/Socket/UdpExports.cpp
      ( "Socket", [ "accept", "close", "closeListener", "lookup", "peerCredentials", "reset", "setKeepAlive", "setNoDelay", "tcpConnect", "tcpListen", "udpBind", "udpClose", "udpMembership", "unixConnect", "unixListen" ] )
    , -- Stream: system-kernel/src/eco-system/Stream/StreamExports.cpp
      ( "Stream", [ "compressor", "custom", "decompressor", "identity", "textDecoder", "textEncoder" ] )
    , -- String: elm-kernel/src/core/StringExports.cpp
      ( "String", [ "all", "any", "append", "cons", "contains", "endsWith", "filter", "foldl", "foldr", "fromList", "fromNumber", "indexes", "join", "length", "lines", "map", "reverse", "slice", "split", "startsWith", "toLower", "toUpper", "trim", "trimLeft", "trimRight", "words" ] )
    , -- System: system-kernel/src/eco-system/System/SystemExports.cpp
      ( "System", [ "environment", "environmentNow", "exitWithCode", "getEnvironmentVariables", "rearmEmptyEventLoop", "setExitCode" ] )
    , -- Terminal: system-kernel/src/eco-system/Terminal/TerminalExports.cpp
      ( "Terminal", [ "isTerminal", "setStdInRawMode", "setTitle" ] )
    , -- Tls: system-kernel/src/eco-system/Tls/TlsExports.cpp
      ( "Tls", [ "connect", "listen" ] )
    , -- Url: elm-kernel/src/url/UrlExports.cpp
      ( "Url", [ "percentEncode" ] )
    , -- Utils: elm-kernel/src/core/UtilsExports.cpp
      -- The comparisons walk values generically, which works for any representation as long as both
      -- operands have the same one. No Elm source names `cmp3`: the compiler calls it for comparisons.
      ( "Utils", [ "append", "cmp3", "ge", "gt", "le", "lt" ] )
    , -- VirtualDom: elm-kernel/src/virtual-dom/VirtualDomExports.cpp
      ( "VirtualDom", [ "lazy", "lazy2", "lazy3", "lazy4", "lazy5", "lazy6", "lazy7", "lazy8", "noInnerHtmlOrFormAction", "noJavaScriptOrHtmlUri", "noJavaScriptUri", "noOnOrFormAction", "noScript" ] )
    , -- WebGL: elm-explorations-kernel/src/webgl/WebGLExports.cpp
      -- Natively and on the JVM nothing is rendered, and these ignore their arguments and return unit.
      ( "WebGL", [ "enableAlpha", "enableAntialias", "enableBlend", "enableClearColor", "enableColorMask", "enableCullFace", "enableDepth", "enableDepthTest", "enablePolygonOffset", "enablePreserveDrawingBuffer", "enableSampleAlphaToCoverage", "enableSampleCoverage", "enableScissor", "enableStencil", "enableStencilTest" ] )
    , -- Texture: elm-explorations-kernel/src/webgl/TextureExports.cpp
      -- Natively and on the JVM `size` ends the program, and no `Texture` exists there to call it with.
      ( "Texture", [ "size" ] )
    , -- WebSocket: system-kernel/src/eco-system/WebSocket/WebSocketExports.cpp
      ( "WebSocket", [ "abandon", "acceptFor", "close", "closed", "dial", "handshakeKey", "openOutgoing", "ping", "readUpgrade", "reject" ] )
    ]


{-| The entries of the kernel functions that are `Inspects`, apart from those in
`browserProgramKernels`. Each list holds functions of one home with the same
types.
-}
inspectingKernels : List (List ( ( String, String ), KernelUse ))
inspectingKernels =
    [ -- Browser: elm-kernel/src/browser/BrowserExports.cpp
      List.map (\n -> ( ( "Browser", n ), Inspects [ ( "elm/browser:Browser.Dom", "Error" ), ( "elm/core:Platform", "Task" ) ] )) [ "call", "getElement", "getViewportOf", "setViewportOf" ]
    , -- Bytes: elm-kernel/src/bytes/BytesExports.cpp
      List.map (\n -> ( ( "Bytes", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "read_bytes", "read_f32", "read_f64", "read_i16", "read_i32", "read_i8", "read_string", "read_u16", "read_u32", "read_u8", "width" ]
    , -- Bytes: elm-kernel/src/bytes/BytesExports.cpp
      List.map (\n -> ( ( "Bytes", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ), ( "elm/bytes:Bytes", "Endianness" ), ( "elm/bytes:Bytes.Encode", "Encoder" ) ] )) [ "encode" ]
    , -- Bytes: elm-kernel/src/bytes/BytesExports.cpp
      List.map (\n -> ( ( "Bytes", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "decode" ]
    , -- Bytes: elm-kernel/src/bytes/BytesExports.cpp
      List.map (\n -> ( ( "Bytes", n ), Inspects [ ( "elm/core:Platform", "Task" ) ] )) [ "getHostEndianness" ]
    , -- ChildProcess: system-kernel/src/eco-system/ChildProcess/ChildProcessExports.cpp
      List.map (\n -> ( ( "ChildProcess", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "run" ]
    , -- Dom: system-kernel/src/eco-system/Dom/DomExports.cpp
      List.map (\n -> ( ( "Dom", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ) ] )) [ "fromAttribute" ]
    , -- Dom: system-kernel/src/eco-system/Dom/DomExports.cpp
      List.map (\n -> ( ( "Dom", n ), Inspects [ ( "eco/system:Html.Dom", "Node" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "fromNode" ]
    , -- Dom: system-kernel/src/eco-system/Dom/DomExports.cpp
      List.map (\n -> ( ( "Dom", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ), ( "elm/json:Json.Encode", "Value" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "toString" ]
    , -- FileSystem: system-kernel/src/eco-system/FileSystem/FileSystemExports.cpp
      List.map (\n -> ( ( "FileSystem", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "appendFile", "readFile", "readFromOffset", "writeFile", "writeFromOffset" ]
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      List.map (\n -> ( ( "Http", n ), Inspects [ ( "elm/core:Dict", "Dict" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/core:Platform", "Task" ), ( "elm/http:Http", "Body" ), ( "elm/http:Http", "Expect" ), ( "elm/http:Http", "Header" ), ( "elm/http:Http", "Part" ), ( "elm/http:Http", "Progress" ), ( "elm/http:Http", "Resolver" ), ( "elm/http:Http", "Response" ) ] )) [ "toTask" ]
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      List.map (\n -> ( ( "Http", n ), Inspects [ ( "elm/http:Http", "Body" ) ] )) [ "emptyBody" ]
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      List.map (\n -> ( ( "Http", n ), Inspects [ ( "elm/http:Http", "Body" ), ( "elm/http:Http", "Part" ) ] )) [ "pair" ]
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      List.map (\n -> ( ( "Http", n ), Inspects [ ( "elm/http:Http", "Expect" ) ] )) [ "mapExpect" ]
    , -- Http: elm-kernel/src/http/HttpExports.cpp
      List.map (\n -> ( ( "Http", n ), Inspects [ ( "elm/http:Http", "Expect" ), ( "elm/http:Http", "Resolver" ), ( "elm/http:Http", "Response" ) ] )) [ "expect" ]
    , -- HttpServer: system-kernel/src/eco-system/HttpServer/HttpServerExports.cpp
      List.map (\n -> ( ( "HttpServer", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "eco/system:Html.Dom", "Node" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/json:Json.Encode", "Value" ) ] )) [ "respondHtml" ]
    , -- HttpServer: system-kernel/src/eco-system/HttpServer/HttpServerExports.cpp
      List.map (\n -> ( ( "HttpServer", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "respond" ]
    , -- HttpServer: system-kernel/src/eco-system/HttpServer/HttpServerExports.cpp
      List.map (\n -> ( ( "HttpServer", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "createServerWith" ]
    , -- HttpStream: system-kernel/src/eco-system/HttpStream/HttpStreamExports.cpp
      List.map (\n -> ( ( "HttpStream", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ), ( "elm/http:Http", "Header" ) ] )) [ "send" ]
    , -- JsArray: elm-kernel/src/core/JsArrayExports.cpp
      -- eco/system's JsArray module calls the same kernel on its own array type. Only that module uses
      -- `unsafeInsert` and `removeIndex`.
      List.map (\n -> ( ( "JsArray", n ), Inspects [ ( "elm/core:Elm.JsArray", "JsArray" ), ( "eco/system:JsArray", "JsArray" ) ] )) [ "appendN", "empty", "foldl", "foldr", "indexedMap", "initialize", "initializeFromList", "length", "map", "push", "removeIndex", "singleton", "slice", "unsafeGet", "unsafeInsert", "unsafeSet" ]
    , -- Dynamic: experimental-kernel/src/eco-experimental/Dynamic/DynamicExports.cpp
      -- These build and read a Dynamic. The value in it is read by the type table, in whatever
      -- representation its type has.
      List.map (\n -> ( ( "Dynamic", n ), Inspects [ ( "eco/experimental:Dynamic.Internal", "Dynamic" ) ] )) [ "from", "unsafeValue", "typeIdOf", "children", "childAt", "fieldIndex", "ctorNameOf", "toString" ]
    , -- Dynamic: `witnessFor` builds a Witness, which holds only a type id. It handles no value of the
      -- witnessed type, so that type is not constrained.
      List.map (\n -> ( ( "Dynamic", n ), Inspects [ ( "eco/experimental:Dynamic.Internal", "Witness" ) ] )) [ "witnessFor" ]
    , -- JsonAuto: experimental-kernel/src/eco-experimental/JsonAuto/JsonAutoExports.cpp
      -- `fromDynamic` reads a Dynamic and builds a Json.Encode.Value. The value in the Dynamic is
      -- read by the type table, in whatever representation its type has.
      List.map (\n -> ( ( "JsonAuto", n ), Inspects [ ( "eco/experimental:Dynamic.Internal", "Dynamic" ), ( "elm/json:Json.Encode", "Value" ) ] )) [ "fromDynamic" ]
    , -- JsonAuto: experimental-kernel/src/eco-experimental/JsonAuto/JsonAutoExports.cpp
      -- `decoder` builds a Decoder that holds only a type id.
      List.map (\n -> ( ( "JsonAuto", n ), Inspects [ ( "elm/json:Json.Decode", "Decoder" ) ] )) [ "decoder" ]
    , -- Tensor: experimental-kernel/src/eco-experimental/Tensor/TensorExports.cpp
      -- These build and read tensors.
      List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ) ] )) [ "add", "argmax", "cast", "concat", "div", "dot", "dtype", "fill", "fromIntList", "fromList", "getFlat", "map", "matmul", "max", "mean", "mul", "outer", "range", "reshape", "shape", "size", "slice", "sub", "sum", "toIntList", "toList", "transpose" ]
    , -- TensorMax: spikes/tensor-max/native/TensorMaxExports.cpp
      -- `run` reads a list of tensors and builds a Task of a new one, or of an ( Int, String ).
      List.map (\n -> ( ( "TensorMax", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ) ] )) [ "run" ]
    , -- Tensor: these copy a tensor's elements into a new Bytes, or those of a Bytes into a new tensor.
      List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "fromBytes", "toBytes" ]
    , -- Tensor: `inverse` builds Just of a new tensor, or Nothing.
      List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm/core:Maybe", "Maybe" ) ] )) [ "inverse" ]
    , -- Tensor: each conversion returns its argument, because linear-algebra's Vec2, Vec3, Vec4 and
      -- Mat4 are tensors themselves (MJSExports.cpp).
      List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm-explorations/linear-algebra:Math.Vector2", "Vec2" ) ] )) [ "fromVec2", "toVec2" ]
    , List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" ) ] )) [ "fromVec3", "toVec3" ]
    , List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm-explorations/linear-algebra:Math.Vector4", "Vec4" ) ] )) [ "fromVec4", "toVec4" ]
    , List.map (\n -> ( ( "Tensor", n ), Inspects [ ( "eco/experimental:Tensor", "Tensor" ), ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" ) ] )) [ "fromMat4", "toMat4" ]
    , -- Benchmark: elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp
      -- `operation` returns its argument as the Operation. `sample` builds a Task that applies one.
      List.map (\n -> ( ( "Benchmark", n ), Inspects [ ( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" ) ] )) [ "operation" ]
    , List.map (\n -> ( ( "Benchmark", n ), Inspects [ ( "elm-explorations/benchmark:Benchmark.LowLevel", "Operation" ), ( "elm/core:Platform", "Task" ) ] )) [ "sample" ]
    , -- Markdown: elm-explorations-kernel/src/markdown/MarkdownExports.cpp
      -- `toHtml` reads the Maybe in the options record, and builds nodes and attributes through the
      -- VirtualDom kernel, so it has the types of `VirtualDom.node` and `VirtualDom.attribute`.
      List.map (\n -> ( ( "Markdown", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "eco/system:Html.Dom", "Node" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "toHtml" ]
    , -- WebGL: elm-explorations-kernel/src/webgl/WebGLExports.cpp
      -- `shader` and `entity` each build a Custom of their arguments. Monomorphization makes the
      -- call of `shader`, for a `[glsl| |]` literal.
      List.map (\n -> ( ( "WebGL", n ), Inspects [ ( "elm-explorations/webgl:WebGL", "Shader" ) ] )) [ "shader" ]
    , List.map (\n -> ( ( "WebGL", n ), Inspects [ ( "elm-explorations/webgl:WebGL", "Entity" ) ] )) [ "entity" ]
    , -- WebGL: `toHtml` builds an empty canvas node with the given attributes through
      -- `VirtualDom.node`. It does not read the options or the entities.
      List.map (\n -> ( ( "WebGL", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "eco/system:Html.Dom", "Node" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "toHtml" ]
    , -- Texture: elm-explorations-kernel/src/webgl/TextureExports.cpp
      -- `load` builds a Task that fails with LoadError.
      List.map (\n -> ( ( "Texture", n ), Inspects [ ( "elm-explorations/webgl:WebGL.Texture", "Error" ), ( "elm/core:Platform", "Task" ) ] )) [ "load" ]
    , -- Test: elm-explorations-kernel/src/test/TestExports.cpp
      -- `runThunk` applies the thunk and builds `Ok` of its result. On the JVM (Test.java) it also
      -- builds `Err` of the message of a crash it caught.
      List.map (\n -> ( ( "Test", n ), Inspects [ ( "elm/core:Result", "Result" ) ] )) [ "runThunk" ]
    , -- FNV: system-kernel/src/eco-system/FNV/FNVExports.cpp
      -- These build and read a Hashed. The value in it is hashed and moved, for which any
      -- representation will do.
      List.map (\n -> ( ( "FNV", n ), Inspects [ ( "eco/system:Hash", "Hashed" ) ] )) [ "hashed", "value" ]
    , -- Json: elm-kernel/src/json/JsonExports.cpp
      List.map (\n -> ( ( "Json", n ), Inspects [ ( "elm/core:Array", "Array" ), ( "elm/core:Array", "Node" ), ( "elm/core:Elm.JsArray", "JsArray" ), ( "elm/core:Result", "Result" ), ( "elm/json:Json.Decode", "Decoder" ), ( "elm/json:Json.Decode", "Error" ), ( "elm/json:Json.Encode", "Value" ) ] )) [ "run", "runOnString" ]
    , -- Json: elm-kernel/src/json/JsonExports.cpp
      List.map (\n -> ( ( "Json", n ), Inspects [ ( "elm/json:Json.Decode", "Decoder" ) ] )) [ "andThen", "decodeArray", "decodeBool", "decodeField", "decodeFloat", "decodeIndex", "decodeInt", "decodeKeyValuePairs", "decodeList", "decodeNull", "decodeString", "decodeValue", "fail", "map1", "map2", "map3", "map4", "map5", "map6", "map7", "map8", "oneOf", "succeed" ]
    , -- Json: elm-kernel/src/json/JsonExports.cpp
      List.map (\n -> ( ( "Json", n ), Inspects [ ( "elm/json:Json.Encode", "Value" ) ] )) [ "addEntry", "addField", "emptyArray", "emptyObject", "encode", "encodeNull", "wrap" ]
    , -- HtmlAsJson: elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp
      -- These read nodes and attributes, and the Maybe that holds a node's namespace, and build
      -- Json.Encode.Values. The Handler of an event that has taggers is rebuilt around a mapped
      -- decoder.
      List.map (\n -> ( ( "HtmlAsJson", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "eco/system:Html.Dom", "Handler" ), ( "eco/system:Html.Dom", "Node" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/json:Json.Encode", "Value" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ), ( "elm/virtual-dom:VirtualDom", "Handler" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "attributeToJson", "toJson" ]
    , -- List: elm-kernel/src/core/ListExports.cpp
      List.map (\n -> ( ( "List", n ), Inspects [ ( "elm/core:Basics", "Order" ) ] )) [ "sortWith" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Vector2", "Vec2" ) ] )) [ "v2", "v2add", "v2direction", "v2distance", "v2distanceSquared", "v2dot", "v2fromRecord", "v2getX", "v2getY", "v2length", "v2lengthSquared", "v2negate", "v2normalize", "v2scale", "v2setX", "v2setY", "v2sub", "v2toRecord" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" ) ] )) [ "v3", "v3add", "v3cross", "v3direction", "v3distance", "v3distanceSquared", "v3dot", "v3fromRecord", "v3getX", "v3getY", "v3getZ", "v3length", "v3lengthSquared", "v3negate", "v3normalize", "v3scale", "v3setX", "v3setY", "v3setZ", "v3sub", "v3toRecord" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Vector4", "Vec4" ) ] )) [ "v4", "v4add", "v4direction", "v4distance", "v4distanceSquared", "v4dot", "v4fromRecord", "v4getW", "v4getX", "v4getY", "v4getZ", "v4length", "v4lengthSquared", "v4negate", "v4normalize", "v4scale", "v4setW", "v4setX", "v4setY", "v4setZ", "v4sub", "v4toRecord" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" ) ] )) [ "m4x4fromRecord", "m4x4identity", "m4x4inverseOrthonormal", "m4x4makeFrustum", "m4x4makeOrtho", "m4x4makeOrtho2D", "m4x4makePerspective", "m4x4makeScale3", "m4x4makeTranslate3", "m4x4mul", "m4x4mulAffine", "m4x4scale3", "m4x4toRecord", "m4x4translate3", "m4x4transpose" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" ), ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" ) ] )) [ "m4x4makeBasis", "m4x4makeLookAt", "m4x4makeRotate", "m4x4makeScale", "m4x4makeTranslate", "m4x4rotate", "m4x4scale", "m4x4translate", "v3mul4x4" ]
    , -- MJS: elm-explorations-kernel/src/linear-algebra/MJSExports.cpp
      -- `m4x4inverse` builds Just of a Mat4, or Nothing.
      List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ), ( "elm-explorations/linear-algebra:Math.Matrix4", "Mat4" ) ] )) [ "m4x4inverse" ]
    , -- NativeDriver: eco-kernel/src/eco-kernel/NativeDriverExports.cpp
      List.map (\n -> ( ( "NativeDriver", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "lowerAndLinkBytes" ]
    , -- Platform: elm-kernel/src/core/PlatformExports.cpp
      List.map (\n -> ( ( "Platform", n ), Inspects [ ( "elm/core:Platform", "Program" ), ( "elm/core:Platform.Cmd", "Cmd" ), ( "elm/core:Platform.Sub", "Sub" ), ( "elm/core:Result", "Result" ) ] )) [ "worker" ]
    , -- Platform: elm-kernel/src/core/PlatformExports.cpp
      List.map (\n -> ( ( "Platform", n ), Inspects [ ( "elm/core:Platform", "Router" ), ( "elm/core:Platform", "Task" ) ] )) [ "sendToApp", "sendToSelf" ]
    , -- Platform: elm-kernel/src/core/PlatformExports.cpp
      List.map (\n -> ( ( "Platform", n ), Inspects [ ( "elm/core:Platform.Cmd", "Cmd" ), ( "elm/core:Platform.Sub", "Sub" ) ] )) [ "batch", "map" ]
    , -- Process: elm-kernel/src/core/ProcessExports.cpp
      List.map (\n -> ( ( "Process", n ), Inspects [ ( "elm/core:Platform", "Task" ) ] )) [ "sleep" ]
    , -- Regex: elm-kernel/src/regex/RegexExports.cpp
      List.map (\n -> ( ( "Regex", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ), ( "elm/regex:Regex", "Regex" ) ] )) [ "findAtMost", "fromStringWith", "replaceAtMost" ]
    , -- Regex: elm-kernel/src/regex/RegexExports.cpp
      List.map (\n -> ( ( "Regex", n ), Inspects [ ( "elm/regex:Regex", "Regex" ) ] )) [ "contains", "never", "splitAtMost" ]
    , -- Scheduler: elm-kernel/src/core/SchedulerExports.cpp
      List.map (\n -> ( ( "Scheduler", n ), Inspects [ ( "elm/core:Platform", "ProcessId" ), ( "elm/core:Platform", "Task" ) ] )) [ "kill", "spawn" ]
    , -- Scheduler: elm-kernel/src/core/SchedulerExports.cpp
      List.map (\n -> ( ( "Scheduler", n ), Inspects [ ( "elm/core:Platform", "Task" ) ] )) [ "andThen", "fail", "onError", "succeed" ]
    , -- Socket: system-kernel/src/eco-system/Socket/SocketExports.cpp, system-kernel/src/eco-system/Socket/UdpExports.cpp
      List.map (\n -> ( ( "Socket", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "udpReceive", "udpSend" ]
    , -- Stream: system-kernel/src/eco-system/Stream/StreamExports.cpp
      List.map (\n -> ( ( "Stream", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "cancelReadable", "cancelWritable", "carryAppend", "closeWritable", "enqueue", "pipeThrough", "pipeTo", "read", "readChunk", "stringToUtf8", "write" ]
    , -- Stream: system-kernel/src/eco-system/Stream/StreamExports.cpp
      List.map (\n -> ( ( "Stream", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ), ( "elm/core:Maybe", "Maybe" ) ] )) [ "carryLine", "utf8ToString" ]
    , -- String: elm-kernel/src/core/StringExports.cpp
      List.map (\n -> ( ( "String", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "toFloat", "toInt", "uncons" ]
    , -- Terminal: system-kernel/src/eco-system/Terminal/TerminalExports.cpp
      List.map (\n -> ( ( "Terminal", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "getConfiguration" ]
    , -- TestRunner: eco-test/package/cpp/TestRunner/TestRunnerExports.cpp
      -- Each builds a Task, whose result holds no custom value.
      List.map (\n -> ( ( "TestRunner", n ), Inspects [ ( "elm/core:Platform", "Task" ) ] )) [ "announce", "begin", "enter", "finish", "labels", "next", "pass", "record", "skipFiltered", "start" ]
    , -- Time: elm-kernel/src/time/TimeExports.cpp
      List.map (\n -> ( ( "Time", n ), Inspects [ ( "elm/core:Platform", "Task" ) ] )) [ "now" ]
    , -- Time: elm-kernel/src/time/TimeExports.cpp
      List.map (\n -> ( ( "Time", n ), Inspects [ ( "elm/core:Platform", "Task" ), ( "elm/time:Time", "Zone" ) ] )) [ "here" ]
    , -- Time: elm-kernel/src/time/TimeExports.cpp
      List.map (\n -> ( ( "Time", n ), Inspects [ ( "elm/core:Platform", "Task" ), ( "elm/time:Time", "ZoneName" ) ] )) [ "getZoneName" ]
    , -- Time: elm-kernel/src/time/TimeExports.cpp
      List.map (\n -> ( ( "Time", n ), Inspects [ ( "elm/time:Time", "MySub" ) ] )) [ "setInterval" ]
    , -- Tls: system-kernel/src/eco-system/Tls/TlsExports.cpp
      List.map (\n -> ( ( "Tls", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "info" ]
    , -- Url: elm-kernel/src/url/UrlExports.cpp
      List.map (\n -> ( ( "Url", n ), Inspects [ ( "elm/core:Maybe", "Maybe" ) ] )) [ "percentDecode" ]
    , -- Utils: elm-kernel/src/core/UtilsExports.cpp
      List.map (\n -> ( ( "Utils", n ), Inspects [ ( "eco/system:SeqDict", "SeqDict" ), ( "elm/core:Dict", "Dict" ) ] )) [ "equal", "notEqual" ]
    , -- Utils: elm-kernel/src/core/UtilsExports.cpp
      List.map (\n -> ( ( "Utils", n ), Inspects [ ( "elm/core:Basics", "Order" ) ] )) [ "compare" ]
    , -- VirtualDom: elm-kernel/src/virtual-dom/VirtualDomExports.cpp
      List.map (\n -> ( ( "VirtualDom", n ), Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ) ] )) [ "attribute", "attributeNS", "mapAttribute", "on", "property", "style" ]
    , -- VirtualDom: elm-kernel/src/virtual-dom/VirtualDomExports.cpp
      List.map (\n -> ( ( "VirtualDom", n ), Inspects [ ( "eco/system:Html.Dom", "Node" ), ( "elm/core:Maybe", "Maybe" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "keyedNode", "keyedNodeNS", "node", "nodeNS" ]
    , -- VirtualDom: elm-kernel/src/virtual-dom/VirtualDomExports.cpp
      List.map (\n -> ( ( "VirtualDom", n ), Inspects [ ( "eco/system:Html.Dom", "Node" ), ( "elm/virtual-dom:VirtualDom", "Node" ) ] )) [ "map", "text" ]
    , -- VirtualDom: elm-kernel/src/virtual-dom/VirtualDomExports.cpp
      List.map (\n -> ( ( "VirtualDom", n ), Inspects [ ( "elm/json:Json.Encode", "Value" ) ] )) [ "noJavaScriptOrHtmlJson" ]
    , -- WebSocket: system-kernel/src/eco-system/WebSocket/WebSocketExports.cpp
      List.map (\n -> ( ( "WebSocket", n ), Inspects [ ( "elm/bytes:Bytes", "Bytes" ) ] )) [ "open" ]
    ]


{-| The entries of `Browser.element`, `Browser.document` and
`Browser.application`. Natively each only returns its argument
(`BrowserExports.cpp`). The entries list more than that needs, such as the
`Node` type of a view.
-}
browserProgramKernels : List ( ( String, String ), KernelUse )
browserProgramKernels =
    [ ( ( "Browser", "element" ), Inspects (( "elm/virtual-dom:VirtualDom", "Node" ) :: platformTypes) )
    , ( ( "Browser", "document" ), Inspects (( "elm/virtual-dom:VirtualDom", "Node" ) :: platformTypes) )
    , ( ( "Browser", "application" )
      , Inspects
            (( "elm/virtual-dom:VirtualDom", "Node" )
                :: ( "elm/browser:Browser", "UrlRequest" )
                :: ( "elm/url:Url", "Protocol" )
                :: ( "elm/core:Maybe", "Maybe" )
                :: platformTypes
            )
      )
    ]


{-| The types common to the entries in `browserProgramKernels`: the result of
decoding the flags, and commands and subscriptions.
-}
platformTypes : List TypeRef
platformTypes =
    [ ( "elm/core:Result", "Result" ), ( "elm/core:Platform.Cmd", "Cmd" ), ( "elm/core:Platform.Sub", "Sub" ) ]


{-| Types read or built by the C++ of an effect manager, by the module that
declares the manager, named as in a `TypeRef`.

A C++ manager reads its commands and subscriptions, and builds new ones when a
`Cmd` or `Sub` is mapped, so the entry has at least the types that the module's
header names. An empty list says that no C++ reads anything of the manager's: it
is written in Elm alone, and what it is given is only passed on.

As with `kernelUse`, the compiler only asks whether a manager has an entry, and
test/scripts/check-kernel-visibility.py reads what the entry says.

-}
managerUses : Dict String (List TypeRef)
managerUses =
    Dict.fromList
        [ ( "elm/core:Task", [ ( "elm/core:Task", "MyCmd" ) ] )
        , -- elm-kernel/src/random/RandomEffectManager.cpp
          ( "elm/random:Random", [ ( "elm/random:Random", "MyCmd" ), ( "elm/random:Random", "Generator" ), ( "elm/random:Random", "Seed" ) ] )
        , ( "elm/time:Time", [ ( "elm/time:Time", "MySub" ), ( "elm/time:Time", "Posix" ) ] )
        , ( "elm/http:Http", [ ( "elm/http:Http", "MyCmd" ), ( "elm/http:Http", "MySub" ), ( "elm/http:Http", "Response" ), ( "elm/http:Http", "Progress" ), ( "elm/http:Http", "Request" ) ] )
        , ( "elm/browser:Browser.AnimationManager", [] )
        , ( "elm/browser:Browser.Events", [] )
        , -- system-kernel/src/eco-system/System/SystemManager.cpp
          ( "eco/system:System", [ ( "eco/system:System", "MyCmd" ), ( "eco/system:System", "MySub" ) ] )
        , ( "eco/system:FileSystem", [ ( "eco/system:FileSystem", "MySub" ), ( "eco/system:FileSystem", "Event" ) ] )
        , ( "eco/system:Socket", [ ( "eco/system:Socket", "MySub" ), ( "eco/system:Socket", "Event" ) ] )
        , ( "eco/system:Socket.Udp", [ ( "eco/system:Socket.Udp", "MySub" ), ( "eco/system:Socket.Udp", "Event" ) ] )
        , ( "eco/system:Terminal", [ ( "eco/system:Terminal", "MySub" ), ( "eco/system:Terminal", "Event" ) ] )
        , ( "eco/system:Http.Server", [ ( "eco/system:Http.Server", "MyCmd" ), ( "eco/system:Http.Server", "MySub" ), ( "eco/system:Http.Server", "Event" ) ] )
        , ( "eco/system:ChildProcess", [ ( "eco/system:ChildProcess", "MyCmd" ) ] )
        , -- system-kernel/src/eco-system/WebSocket/WsManager.cpp
          ( "eco/system:WebSocket", [ ( "eco/system:WebSocket", "MySub" ) ] )
        ]


{-| The types with constructors that C++ builds or reads and that are not in
`kernelOwned`, because Elm code makes values of them too. They have the ordinary form
in every program. A `Maybe` or `Result` that is fixed only at some type arguments is
in `Compiler.MonoOpt.KernelVisible.isFixed`.
-}
fixedTypes : List TypeRef
fixedTypes =
    [ ( "eco/system:Html.Dom", "Fact" )
    , ( "eco/system:Html.Dom", "Node" )
    , ( "eco/system:System", "MySub" )
    , ( "eco/system:WebSocket", "MySub" )
    , ( "elm/bytes:Bytes", "Endianness" )
    , ( "elm/bytes:Bytes.Encode", "Encoder" )
    , ( "elm/core:Array", "Node" )
    , ( "elm/core:Basics", "Order" )
    , ( "elm/http:Http", "MyCmd" )
    , ( "elm/http:Http", "Progress" )
    , ( "elm/http:Http", "Response" )
    , ( "elm/json:Json.Decode", "Error" )
    , ( "elm/random:Random", "Generator" )
    , ( "elm/random:Random", "MyCmd" )
    , ( "elm/random:Random", "Seed" )
    , ( "elm/time:Time", "ZoneName" )
    , ( "elm/virtual-dom:VirtualDom", "Handler" )

    -- These are in a field of a type that is fixed. Whether they are fixed must not depend on whether
    -- a program has that type too (`Compiler.MonoOpt.KernelVisible.notFixed`).
    , ( "eco/system:SeqDict", "Entry" )
    , ( "eco/system:SeqDict", "Node" )
    , ( "eco/system:Socket.Address", "Address" )
    , ( "elm/browser:Browser.Events", "Node" )
    , ( "elm/core:Basics", "Never" )
    , ( "elm/core:Dict", "NColor" )
    ]


{-| The kernel functions that `kernelUse` leaves out on purpose, by the reason why
that harms no value.
-}
unlistedKernels : List ( String, List ( String, String ) )
unlistedKernels =
    [ ( "JavaScript only: natively the C++ manager does this work and the function has no C++ body"
      , [ ( "ChildProcess", "spawn" )
        , ( "FileSystem", "attachWatchListener" )
        , ( "HttpServer", "attachRequestListener" )
        , ( "HttpServer", "holdRequest" )
        , ( "Socket", "attachConnectionListener" )
        , ( "Socket", "attachMessageListener" )
        , ( "Socket", "holdConnection" )
        , ( "Socket", "holdDatagram" )
        , ( "System", "attachEmptyEventLoopListener" )
        , ( "System", "attachSignalListener" )
        , ( "Terminal", "attachResizeListener" )
        , ( "WebSocket", "attachCloseListener" )
        , ( "WebSocket", "attachMessageListener" )
        , ( "WebSocket", "holdClose" )
        ]
      )
    , ( "the browser debugger, which does not exist natively: no C++ body, or one that stops the program"
      , [ ( "Debugger", "scrollTo" )
        , ( "Json", "unwrap" )
        ]
      )
    , ( "returns its argument with another type; only the browser debugger uses it, which goes back to the first type"
      , [ ( "Debugger", "unsafeCoerce" )
        ]
      )
    , ( "never called natively: Bytes.encode runs the encoders in C++, and these take other arguments than elm/bytes passes"
      , [ ( "Bytes", "write_bytes" )
        , ( "Bytes", "write_f32" )
        , ( "Bytes", "write_f64" )
        , ( "Bytes", "write_i16" )
        , ( "Bytes", "write_i32" )
        , ( "Bytes", "write_i8" )
        , ( "Bytes", "write_string" )
        , ( "Bytes", "write_u16" )
        , ( "Bytes", "write_u32" )
        , ( "Bytes", "write_u8" )
        ]
      )
    ]


{-| For each kernel function whose entry in `kernelUse` names `Maybe`, the
payloads of the `Maybe`s that it builds or reads.

A remark after a colon says why the `Maybe` of that payload has the ordinary form.
The others have the nullable form, and the kernels build and read them with the helpers
of runtime/src/allocator/KernelMaybe.hpp. The payload of `Bytes.decode` can be any type,
and its call tells the kernel the form.

-}
kernelMaybes : List ( ( String, String ), List String )
kernelMaybes =
    [ ( ( "Bytes", "decode" ), [ "any type" ] )
    , ( ( "Dom", "toString" ), [ "String" ] )
    , ( ( "HtmlAsJson", "attributeToJson" ), [ "String" ] )
    , ( ( "HtmlAsJson", "toJson" ), [ "String" ] )
    , ( ( "Http", "toTask" ), [ "String", "Float: ordinary, a number", "Int: ordinary, a number" ] )
    , ( ( "HttpServer", "createServerWith" ), [ "(String, String)" ] )
    , ( ( "HttpServer", "respondHtml" ), [ "String" ] )
    , ( ( "MJS", "m4x4inverse" ), [ "Mat4: ordinary, a kernel-owned type" ] )
    , ( ( "Markdown", "toHtml" ), [ "String", "{ breaks, tables }" ] )
    , ( ( "Regex", "findAtMost" ), [ "String" ] )
    , ( ( "Regex", "replaceAtMost" ), [ "String" ] )
    , ( ( "Regex", "fromStringWith" ), [ "Regex: ordinary, a kernel-owned type" ] )
    , ( ( "Stream", "carryLine" ), [ "Bytes: ordinary, a kernel-owned type" ] )
    , ( ( "Stream", "utf8ToString" ), [ "String" ] )
    , ( ( "String", "toFloat" ), [ "Float: ordinary, a number" ] )
    , ( ( "String", "toInt" ), [ "Int: ordinary, a number" ] )
    , ( ( "String", "uncons" ), [ "(Char, String): ordinary, EcoUnconsFusion.cpp recognises the calls" ] )
    , ( ( "Tensor", "inverse" ), [ "Tensor: ordinary, a kernel-owned type" ] )
    , ( ( "Terminal", "getConfiguration" ), [ "(Int, Int, Int)" ] )
    , ( ( "Tls", "info" ), [ "String" ] )
    , ( ( "Url", "percentDecode" ), [ "String" ] )
    , ( ( "VirtualDom", "keyedNode" ), [ "String" ] )
    , ( ( "VirtualDom", "keyedNodeNS" ), [ "String" ] )
    , ( ( "VirtualDom", "node" ), [ "String" ] )
    , ( ( "VirtualDom", "nodeNS" ), [ "String" ] )
    , ( ( "WebGL", "toHtml" ), [ "String" ] )
    ]
