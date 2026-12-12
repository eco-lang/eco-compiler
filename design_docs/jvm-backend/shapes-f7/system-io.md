# F7 construction-site review: reviewer C (io/ + eco/ system kernels)

Scope: every `Shapes.*` / `Rt.{record,custom,tuple2,tuple3,cons}` call under
`/work/jvm/kernel/src/eco/kernel/io/**` and in `eco/kernel/eco/{System,HttpServer,HttpStream,Terminal,FileSystem,ChildProcess}.java`.
The other files in `eco/kernel/eco/` (Stream, Socket, WebSocket, Tls, MVar, Managers, Bitmap, Dom, Crash, GC, Hash,
Hashed, FNV, NativeDriver) call no builder directly. The exception is MVar.java:178, which calls the Errno helper `ioErrorTuple`, so
it is listed with that helper. None of these files builds a **record**: every shape here is a tuple, list cell or custom,
so the field-order rule never applies. No `new Custom/Tuple2/Tuple3/Cons/Record` or `NullCons.of` appears in these files.

Paths: Java = `/work/jvm/kernel/src/eco/kernel/`, Elm = `~/.eco/0.2.0/packages/eco/system/1.0.0/src/` unless prefixed
`kernel/` (= `~/.eco/0.2.0/packages/eco/kernel/1.0.0/src/`).

Java primitive facts used below (all checked in source): `SocketEvent.Endpoint(int kind, String text, long port)`,
`SocketEvent.Cred(long pid,long uid,long gid)`, `WsEndpoint(int kind, String text, long port)`,
`FsRes.ints/entities : long[]`, `HttpModel.RequestData.flags : long`, `HttpTransfer.Event.status : long`, `.kind : int`,
`ChannelResult.tag : long`, `WsEvents.*.status/wsId : long`, `WatchService.Event(long, int kind, String)`,
`ChildProcessManager ids : long[]`, `System.stdioIds() : long[]`, `Terminal.terminalSize() : int[]` (each cast `(long)`
before use).

## 1. Sites

| file:line | builder call | value (Elm type) | slots: Java classes -> expected kinds | class | note |
|---|---|---|---|---|---|
| io/net/SocketManager.java:86 | `Shapes.custom(0, c.get(0), closure)` | `MySub` `OnConnection Int (ConnArg -> msg)` (Socket.elm:538) | Long (via `get`) -> Int; Closure -> boxed | OK-proven | subMap |
| io/net/SocketTables.java:183 | `Rt.tuple3` | EpT `( Int, String, Int )` (Socket/Internal.elm:150) | `(long)int` Long, String, `long` Long -> Int, boxed, Int | OK-proven | |
| io/net/SocketTables.java:195-196 | `Rt.tuple3`, 2x `Rt.tuple2` | ConnT `( Int, ( Int, Int ), ( EpT, EpT ) )` (Socket.elm:545; Internal.elm:174) | long connId/rid/wid -> Long -> Int; tuples boxed | OK-proven | 3 builders |
| io/net/SocketTables.java:201 | `Rt.tuple2` | ListenT `( Int, EpT )` (Internal.elm:187; Unix.elm:189; Tls.elm:589) | long -> Long Int; tuple boxed | OK-proven | |
| io/net/UdpTables.java:68 | 2x `Rt.tuple2` | `( Int, ( String, Int ) )` (Socket/Udp.elm:431) | long id Long, String, long port Long | OK-proven | |
| io/net/UdpTables.java:73 | 2x `Rt.tuple2` | DatagramArg `( Bytes, ( String, Int ) )` (Udp.elm:311) | ElmBytes, String, long port Long | OK-proven | |
| io/net/SocketKernels.java:74 | `Shapes.cons` | `List String` (Socket.elm:661 kLookup) | String -> boxed | OK-proven | |
| io/net/SocketKernels.java:265 | `Rt.tuple3` | `( Int, Int, Int )` (Socket/Unix.elm:196) | Cred long x3 -> Long | OK-proven | |
| io/net/SocketKernels.java:445 | `Rt.custom(0,{String})` | `Maybe String` Just (Socket/Tls.elm:597) | String boxed | OK-proven | |
| io/net/SocketKernels.java:446 | `Rt.tuple3` | `( String, Maybe String, String )` (Tls.elm:597) | String, Custom/Empty, String: all boxed | OK-proven | |
| io/ws/WsKernels.java:76 | `Rt.tuple2` | `( String, String )` (WebSocket.elm:1696 kHandshakeKey) | 2x String | OK-proven | |
| io/ws/WsManager.java:96 | `Rt.tuple3` | MessageArg `( Int, String, Bytes )` (WebSocket.elm:1530) | `Long.valueOf(long)`, String/Empty, ElmBytes | OK-proven | |
| io/ws/WsManager.java:231 | `Shapes.custom(tag, s.get(0), closure)` | `OnMessage Int (..->msg)` / `OnClose Int (..->msg)` (WebSocket.elm:1524-1525) | Long -> Int; Closure boxed | OK-proven | subMap |
| io/ws/WsTables.java:95 | `Shapes.cons(xs.get(i), acc)` | `List ( String, List String )` (only caller is headerList:112) | Tuple2 boxed | OK-proven | |
| io/ws/WsTables.java:110 | `Rt.tuple2`, `Shapes.cons` | `( String, List String )` | String, Cons boxed | OK-proven | |
| io/ws/WsTables.java:117 | `Rt.tuple3` | EpT `( Int, String, Int )` (WebSocket/Internal.elm:115,122) | `Long.valueOf(int)`, String, `Long.valueOf(long)` | OK-proven | |
| io/ws/WsTables.java:122-124 | 3x `Rt.tuple3` | UpgradeArg `( Int, (String,String,String), ( List (String, List String), Bool, EpT ) )` (WebSocket/Internal.elm:114-115) | Long hsId; 3 String; list, `Boolean.valueOf`, EpT | OK-proven | also reached via WsHandshakes:40 / HttpServer.java:366,372 (Http/Server.elm:1117) |
| io/ws/WsTables.java:128 | `Rt.tuple3` | CloseArg `( Int, String, Bool )` (WebSocket.elm:1536, kClosed 1774) | `Long.valueOf(int code)`, String, Boolean | OK-proven | |
| io/ws/WsTables.java:309-310 | `Rt.tuple2`, `Rt.tuple3` | `( Int, ( Int, Bool ), List ( String, List String ) )` (WebSocket.elm:1720 kDial) | Long, (Long, Boolean), list | OK-proven | |
| io/ws/WsTables.java:335-337 | 3x `Rt.tuple3` | UpgradeArg (Internal.elm:115; kReadUpgrade WebSocket.elm:1728) | Long upId; 3 String; list, `Boolean.FALSE`, EpT | OK-proven | |
| io/ws/WsTables.java:380-382 | 2x `Rt.tuple2`, `Rt.tuple3` | OpenArg `( Int, ( Int, Int ), ( EpT, EpT ) )` (Internal.elm:121-122) | Long wsId, Long rid/wid, EpTs | OK-proven | |
| io/fs/FileSystemManager.java:127 | `Rt.custom(0,{String})` | `Maybe String` Just | String | OK-proven | |
| io/fs/FileSystemManager.java:128 | `Rt.tuple2` | `( Int, Maybe String )` (FileSystem.elm:1136,1497) | `(long)int kind` Long, Custom/Empty | OK-proven | |
| io/fs/FileSystemManager.java:147 | `Rt.custom(0,{get0,get1,fn})` | `Watch String Bool (( Int, Maybe String ) -> msg)` (FileSystem.elm:1136) | String, Boolean (via `get`), Closure: all boxed | OK-proven | subMap |
| eco/FileSystem.java:70 | `Rt.cons(r.ints[i], list)` | `List Int` (kStat FileSystem.elm:1274; kFstat FileSystem/Handle.elm:492) | `long[]` elt autoboxed -> Long -> Int | OK-proven | `Rt.cons(Object,Object)`; ints is `long[]` (FsRes.java:30), so not Integer |
| eco/FileSystem.java:77 | `Rt.cons`, `Rt.tuple2` | `List ( String, Int )` (kListDirectory FileSystem.elm:1369) | String, `long[]` elt -> Long | OK-proven | the `Integer[] order` / `(Integer) unix:mode` in FsOps.listDirectory stay local; entities are `long` |
| io/proc/ChildProcessManager.java:110 | `Rt.custom(0,{tuple3})`, `Rt.tuple3` | `Maybe ( Int, Int, Int )` (ChildProcess.elm:575, 657) | `long[] ids` -> Long x3 | OK-proven | |
| io/proc/ChildProcessManager.java:112 | `Rt.tuple2(proc, streams)` | `( Process.Id, Maybe (Int,Int,Int) )` (ChildProcess.elm:575) | ElmProcess, Custom/Empty: boxed | OK-proven | |
| io/proc/ChildProcessManager.java:116 | `Rt.tuple2((long)-ch.err, 0L)` | `( Int, Int )` onExit arg (ChildProcess.elm:576) | Long, Long | OK-proven | |
| io/proc/ChildProcessManager.java:134 | `Rt.custom(0,{get0, fn, fn})` | `Spawn spec onInit onExit` (ChildProcess.elm:572-576) | Tuple3 (via `get`), Closure, Closure: boxed | OK-proven | cmdMap |
| io/proc/ChildJobs.java:407 | `Rt.tuple2` | `( Bytes, Bytes )` (kRun ChildProcess.elm:639) | 2x ElmBytes | OK-proven | |
| io/proc/ChildJobs.java:438 | `Rt.tuple2(code, sig)` | `( Int, Int )` (ChildProcess.elm:576) | long -> Long x2 | OK-proven | |
| io/stream/StreamTable.java:209 | `Rt.tuple2` | SErr `( Int, String )` (Stream.elm:720-795) | `Long.valueOf(int kind)`, String | OK-proven | `failSErr(int,...)` boxes explicitly with `Long.valueOf` |
| io/stream/StreamTable.java:934 | `Rt.tuple3` | wire `( Int, String, Bytes )` (WebSocket.elm:1459,1531,1741) | `Long.valueOf(long tag)`, String/Empty, Bytes/Empty | OK-proven | |
| io/stream/StreamTable.java:1312 | `Rt.custom(0,{bytes})` | `Maybe Bytes` (kCarryLine Stream.elm:752) | ElmBytes/Empty | OK-proven | |
| io/stream/StreamKernels.java:82 | `Rt.custom(0,{String})` | `Maybe String` (kUtf8ToString Stream.elm:802) | String | OK-proven | |
| io/Errno.java:491 | `Rt.tuple2` | FErr `( String, String )` (every k* failure type, e.g. Socket.elm:661) | 2x String | OK-proven | `ferr`/`failFErr` |
| io/Errno.java:511 | `Rt.tuple2(kind, ...)` | SErr `( Int, String )` | `long kind` -> Long, String | OK-likely | `Errno.failSErr` has **no callers** (dead); the stream code uses `StreamTable.failSErr` |
| io/Errno.java:519-520 | 2x `Rt.tuple3` | `( Int, String, ( Int, Bytes, Bytes ) )` (kRun ChildProcess.elm:639) | long kind/exitCode -> Long, String, ElmBytes | OK-proven | callers ChildJobs:408 (`1`), :490 (`0`); params are `long` |
| io/Errno.java:546 | `Rt.tuple3(tag, ...)` | `( Int, String, String )` (kernel/Eco/IO/Error.elm:103 `ofKernelTuple`) | `long tag` -> Long, String, String | OK-proven | only caller eco/MVar.java:178 (`0` literal to `long` param) |
| eco/System.java:84 | `Shapes.cons`, `Rt.tuple2` | `List ( String, String )` (System.elm:774) | String x2 | OK-proven | |
| eco/System.java:122,124 | `Shapes.cons` x2 | `List String` argv (System.elm:767) | String | OK-proven | |
| eco/System.java:126-130 | 3x `Rt.tuple3`, `Rt.tuple2` | `( ( String, String, String ), ( List String, Int ), ( Int, Int, Int ) )` (System.elm:760,767) | Strings; `currentTimeMillis()` long -> Long; `long[] ids` -> Long x3 | OK-proven | |
| eco/System.java:381 | `Shapes.custom(s.tag(), apply1(tagger, s.get(0)))` | `MySub msg = OnEmptyEventLoop msg \| OnSignalInterrupt msg \| OnSignalTerminate msg` (System.elm:559-562) | the mapped **msg value** -> slot of static type `msg` (type variable -> boxed) | OK-internal (F7(1) caveat) | see finding N1 |
| eco/HttpServer.java:157 | `Shapes.tuple3` | `( Int, String, Int )` (Http/Server.elm:1088,1102) | long id/port -> Long, String | OK-proven | |
| eco/HttpServer.java:438-443 | 2x `Shapes.cons`, 3x `Shapes.tuple2`, 2x `Shapes.tuple3` | RequestArg `( (String,String), ( List (String, List String), Bytes ), ( Int, Int, String ) )` (Http/Server.elm:972,986-987) | Strings; ElmBytes; `long key`, `long flags` -> Long; String | OK-proven | |
| eco/HttpServer.java:474 | `Shapes.custom(0, s.get(0), closure)` | `OnRequest Int (RequestArg -> msg)` (Http/Server.elm:972) | Long (via `get`), Closure | OK-proven | subMap |
| eco/HttpStream.java:92-99 | 3x `Shapes.tuple3`, `Shapes.cons`, `Shapes.tuple2` | `( Int, String, ( ( Int, String, String ), List ( String, String ), Int ) )` (Http/Stream.elm:1727) | `long status`, `long streamId`, `(long) int kind` -> Long; Strings | OK-proven | |
| eco/Terminal.java:73-74 | `Rt.tuple3`, `Shapes.custom(0, conf)` | `Maybe ( Int, Int, Int )` (Terminal.elm:301) | `(long) colorDepth()`, long cols/rows (from int[] widened) -> Long | OK-proven | |
| eco/Terminal.java:472 | `Rt.tuple2` | `( Int, Int )` (Terminal.elm:220,338) | `(long) size[i]` -> Long | OK-proven | the casts matter: `size` is `int[]` |
| eco/Terminal.java:490 | `Shapes.custom(0, closure)` | `OnResize (( Int, Int ) -> msg)` (Terminal.elm:219-220) | Closure | OK-proven | subMap |
| eco/ChildProcess.java:32 | `Shapes.tuple2(program, args)` | `( String, List String )` built only to feed `SpawnSpec.decodeProgram` | Elm String, Elm list (args from compiled code) | OK-internal | never reaches compiled code |

Table: 52 rows (rows grouping several builder calls name the calls).

## 2. Findings

**No BUG-a or BUG-b in these files.** Every Int slot gets a `Long`. The value comes from a `long` local, field or array element, a
`(long)` cast of an `int`, or `Long.valueOf`. No `int`, `char`, `Integer` or `Character` reaches a builder. No Long, Double or ElmChar
goes into a non-Int slot. No Float or Char slot is built here. No record is built.

The bytecode leads in these files do not reach a shape. Each is listed below with what it does instead.
- `FsOps.listDirectory`: `Integer[] order` is a sort index, and `(Integer) unix:mode` turns into a `long` entity before it is stored in `long[]`.
- `FsOps.statList`, `chmod`, `fchmod`, `copyBody`: `(Integer) a.get(...)` values are widened into `long[]`, or are file modes.
- `NetOps.udpBind`: the Integer `SocketOption`s are Java socket options.
- `Child.spawnPosix`: `List<Integer> toClose` holds file descriptors.
- `SpawnSpec.buildEnv`: the Integer is a `Map<String,Integer>` index.
- `Signals.install` lambda: the Integer is a proxy `hashCode` result.
- `UnixPeers` lambdas: the Integer is a `Map<Object,Integer>` refcount (`merge(..., Integer::sum)`).
- `Errno.failIO` region: the Integer boxes are the static name/text tables (`Map<Integer,String>`), not shapes.

**N1 (note, not counted as a bug): eco/System.java:381.**
- `subMap` stores the mapped message itself: `Shapes.custom(s.tag(), Closure.apply1(tagger, s.get(0)))`.
- The slot's static Elm type is the type variable `msg` (System.elm:559-562, `OnEmptyEventLoop msg`, ...), which is a boxed slot.
- In a program whose message type is `Int`, `Float` or `Char` (`Sub Int`), this puts a `Long`, `Double` or `ElmChar` into a type-variable slot. That breaks F7(1) as written, and the specialised factory would pick an unboxed layout.
- It is harmless today and under sub-plan 07, for three reasons:
  - The JVM runs the Java `SystemManager` (`hasSubMap() == true`, platform/Effects.java:331-336), so the compiled Elm `subMap` and `onEffects` bodies (System.elm:574-585) never project this value.
  - Java reads it only through `s.get(0)`, and the msg list goes on to `router.sendToApp`.
  - Compiled code builds the original `OnEmptyEventLoop msg` itself, so only this Java copy is affected.
- Proposed fix, only if F7(1) is to hold literally for kernel-internal values: build it with an explicit all-boxed factory. One example would be `Shapes.customBoxed(s.tag(), v)`, but no such factory exists today. Otherwise, keep the site and add a comment that MySub here is kernel-internal.
- The other subMap/cmdMap sites store a closure and copy an `Int` id through `get`, so they need no change: SocketManager:86, WsManager:231, HttpServer:474, Terminal:490, FileSystemManager:147, ChildProcessManager:134.

**N2 (dead code): io/Errno.java:510-512.** `Errno.failSErr(long, String)` has no callers. Its shape is correct.

### INFO: reads of values compiled code built
These all go through accessors, or cast the result of `get(i)`, so they keep working if the field is unboxed:
- `c.getLong(0)`: SocketManager.java:60, WsManager.java:200, HttpServer.java:404, ChildProcessManager.java:49-50,
  StreamTable.java:473 (`res.getLong(0)`, custom step result), StreamTable.java:1070 (`t3.getLong(0)`, toWire result),
  ChildProcess.java:37-38.
- The `(Long) v` helpers are applied to kernel arguments or to `get(i)` results: SocketKernels.i (:43), WsKernels.i (:25),
  HttpServer.i (:174), SpawnSpec.intOf (:31), HttpStream.longOf (:58). They are fine as long as every Int argument or `get(i)` result is a Long.
- `v == Boolean.TRUE` Bool reads: SocketKernels.b, WsKernels.b, HttpStream.java:86. These are fine because Bool stays boxed.
- No `instanceof Long/Double/ElmChar` test anywhere in these files decides the kind of a compiled value.
  `TlsConfig.java:422` `(Integer) san.get(0)` and `NetOps.java:192` `instanceof Integer` work on JDK values, not Elm values.

## 3. Counts (per table row)

| class | rows |
|---|---|
| OK-proven | 49 |
| OK-internal | 2 (System.java:381 with the N1 caveat, ChildProcess.java:32) |
| OK-likely | 1 (Errno.java:511, dead) |
| BUG-a | 0 |
| BUG-b | 0 |
| UNSURE | 0 |
