# Kernel retirement survey

**Status: proposal, 2026-12-01. Nothing here is implemented.**

This survey covers every kernel function that the Elm sources of elm/\*, eco/kernel and eco/system
reference: 417 distinct `Elm.Kernel.*` and `Eco.Kernel.*` names, collected from
`~/.eco/0.2.0/packages` and `~/.elm/0.19.1/packages/elm/browser`. For each one it proposes how the
opaque C++ call could be retired, using one of five routes.

| Route | Meaning |
|---|---|
| **DONE** | It is already an eco dialect op today (`Compiler.IR.Kernel.Intrinsics`, `Ops.td`). Only its use as a function value still reaches C++. |
| **OP** | A new eco dialect op, lowered inline to a short MLIR or LLVM sequence. |
| **TPL** | A new eco dialect op with a region or callback, expanded by an MLIR loop template, as `eco.list.map` is (`EcoListTemplate.cpp`). |
| **GEN** | A call to a function the compiler generates once per monomorphic type or callback, such as a typed compare or a sort with its comparator. This is the "call to a template" form. |
| **BC** | The C++ stays, but is compiled to LLVM bitcode and linked into the module before RS4GC, so it can be inlined. This is the "unpaid third vehicle" of `kernel-boundary-reduction.md` §4. |
| **FFI** | An OS or host boundary (syscalls, the reactor, LLVM). It could be compiled as BC, but inlining gains nothing, so it stays a call. |

**Function values.** When a kernel is used as a value, for example `List.foldl Basics.add 0 xs`, it
needs a function symbol. Today that symbol is the C++ export. To retire the C++ for any OP or TPL
kernel, the compiler emits a small MLIR wrapper function around the op, once per typed variant,
instead of linking the C++ export. This applies to every DONE row too.

**What retirement is worth.** In August the whole kernel boundary was 3.26 % of CPU time
(`kernel-boundary-reduction.md` §1.2). Retiring kernels buys composition (folds, CSE, inlining,
callbacks devirtualized through lambda sets, statepoint-free loops) and a smaller trusted C++
surface. Past measurements suggest it does not buy wall time. Retiring a kernel that is a loop with a
callback depends on the callback licence questions in `plans/list-map-mlir-template.md`.

---

## 1. The proposed new eco ops

These are additions to the existing ops (`int.*`, `float.*`, `char.*`, `string.length/append/from_*`,
`array.*`, `list.map/append`, `value.eq`, `*.cmp_order`, `hash*`, `crash`).

### 1.1 Strings (six forms, HEAP_025)

| Op | Lowering | Used by |
|---|---|---|
| `eco.string.view %s -> (ptr, len, width)` | Inline for flat and slice forms; calls `flatten` (BC) for a rope. Gives the unit run that the templates walk. | every String template, Parser |
| `eco.string.code_point_at %view, %i -> (i32, i64 next)` | Inline: one load for width 1, a surrogate check for width 2. | fold, map, Parser |
| `eco.string.slice %s, %start, %end` | Inline view allocation for flat and slice forms; BC for ropes. | `slice`, `uncons`, Parser |
| `eco.string.uncons_char` / `eco.string.uncons_rest` | Inline. The runtime exports of F3b become ops. | `uncons` |
| `eco.string.builder.begin %cap` / `.push_cp` / `.push_str` / `.finish` | A builder-bit String (HEAP_BUILDER_*), modelled on `eco.bf.builder.begin`/`end`: cursor offsets and rebase across GC points. | map, filter, fromList, cons, reverse |
| `eco.string.search %hay, %needle, {mode = first\|all\|count}` | A call to the SIMD search (BC), `forEachUnitMatch`. | contains, indexes, split, findSubString |
| `eco.string.match_at %hay, %off, %needle -> i1` | Inline `memcmp` over the unit run. | startsWith, endsWith, isSubString |
| `eco.string.fold %s, %acc {region} {dir = l\|r}` | TPL: a loop over code points with an inlined region. foldr reads backwards, which needs no scratch on a unit run. | foldl, foldr, any, all, map, filter |
| `eco.string.parse {int\|float}` | A call to the BC parser. | toInt, toFloat |

### 1.2 Lists (chunked spines, HEAP_037–040)

| Op | Lowering | Used by |
|---|---|---|
| `eco.list.cursor.init` / `.done` / `.head` / `.next` | Inline `(node, idx)` cursor over Cons cells and ConsChunk runs. This makes the cursor that `EcoListTemplate` already recognizes a first-class op. | every list template |
| `eco.list.builder.begin %n, {kind}` / `.set %i, %v` / `.finish` | A segmented builder chain (builder bit, at most one backing of `listBackingMaxElems()` live), filled back to front. This is the segmented `List.map` design from this session. | map, mapN, fromArray, sort result |
| `eco.list.map` (extended) | Add N inputs (map2..map5), `foldr` order, and a generic-apply form for unknown callbacks. | `List.map`, `map2`..`map5` |
| `eco.list.fold %xs, %acc {region} {dir}` | TPL; foldr uses the segmented checkpoint walk. | foldl/foldr specializations, Elm-source list HOFs |
| `eco.list.sort %xs {by = key\|cmp}` | GEN: a stable merge sort per comparator specialization, with the comparator inlined and an array scratch buffer. | sortBy, sortWith |
| `eco.list.from_array` / `eco.array.from_list` | Inline cursor loop plus builder. | `List.fromArray`, `List.toArray` |

### 1.3 Arrays (JsArray)

| Op | Lowering | Used by |
|---|---|---|
| `eco.array.builder.begin %cap` / `.store` / `.finish` | The `allocArrayBuilder` and `BuilderGuard` protocol as ops. | map, indexedMap, initialize, initializeFromList |
| `eco.array.map` / `eco.array.init` / `eco.array.fold {dir}` | TPL with a region or callback. | map, indexedMap, initialize, foldl, foldr |
| `eco.array.insert %a, %i, %v` / `eco.array.remove %a, %i` | Inline: allocate, then two `memcpy` calls. | unsafeInsert, removeIndex |

### 1.4 Generic structural operations

| Op | Lowering | Used by |
|---|---|---|
| `eco.value.eq` (extended) | GEN: one generated equality function per composite monomorphic type. Scalars and Strings are already inline. | `Utils.equal`, `notEqual` |
| `eco.value.cmp` | GEN: one generated `compare` per comparable type (tuples, lists, records of comparables), built from the existing `*.cmp_order` ops. | `Utils.compare`, `lt`/`le`/`gt`/`ge` on composites |
| `eco.value.to_string` | GEN: a type-directed printer per type. It replaces the runtime heap walker and is exact on types the walker has to guess. | `Debug.toString`, `Debug.log` |
| `eco.apply %closure, %args {kinds}` | A generic closure call with per-argument boxing and unboxing (a saturated `papExtend` plus a kind contract), the generic arm for templates. | every TPL op whose callback is unknown |

### 1.5 Miscellaneous

| Op | Lowering | Used by |
|---|---|---|
| `eco.char.case %c {upper\|lower}` | Inline ASCII fast path; BC table lookup (UCD 17.0) above 0x7F. | Char and String case functions |
| `eco.unsupported {name}` | Lowers to the `unsupportedNatively` path: ends the program, or fails the Task (decision D9). | elm/browser, elm/file, browser-only parts of elm/http |
| `eco.gc.collect {minor\|major}` | A runtime call. It exists for symmetry: a named op rather than a kernel. | eco/kernel GC |

Constructors of kernel-owned data (Task, Decoder, Value, VirtualDom node, Stream descriptor, Cmd or
Sub batch) need **no new op**. They become `eco.construct.custom` with a fixed tag and layout, once
the layout is defined in an invariant row. This is the largest single group of retired kernels.

---

## 2. Every kernel, by package and module

### elm/core

| Module | Functions | Route | Notes |
|---|---|---|---|
| Basics (30) | acos add and asin atan atan2 ceiling cos e fdiv floor idiv isInfinite isNaN log modBy mul not or pi pow remainderBy round sin sqrt sub tan toFloat truncate xor | DONE | `int.*`, `float.*`, `bool.*`; `pi` and `e` are folded constants. The function-value wrappers move to MLIR. |
| Bitwise (7) | and complement or shiftLeftBy shiftRightBy shiftRightZfBy xor | DONE | `int.and/or/xor/complement/shl/shr/shru` |
| Char (6) | fromCode toCode | DONE | `char.fromInt`, `char.toInt` |
| | toLower toUpper toLocaleLower toLocaleUpper | OP | `eco.char.case`; the locale variants are the same natively (KERN_008). |
| Utils (8) | append | DONE | `string.append` or `list.append` by type |
| | equal notEqual | DONE / GEN | inline for scalars and String; GEN `value.eq` for composites |
| | compare lt le gt ge | DONE / GEN | `*.cmp_order` for scalars and String; GEN `value.cmp` for composites |
| List (9) | cons | DONE | `construct.list` |
| | fromArray toArray | OP | `list.from_array`, `array.from_list` |
| | map2 map3 map4 map5 | TPL | `list.map` with N inputs; Elm's own `List.map` comes off `foldr` the same way |
| | sortBy sortWith | GEN | `list.sort`; the C++ merge sort becomes a generated function with the comparator inlined |
| JsArray (16, shared with eco/system's JsArray) | appendN empty length push singleton slice unsafeGet unsafeSet | DONE | `array.*` |
| | unsafeInsert removeIndex | OP | `array.insert`, `array.remove` |
| | map indexedMap initialize initializeFromList foldl foldr | TPL | `array.map/init/fold` plus `array.builder.*` |
| String (31) | length append | DONE | |
| | fromNumber | DONE / OP | `string.from_int`, `string.from_float`; the float formatter itself can be BC |
| | uncons slice cons | OP | `string.uncons_*`, `string.slice`, builder |
| | foldl foldr any all map filter | TPL | `string.fold`, with the builder for map and filter |
| | fromList reverse | TPL | list cursor plus String builder; reverse walks the view backwards |
| | contains indexes split startsWith endsWith | OP | `string.search`, `string.match_at` |
| | join | TPL | sum the lengths, then fill a builder (one allocation) |
| | lines words trim trimLeft trimRight | BC | whitespace scanning over six forms; inline once inside a template |
| | toLower toUpper | TPL | `string.fold` plus `char.case` and the builder |
| | toInt toFloat | OP / BC | `string.parse`, which calls the BC parser |
| Debug (3) | todo | OP | `eco.crash` with the message; the op already exists |
| | toString | GEN | `value.to_string` |
| | log | GEN + FFI | the printer is GEN; the write to stderr is a runtime call |
| Scheduler (6) | succeed fail andThen onError | OP | Task constructors become `construct.custom` |
| | spawn kill | BC | the scheduler is core runtime |
| Platform (5) | batch map | OP | Cmd and Sub constructors |
| | sendToApp sendToSelf worker | BC | effect-manager runtime |
| Process (1) | sleep | FFI | a timer in the reactor |

### elm/json (32)

| Functions | Route | Notes |
|---|---|---|
| succeed fail map1–map8 andThen oneOf decodeField decodeIndex decodeList decodeArray decodeNull decodeKeyValuePairs decodeBool decodeInt decodeFloat decodeString decodeValue | OP | Decoder AST constructors become `construct.custom`. |
| run runOnString | BC, then GEN | The generic interpreter and parser stay BC. Then a **JSON fusion** pass, the counterpart of BytesFusion, generates a specialized decoder function wherever the decoder is statically known: the largest future win in this package (JSON is in the "slower than JS" group). |
| wrap unwrap | OP | Conversion between `Value` and Elm values, or identity, depending on the native `Value` representation. |
| emptyArray emptyObject addEntry addField encodeNull | OP | `Value` constructors |
| encode | BC / GEN | The serializer stays BC. A GEN encoder per statically known `Value` shape is optional. |

### elm/bytes (26)

| Functions | Route | Notes |
|---|---|---|
| read_u8 read_i8 read_u16 read_i16 read_u32 read_i32 read_f32 read_f64 read_bytes read_string; write_* (same set) | DONE (fused) / TPL | These are already `eco.bf` ops inside fused encoders and decoders (BytesFusion). Retirement means fusing every remaining site (Decode.string never fuses today). |
| encode decode | BC | The interpreter behind fusion's escape hatch |
| width getStringWidth | OP | Encoder width is a tree sum; `getStringWidth` is `elm_utf8_width`. |
| getHostEndianness decodeFailure | OP | constants |

### elm/parser (7)

| Functions | Route | Notes |
|---|---|---|
| isSubString isSubChar isAsciiCode | OP / TPL | `string.match_at` and `code_point_at`, with inline row and column counting |
| findSubString | OP | `string.search` plus row and column counting |
| chompBase10 consumeBase consumeBase16 | TPL | short digit loops over `code_point_at` |

### elm/regex (7)

| Functions | Route | Notes |
|---|---|---|
| fromStringWith contains findAtMost replaceAtMost splitAtMost | BC | The regex engine; replaceAtMost calls back into Elm, which a BC body can do through the closure helpers. |
| never infinity | OP | constants |

### elm/url (2), elm/time (4), elm/http (8), elm/file (13)

| Functions | Route | Notes |
|---|---|---|
| Url.percentEncode percentDecode | BC | UTF-8 byte loops; could later be TPL over `string.view` |
| Time.now here getZoneName setInterval | FFI | clocks, time zone database, reactor |
| Http.toTask | FFI | the native Http manager |
| Http.emptyBody pair expect mapExpect | OP | constructors |
| Http.bytesToBlob toDataView toFormData | OP / unsupported | Bytes conversions where native supports them; `eco.unsupported` otherwise |
| File.* (decoder download downloadUrl lastModified makeBytesSafeForInternetExplorer mime name size toBytes toString toUrl uploadOne uploadOneOrMore) | OP (`eco.unsupported`) | browser-only (D9) |

### elm/browser (33), elm/html (5), elm/virtual-dom (25)

| Functions | Route | Notes |
|---|---|---|
| Browser.* (application call decodeEvent doc document element getElement getViewport getViewportOf go load now on pushUrl rAF reload replaceUrl setViewport setViewportOf visibilityInfo window withWindow), Debugger.* (download init isOpen messageToString open scroll scrollTo unsafeCoerce upload) | OP (`eco.unsupported`) | browser-only; `unsafeCoerce` is the identity |
| VirtualDom node nodeNS keyedNode keyedNodeNS text attribute attributeNS property style on map mapAttribute lazy–lazy8 | OP | vdom node constructors, which eco/system's `Dom.toString` renders natively |
| VirtualDom noScript noOnOrFormAction noInnerHtmlOrFormAction noJavaScriptUri noJavaScriptOrHtmlUri noJavaScriptOrHtmlJson | BC | small String checks |
| elm/html's 5 references | (the VirtualDom rows above) | elm/html only re-exports VirtualDom kernels |

### eco/kernel (12)

| Functions | Route | Notes |
|---|---|---|
| Crash.crash | DONE | `eco.crash` |
| GC.minorGC majorGC | OP | `eco.gc.collect` |
| Hash.string64 stringWithSeed | OP | the String hash with the CRC32C intrinsic, inline (`hash*` ops exist for values) |
| MVar.new put read take drop | BC | scheduler interaction (blocking, wake-up) |
| NativeDriver.lowerAndLink lowerAndLinkBytes | FFI | the LLVM backend itself |

### eco/system (144, of which 16 are the shared JsArray rows above)

| Module | Functions | Route | Notes |
|---|---|---|---|
| FNV (3) | hash hashed value | DONE | `eco.hash`, `hashed.value`, `hashed.view` |
| Bitmap (2) | index popCount32 | DONE | `int.bitmap_index`, `int.popcount32` |
| SeqDictTrie (1) | remap | BC | a trie rebuild with no callback |
| Dom (3) | fromNode fromAttribute | OP | identity or construct |
| | toString | BC, later GEN | the HTML writer |
| Stream (19) | identity custom textEncoder textDecoder compressor decompressor | OP | transformer descriptors are constructors |
| | stringToUtf8 utf8ToString | OP | `string.view` plus a byte loop; Bytes ↔ String |
| | read readChunk write enqueue pipeTo pipeThrough cancelReadable cancelWritable closeWritable carryAppend carryLine | FFI | stream runtime |
| FileSystem (38) | access appendFile attachWatchListener chmod chown close copyFile currentWorkingDirectory devNull fchmod fchown fdatasync fstat fsync ftruncate futimes homeDirectory link listDirectory makeDirectory makeTempDirectory open readFile readFileStream readFromOffset readLink realpath remove rename stat symlink tmpDirectory truncate unlink utimes writeFile writeFileStream writeFromOffset | FFI | |
| Socket (21) | accept attachConnectionListener attachMessageListener close closeListener holdConnection holdDatagram lookup peerCredentials reset setKeepAlive setNoDelay tcpConnect tcpListen udpBind udpClose udpMembership udpReceive udpSend unixConnect unixListen | FFI | |
| WebSocket (14) | abandon acceptFor attachCloseListener attachMessageListener close closed dial handshakeKey holdClose open openOutgoing ping readUpgrade reject | FFI | `handshakeKey` is pure (SHA-1 plus base64) and could be BC |
| HttpServer (8), HttpStream (1), Tls (3) | createServer createServerWith closeServer attachRequestListener holdRequest respond respondHtml takeUpgrade; send; connect info listen | FFI | |
| System (8) | attachEmptyEventLoopListener attachSignalListener environment environmentNow exitWithCode getEnvironmentVariables rearmEmptyEventLoop setExitCode | FFI | |
| Terminal (5) | attachResizeListener getConfiguration isTerminal setStdInRawMode setTitle | FFI | |
| ChildProcess (2) | run spawn | FFI | |

---

## 3. Totals and order

These counts are approximate, because a few names fall on a boundary between routes.

| Route | Kernels |
|---|---|
| DONE already | about 60, plus about 30 more done for scalar types or fused sites only (compare and equality on composites, Bytes read and write outside fusion) |
| OP (new inline op, or a constructor through `construct.custom`) | about 150, of which about 120 are constructors or `eco.unsupported` |
| TPL | about 25 |
| GEN | about 10 (compare, equality, toString, sort, JSON decoders) |
| BC | about 35 |
| FFI (stays a call) | about 120 (most of eco/system plus Process, Time, `Http.toTask`, NativeDriver) |

Suggested order, by enabling value rather than kernel count:

1. **Foundations.** `string.view` and `code_point_at`, the list cursor, the list and array builders, and
   `eco.apply` with kinds. Every template depends on these.
2. **Constructors and `eco.unsupported`.** About 120 kernels are retired with no semantic risk: a
   layout row and a `construct.custom` each.
3. **The GEN family.** `value.cmp`, composite `value.eq` and `value.to_string`. These remove generic
   heap walkers and are where type information buys the most.
4. **Templates.** `List.map` and `mapN` (segmented, `foldr` order), then the `array.*` HOFs, then
   `string.fold`. Each comes with the licence-free ordering scheme discussed earlier.
5. **BC vehicle.** Build the bitcode pipeline once (clang `-emit-llvm` of the kernel trees, linked
   before RS4GC, CGEN_072(d)). Then every BC row is a build-system change, not a port. GC note:
   inlined C++ keeps its own shadow-stack rooting (`StackRootGuard`), so it stays correct inside
   statepoint code. Only gc-leaf bodies gain the statepoint-free benefit.
6. **JSON fusion** (GEN decoders): the largest likely wall-time win in the list, separate from
   retirement.

FFI kernels are not worth porting. The C++ there is the OS binding, and the call boundary costs
nothing next to a syscall.
