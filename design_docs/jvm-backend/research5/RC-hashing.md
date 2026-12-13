# RC — Hashing on the JVM: turning `hashIntrinsic` / `hashedSpine` on

Research for JVM phase 5 (2026-12-13). Nothing in the tree was changed; the method files (configs,
compile script, MLIR snippets, op census, eco-jvmc logs, benchmark sources and results, `javap` dumps)
are under `research5/RC-method/`.

## 0. Summary

- **What the flags change.** `hashIntrinsic` turns three kernel calls into MLIR ops: `FNV.hash` at a
  known type becomes `eco.hash` (or, for a tuple or record, a typed `eco.hash.mix` chain ending in
  `eco.hash.finish`, with `eco.hash.walk` for fields it does not unroll); `Hash.value` becomes
  `eco.hashed.value`; and `Hash.hashed (Ctor ...)` becomes `eco.construct.custom … hash_slot` followed by
  `eco.hashed.view`. `hashedSpine`, which does nothing without `hashIntrinsic`, pushes `Hash.hashed` into
  `if`/`case`/`let` spines and generates `<f>$hashed` worker functions. It adds no new op of its own.
- **The JVM today.** It already lowers `eco.hash` of every kind, through `ValueHash`. It rejects
  `eco.hash.mix`, `eco.hashed.value` and `hash_slot` constructs. `eco.hash.walk`, `eco.hash.finish`
  and `eco.hashed.view` would be rejected too: they are behind the first error in each function. All
  four test programs compiled with the flags on fail to lower (§3).
- **Where the prize is.** It is not in the typed chains. Int keys already avoid the walker through the
  kernel twin `FNV.hash$J_J`, and the compiler has only 11 tuple/record chains. The 13 s is
  `Mono.hashChild` rewalking MonoType nodes: each walk costs about 135 ns, about 80 ns of it String
  CRCs. A hash slot read costs 0.5 ns. Getting the prize needs a JVM **hash slot on constructor
  objects** (the HEAP_090 analogue) and, separately, a **cached String hash** (HEAP_088). The String
  hash needs the phase-5 String representation.
- **Bit-exactness.** Within one program, every specialised path must give `ValueHash`'s number, and
  `ValueHash` must give native's numbers for the same representation (JVM_KERN_004). E2E CHECK lines
  pin native numbers and hash-ordered output. The compiler's own output does not depend on hash
  values: the JavaScript-hosted M1, built with FNV.js's different numbers, equals the JVM-hosted M2.

## 1. What the switches change in the compiler's output

### 1.1 Where the switches are read

| switch | where | effect |
|---|---|---|
| `hashIntrinsic` (default True; `jvmProfile` forces False) | `compiler/src/Compiler/Config.elm:162,769,823,923`; hash token `hash=1` only when on (`Config.elm:1735-1739`) | `Expr.elm:4460-4531`, the kernel-call intercepts of `FNV.hashed`, `FNV.hash` and `FNV.value` |
| `hashedSpine` (default True; forced False) | `Config.elm:163,770,824,924`; token `hsp=0` only when off (`Config.elm:1741-1745`) | `HashedSpine.promote` (`compiler/src/Compiler/GenerateMlir/HashedSpine.elm:446-451`, returns nothing unless both flags are on), called from `Backend.hashedPromotion` (`Backend.elm:159,1593`); `Expr.tryHashedSpineCall` (`Expr.elm:4020-4060`); `Functions.generateHashedWorker` (`Functions.elm:487,525`) |

The settings are environment-overridable as `ECO_HASH_INTRINSIC` / `ECO_HASHED_SPINE`
(`compiler/src/Builder/Eco/Config.elm:450-451`).

Unaffected by either switch:
- the Mono CSE hash merge (`cse.hashMerge`, CSE_001, `Compiler/MonoOpt/Cse.elm:885`), which merges
  `FNV.hash` calls before code generation in both modes;
- the typed kernel variants `Eco_Kernel_FNV_hashed_Int/_Float/_Char` (`KernelAbi.elm:410`), present
  in both modes.

### 1.2 Ops emitted when `hashIntrinsic` is on

The definitions are in `runtime/src/codegen/EcoArithOps.td:834-940`.

| source | op | operands → results | attributes | emitted by |
|---|---|---|---|---|
| `FNV.hash x` at a known type, `x` not a tuple or record, or a plan of more than 64 nodes | `eco.hash %v` (Pure) | `i64` / `f64` / `i32` / `i1` / `!eco.value` → `i64` in [1, 2^32) | `kind` = `int` `float` `char` `bool` `string` `value` `hashed`; optional `type_id` (not emitted) | `generateHashOpWhole`, `Expr.elm:8588-8660` |
| `FNV.hash` of a tuple or record (plan of at most 64 nodes) | a chain: `arith.constant 2166136261`, `arith.constant 256` (items), then `eco.hash.mix` per field, `arith.cmpi sgt` / `arith.select` gates for the bounds, then `eco.hash.finish` | `eco.hash.mix %state(i64), %v` → `i64`; `eco.hash.finish %state` → `i64` | mix `kind` = `marker` (with `marker` = 7 tuple / 11 record; the operand is unused, and the front end passes the state twice), `int` `float` `char` `boolword` (a Bool as `!eco.value`) `string` `hashed`; `bool` (i1) is allowed by the op, but the chains do not emit it | `generateTypedHash` / `hashNodeOps` / `hashAggregateOps` / `hashGateOps` / `hashMixOp`, `Expr.elm:8350-8583`; the plan comes from `hashPlanFor`, `Expr.elm:8253-8311` |
| a field the chain does not unroll (list, custom, unit, function) | `eco.hash.walk %state, %items, %v` | `(i64, i64, !eco.value)` → `(newState i64, newItems i64)`: **two results** | `depth` (I64Attr, static nesting) | `hashNodeOps` (HashWalk), `Expr.elm:8416-8435` |
| `Hash.value h`, result not a type variable | `eco.hashed.value %h` (Pure) | `!eco.value` → `!eco.value`, or `i64` / `f64` / `i32` for a `Hashed Int/Float/Char` | none | `Expr.elm:4484-4531` |
| `Hash.hashed (Ctor a b)` whose argument ops end in `eco.construct.custom` (optionally `eco.tag_word`) | the construct gains the unit attr **`hash_slot`**, then `arith.constant 0 : i64` and `eco.hashed.view %obj, %zero` (MemWrite) | `(!eco.value, i64)` → `!eco.value` | none | `generateHashedConstruct`, `Expr.elm:8157-8221` |
| any other `Hash.hashed` / `FNV.hash` used as a function value / `Hash.value` at a type variable | unchanged kernel call (`Eco_Kernel_FNV_hashed`, `_hash`, `_value`) | | | `genericKernelCall` |

With `hashedSpine` also on:
- `Hash.hashed (if/case/let …)` is rewritten so that every spine leaf is its own `Hash.hashed`
  (`HashedSpine.push`).
- A saturated direct call to a promoted spec becomes `eco.call @<f>$hashed`, returning `!eco.value`
  (`Expr.generateHashedWorkerCall`, `Expr.elm:4062+`).
- Each kept spec is followed by its worker function `<f>$hashed`, whose leaves are
  hash_slot + view (CGEN_098).

### 1.3 Which types get specialised code

`hashPlanFor`, `Expr.elm:8253-8311`:
- **Int, Float, Char:** inline. They are mixed by ABI type, both as whole values and as chain fields.
- **Bool:** `boolword` in a chain, or `bool` (i1) whole.
- **String:** in a chain, `eco.hash.mix kind string` (the runtime call `eco_hash_mix_string`). Whole,
  `eco.hash kind string`.
- **Tuple2/3 and records** with at least one field: unrolled, nested ones included, at most 64 plan
  nodes. Depth is checked statically against 16; items are an `i64` gated by `arith.select`.
- **`Hash.Hashed`:** its stored hash, through `eco.hash kind hashed` or `eco.hash.mix kind hashed`.
- **Generic:** lists, custom types (every representation), unit, functions, empty records and type
  variables go to `eco.hash.walk` in a chain, or `eco.hash kind value` whole. A
  custom-typed key is therefore still a walker call natively. The compiler's hot custom keys
  (`MonoType`, spec keys) are cheap natively only because of hash slots and views (HEAP_090/091),
  not because of typed code.

### 1.4 The same tests compiled both ways

Method: `RC-method/compile.sh`, which mirrors `compile_one` of `test/scripts/jvm-compile-corpus.sh` with
`RC-method/off.json` (the tree's profile) and `on.json` (the profile with the two switches true), in
the shadow project `build/test-jvm/eco-system`. The tree's profile was not touched.

Census of the four tests (`RC-method/hash-op-census.txt`):

| test | off | on |
|---|---|---|
| HashTypedTest | 54 `FNV_hash`, 37 `FNV_hashed`, 3 `hashed_Int` | 26 typed chains (117 `eco.hash.mix`, 26 `eco.hash.finish`, 17 `eco.hash.walk`), 27 `eco.hash`, 2 hash_slot + `eco.hashed.view`, 35 `FNV_hashed` left |
| HashedSpineTest | 3 `FNV_hash`, 18 `FNV_hashed`, 5 `FNV_value` | 2 `eco.hash`, 8 hash_slot + view, 4 `eco.hashed.value`, 14 `FNV_hashed` |
| HashedWorkerTest | (kernel calls) | 16 `$hashed` worker references and calls |
| HashedViewTest | | hash_slot, view, `eco.hashed.value` |

The forms seen with the flags on: `eco.hash` kinds `hashed`, `value` and `string`; `eco.hash.mix` kinds
`marker` (7, 11), `int`, `float`, `char`, `boolword`, `string` and `hashed`; `eco.hash.walk` at depths
1-3; `eco.hashed.value` to `!eco.value` and to `i64`.

**Before** (`@TestHash_hash_$_103`, key `(Int, String)`; `RC-method/snippet-off-TestHash_hash_103.mlir`):
```mlir
%5 = "eco.call"(%arg0) <{callee = @Eco_Kernel_FNV_hash}> {eco.cse_safe} : (!eco.value) -> i64
%7 = "eco.call"(%5, %arg0, %6, %3, %4) <{callee = @SeqDict_insertWithHash_$_2354}> : ...
```
**After** (`snippet-on-TestHash_hash_103.mlir`):
```mlir
%c2166136261_i64 = arith.constant 2166136261 : i64
%c256_i64 = arith.constant 256 : i64
%5 = eco.hash.mix %c2166136261_i64, %c2166136261_i64 <kind = "marker", marker = 7> : i64 -> i64
%6 = eco.project.tuple2 %arg0[0] <layout = [1, 0]> : !eco.value -> i64
%7 = eco.hash.mix %5, %6 <kind = "int"> : i64 -> i64
%8 = eco.project.tuple2 %arg0[1] <layout = [1, 0]> : !eco.value -> !eco.value
%9 = eco.hash.mix %7, %8 <kind = "string"> : !eco.value -> i64
%10 = arith.cmpi sgt, %c256_i64, %c0_i64 : i64
%11 = arith.select %10, %9, %c2166136261_i64 : i64
%12 = arith.select %10, %c256_i64, %c256_i64 : i64
%13 = eco.hash.finish %11 : i64
```
`Hash.hashed (if n > 0 then A n else B "neg" …)` (`HashedSpineTest_viaIf`). Before, the kernel was
called once on the `if`'s result (`snippet-off-viaIf.mlir`). After (`snippet-on-viaIf.mlir`):
```mlir
%2 = eco.construct.custom(%arg0) <tag = 0, size = 1, constructor = "A", slot_kinds = [1], hash_slot> : (i64) -> !eco.value
%3 = eco.hashed.view %2, %c0_i64_0 : !eco.value, i64 -> !eco.value
```
A walk in a chain: `%newState, %newItems = eco.hash.walk %5, %c256_i64, %6 <depth = 1> : !eco.value`.
A worker call: `"eco.call"(%0, %2) <{callee = @HashedWorkerTest_chain_$_72$hashed}> : (i64, !eco.value) -> !eco.value`.

### 1.5 The compiler itself

Census of a native default-config compiler MLIR (`/tmp/jvm2/rd/native-default.mlir`, from phase-2
research):

| op | count |
|---|---|
| `eco.hash` | 181 (82 `int`, 54 `hashed`, 44 `value`) |
| `eco.hash.mix` | 23 |
| `eco.hash.finish` | 11 (so 11 chains) |
| `eco.hash.walk` | 13 |
| `eco.hashed.value` | **802** |
| `eco.hashed.view` / `hash_slot` | 6 |
| `Eco_Kernel_FNV_hashed` call sites left | 9 |

The 6 views are the MonoType smart constructors (`mList`, `mTuple`, … in
`compiler/src/Compiler/IR/Mono.elm`, e.g. `mList inner = Hash.value (Hash.hashed (MList (hashChild inner)))`).
`hashChild` (`Mono.elm:408-430`) is the kernel `Hash.hashed t` of an existing node. Natively, the kernel
gives an already-slotted object a view without walking it (`FNVExports.cpp:52-60`).

## 2. How native lowers them, and the bit-exact definitions

The lowerings are in `runtime/src/codegen/Passes/EcoToLLVMArith.cpp`. The shared arithmetic is
`namespace valuehash` (954-1079).

| op | lowering |
|---|---|
| `eco.hash` (`HashOpLowering` 1090-1143) | int/float/char/bool inline (`mixPrimitive` from the offset, then `finish`); `string` → `eco_hash_string`; `value` → `eco_hash_value`; `hashed` → inline u32 load (`__eco_hashed_hash_inline` marker, expanded by `EcoBackend.cpp:3237 expandHashedHashMarkers`: a wrapper's u32 at byte 8 or a view's slot at 16 + 8·(size+K), with a cold call to `eco_hashed_view_hash` when the slot reads 0) |
| `eco.hash.mix` (`HashMixOpLowering` 1151-1208) | `lo32(state)`; `marker` → `mix(h, marker)`; int/float/char/bool → `mixPrimitive`; `boolword` → pointer compare with the True word 0x5, then as bool; `string` → `eco_hash_mix_string(state, s)`; `hashed` → `mix(mix(h, 18), storedHash)`; the result is zero-extended to i64 |
| `eco.hash.walk` (`HashWalkOpLowering` 1214-1240) | `eco_hash_walk(state, items, v, depth)` → packed `items << 32 \| state`; state = `& 0xFFFFFFFF`, items = **arithmetic** `>> 32` (items may be negative) |
| `eco.hash.finish` (1319-1330) | `fmix32(lo32)`, 0 → 1, zext |
| `eco.hashed.value` (1247-1281) | branch-free select on bit 53: a view's word stripped, or the wrapper's slot at byte 16; raw i64/f64/i32 for a primitive wrapper |
| `eco.hashed.view` (1287-1314) | stores the hash (0) in the slot, returns word \| 1<<53 |
| construct `hash_slot` | `EcoToLLVMHeap.cpp` CustomConstructOpLowering: +8 bytes, header refcount bit 14 (HEAP_090) |

Runtime: `runtime/src/allocator/ValueHash.cpp`.
- Entry points: `eco_hash_value` 689, `eco_hashed_view_hash` 706, `eco_hash_string` 710,
  `eco_hash_i64/f64/char` 721-740, `eco_hash_mix_string` 743, `eco_hash_walk` 755.
- `fillSlots` (618) fills empty slots from an explicit stack, never recursing.
- `rawFill` caches a String's CRC state in its slot (HEAP_088).
- Kernels: `system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp`.
  - `Eco_Kernel_FNV_hashed` (52-91) views an object that already has a slot (and a slotted String) and
    wraps anything else. Its typed variants are at 96-108.
  - `FNV_value` is at 113-129.

**Definition v6** (`design_docs/theory/runtime/value-hash.md`). These are the rules any JVM path must
reproduce exactly:
- **State.** `u32 h = 2166136261`; `mix(x) = (h ^ x) * 16777619`; `mix64` mixes the low half, then
  the high half. `items = 256` and `depth < 16` bound only aggregates.
- **Markers.** kInt 1, kFloat 2, kChar 3, kString 4, kEmpty 5, kConst 6, kTuple 7, kList 8,
  kListEnd 9, kCustom 10, kRecord 11, kArray 12, kDict 13, kSeqDict 14, kOther 15, kTag 16, kBytes 17,
  kHashed 18, kJsonArray 19, kJsonObject 20.
- **Int:** `mix(1); mix64(v)`.
- **Float:** `mix(2)`, then -0.0 → 0.0, then `mix64(rawbits)`. NaN is not canonicalised.
- **Char:** `mix(3); mix(codepoint)`.
- **Bool:** `mix(6); mix64(5 or 4)`.
- **Empty constant** (unit, `[]`, `""`, Nothing under the JVM profile): `mix(5)`.
- **String:** `mix(4); mix(stringHash)`, where:
  - `raw` is the CRC32C register (reflected 0x82F63B78) over the **UTF-16 code units, each as two
    little-endian bytes**, starting from 0xFFFFFFFF, without the final inversion;
  - `stringHash = nonZero(fmix32(raw ^ n))`, with `n` the number of units.
- **Tuple:** `mix(7)`, then the fields at depth+1. Fields use **no** items.
- **Record:** `mix(11)`, then the fields in slot order, each while items > 0, using one item each.
- **Custom:** `mix(10); mix(tag)`, then the fields as for a record.
- **List:** `mix(8)`, then elements (one item each), then `mix(9)`.
- **Hashed:** `mix(18); mix(storedHash)`. Its value is never walked.
- **Finish:** `nonZero(fmix32(h))`. A computed hash is never 0, so 0 can mean "empty slot".

**Invariants on equality across backends.**
- **JVM_KERN_004:** `ValueHash` must give native's numbers for the same representation. The JVM
  profile's representation differs from native's default (no tagged unions or nullable Maybe), which
  is why `HashIdentityTest` and `HashIdentityGenericTest` are SKIP-JVM.
- **CGEN_095:** every specialised path must equal the walker. Within one JVM program, a key hashed by
  an inline chain in one function and by the kernel (`FNV.hash` as a function value, generic code,
  `SeqDict` internals) in another **must** give the same number, or lookups silently miss.

**Does output depend on hash values?**
- Yes for programs: `Kv.foldl` visits in hash-trie order (`system-kernel-cpp/src/Kv.elm:17-19`), and
  `Debug.toString` of a Kv shows its trie. So E2E CHECK lines that print such output, and
  `HashedIdentityTest`'s absolute numbers (`test/eco-system/src/HashedIdentityTest.elm:13-15`, run on
  the JVM today), require JVM == native.
- No for the compiler's output:
  - the compiler sorts Kv folds that build lists (e.g. `Mono.tableEntries`, `Mono.elm:771-776`);
  - JVM_BOOT_001's M1 (JavaScript host, FNV.js, different numbers) equals M2 (JVM host).
  So hash numbers are not a bootstrap-determinism risk, though JVM_KERN_004 claims they are.

## 3. What the JVM has today

The kernels:
- `jvm/kernel/src/eco/kernel/eco/FNV.java`:
  - `hash(Object)J` (44) → `ValueHash.hash`;
  - twins `hash$J_J` (49), `hash$D_J` and `hash$C_J` → `ValueHash.hashInt/hashFloat/hashChar`;
  - `hashed(Object)` (67): **always** walks eagerly and allocates a wrapper;
  - `hashed_Int/_Float/_Char` (72-85);
  - `value(Object)` (87) and twins `value$O_J/$O_D/$O_C` (92-107).
  The twin rows are in the runtime jar's `META-INF/eco/kernel-twins.tsv` (FNV hash ×3, value ×3).
- `Hashed.java`: one form only, the wrapper (no views).
  - Fields: `final int hash`, `kind`, `ref`, `long bits`. 32 bytes allocated (measured,
    `RC-method/bench-src/Size.java`).
  - Behaviour: `equal` (98) compares hashes and then values. It prints the value alone through
    `DebugRender`/`TypedWrapper` (JVM_REP_009).
- `ValueHash.java`: a port of the walker (v6).
  - Entry points: `hash(Object)` 80 (a `Hashed` answers its hash); `hashInt/hashFloat/hashChar` 90-110.
  - `stringRaw` 165-180: a **new `CRC32C` and a new widened `byte[]` on every call**, with no cache
    (java.lang.String has no slot).
  - `Hasher.boxed` 237-381.
- **Bytecode sizes** (`RC-method/javap-*.txt`). `Hasher.boxed` ≈ **964 bytes**, three times the
  325-byte `FreqInlineSize`. The others: `jsonNode` 420, `array` 250, `stringRaw` 105, `slot` 96,
  `ValueHash.hash` 43.
- **D10 problem in the kernel.** `boxed` dispatches through two pattern `switch`es compiled to
  `invokedynamic typeSwitch`, and `seqDict` uses lambdas (`invokedynamic`). This breaks D10 ("no
  MethodHandles/invokedynamic in … kernels") and is a hidden indirection on the hottest generic path.

How the compiler reaches them under the current profile:
- `Mono.hashChild` and the `m*` smart constructors → `Eco_Kernel_FNV_hashed` → `FNV.hashed` → a full
  `ValueHash` walk of the node (its own fields: the `Canonical` custom, a tuple of two Strings, the
  module String, the name String, and the list of child `Hashed`) and a new 32-byte wrapper.
- `Hash.value` → `FNV.value`.
- `Kv.get/insert/update/remove` → `FNV.hash` (or `hash$J_J` for Int keys) → `ValueHash.hash`.

So every `hashChild` of a composite node rewalks it, and every walk recomputes about four String CRCs.

The lowering (`runtime/src/codegen/jvm`):
- `EcoToJvmScalar.cpp:238-268` lowers `eco.hash` of every kind:
  - `int` → `ValueHash.hashInt(J)J`;
  - `float` → `hashFloat(D)J`;
  - `char` → `hashChar(I)J`;
  - `bool`, `string`, `value`, `hashed` → box, then `ValueHash.hash(Object)J`.
- Fixture: `test/jvm/lowering/hash.mlir`.
- Everything else is rejected:
  - `EcoToJvmHeap.cpp:401-403` rejects `hash_slot` constructs ("hash_slot constructors are not
    supported (JVM profile: hashedSpine=false)");
  - `EcoToJvmFunction.cpp:166-167`, `profileHintFor`, makes every other `eco.hash*` / `eco.hashed*` an
    "unsupported op" (JVM_CGEN_003).

eco-jvmc on the on-profile MLIR (`/work/build/runtime/src/codegen/jvm/eco-jvmc --kernel-twins=eco-runtime.jar`;
logs `RC-method/eco-jvmc-on-*.txt`): **all four fail** with "the eco -> jvm conversion failed".

| error | count |
|---|---|
| `unsupported op 'eco.hash.mix' in @F (JVM profile: hashIntrinsic=false, hashedSpine=false)` | 27 |
| `hash_slot constructors are not supported (JVM profile: hashedSpine=false) ('eco.construct.custom')` | 19 |
| `unsupported op 'eco.hashed.value'` | 9 |

`eco.hash.walk`, `eco.hash.finish` and `eco.hashed.view` never show, because the first error in each
function stops it. The `$hashed` worker functions do reach the lowering (errors are reported inside
`@HashedWorkerTest_build_$_64$hashed`), so `$` in symbol names is not a blocker. The same tests under
the tree's profile lower cleanly.

Other places that encode "these ops never reach the JVM":
- `test/jvm/jvm_corpus.py:76`: `VALUE_WORD_OPS` lists `eco.hashed.view` and `eco.hashed.value`;
  `:782` is the census target list;
- JVM_PROFILE_001: "no … hashed.*";
- `design_docs/jvm-backend/profile.md:40,67,113`;
- `docs/jvm-backend.md:629-630`.

## 4. Lowering design for the JVM

### 4.1 Per op

State is an `i64` holding a u32. Helpers take and return `long`, so the lowering needs no conversions.
All helpers are small static methods: the prototypes are 6-45 bytes (`RC-method/bench-src/TypedHash.java`).
They go in a new kernel-side class (e.g. `eco.kernel.eco.HashOps`) or as statics on `ValueHash`, since
generated code already calls `ValueHash` for `eco.hash`. They are not kernel symbols, so the twin table
is untouched.

**`eco.hash` (already lowered).** Keep `int`/`float`/`char` as they are: they measure the same as
inline code (0.96-1.02 ns). Change three kinds:
- `bool` → `hashBool(Z)J`, to avoid boxing;
- `string` → `hashString(Ljava/lang/Object;)J`, with no type switch; `Empty` gives kEmpty;
- `hashed` → `checkcast Hashed` + `hashLong()J` (or `hash()` once the hash is lazy).

`value` stays `ValueHash.hash(Object)J`, plus the slot shortcut in §4.2.

**`eco.hash.mix`,** dispatched on `kind`:
- `marker` → inline `lconst m; LXOR; L2I; ldc PRIME; IMUL; I2L; mask`, or `mixMarker(JI)J`;
- `int` → `mixInt(JJ)J`;
- `float` → `mixFloat(JD)J`;
- `char` → `mixChar(JI)J`;
- `bool` → `mixBool(JZ)J`;
- `boolword` → `mixBoolWord(JLjava/lang/Object;)J`, which tests `v == Boolean.TRUE` (D4: only the two
  canonical Boolean objects exist);
- `string` → `mixString(JLjava/lang/Object;)J`, where `Empty.INSTANCE` → kEmpty;
- `hashed` → `mixHashed(JLjava/lang/Object;)J`, which mixes 18 and then the stored hash.

Every result is zero-extended, as native's `arith.extui`.

**`eco.hash.walk`** (two results) → `ValueHash.walk(JJLjava/lang/Object;I)J`, packed as native packs it.
Unpack with `DUP2; ldc 0xFFFFFFFFL; LAND` → result 0, and `bipush 32; LSHR` (**signed**) → result 1.
The new entry builds a `Hasher` with `h = (int) state`, `items = (int) items` and calls
`boxed(v, depth)`.

**`eco.hash.finish`** → `ValueHash.finish(J)J` (fmix32, 0 → 1, `& 0xFFFFFFFFL`), or inline.

**`eco.hashed.value`.** With an `!eco.value` result at a concrete type, the kind is always boxed, so
`checkcast Hashed; getfield ref`. With an `i64`/`f64`/`i32` result, call the existing
`FNV.value$O_J/$O_D/$O_C` (30-33 bytes, inlinable) or read `bits` directly.

**`eco.hashed.view %obj, %zero`** → `Hashed.view(Ljava/lang/Object;)Ljava/lang/Object;`: a Hashed whose
hash comes from `obj`'s slot (§4.2).

**`eco.construct.custom … hash_slot`:** construct a slotted object (§4.2) instead of failing.

**`$hashed` workers:** nothing new; ordinary functions and calls.

`ECO_HASH_INLINE=0` (native lowering-time switch, `HashedIdentityGenericTest`'s `-- ENV:`): eco-jvmc
should honour it the same way, with every kind going through `ValueHash.hash` / `walk`. That keeps the
Generic test a walker-vs-inline comparison on the JVM.

### 4.2 Hash slots: where the prize is, and the representation decision

Natively the saving comes from HEAP_090/091:
- The smart constructor builds a slotted object, empty until first read.
- `Hash.value` returns the plain object, and it keeps its slot.
- `hashChild t` (the kernel `FNV.hashed`) views it, with no walk after the first fill.

Lowering only the ops onto today's wrapper-only `Hashed` keeps every walk. `Hash.value` strips the
wrapper and the hash is lost, so the next `hashChild` walks the node again. The JVM therefore needs a
slot that travels with the constructor object.

Constraint: generated projections `checkcast` the **per-layout class** (`eco/program/shapes/Custom<layout>`
or `eco/runtime/shape/CustomO3` …; JVM_CGEN_009). A slotted object must therefore be an instance of
that same class or a subclass of it.

**Option A: an `int hashSlot` field in the base `eco.runtime.Custom`** (0 = empty, racy-benign like
`String.hash`).
- Change scope: one runtime change, no new classes; `hash_slot` becomes a no-op flag.
- Effect: `FNV.hashed` and top-level `ValueHash.hash` can then fill and use the slot of *any* Custom.
- Cost (measured with compact object headers, the JDK 27 default; `RC-method/bench-src/Size.java`):
  - CustomO3 24 → **32** bytes (NodeO3H);
  - CustomO 16 → 24;
  - CustomO2 stays 24.
  The rule is +8 bytes when the fields' 4-byte words are odd in number. Every MonoType node pays it,
  and so do roughly half of all constructor objects in every program.

**Option B (recommended for the final design): slotted subclasses.**
- Make the per-layout classes non-final.
- For each layout constructed with `hash_slot` in the program (eco-jvmc knows them from the MLIR),
  generate `<LayoutClass>$H extends <LayoutClass>` with an `int hashSlot`. `gen_shapes.py` would stop
  emitting `final` for the runtime's 1-3-slot classes.
- `Custom` gains a virtual `hashSlot()` (default 0) and `fillHashSlot(int)` (default no-op). The `$H`
  classes override them.
- `checkcast CustomO3` still succeeds on a `CustomO3$H`. Class checks stay primary-supers checks.
- Only slotted objects pay the 8 bytes, as natively.

Either option needs the same kernel and runtime rules:
1. `FNV.hashed(v)` / `Hashed.view(v)`: if `v` has a slot, return `new Hashed(slotOrFill(v), v)`;
   otherwise walk as today. Today's eager hashing at construction costs one walk per constructed node.
   It removes every repeated `hashChild` walk, needs no recursion and is the recommended first step.
   A lazy hash (native MH6: slot left empty, filled on first read) needs `Hashed.hash` to become
   non-final with an accessor. Filling must then use an explicit stack like native `fillSlots`
   (`ValueHash.cpp:618`), because nested lazy `Hashed` children would otherwise recurse in proportion
   to depth (forbidden by the quality rules).
2. A slot holds `ValueHash.hash` of the plain object (tag included). The walker must **never** use a
   slot for a nested object, because nested plain objects are walked field by field. Only a top-level
   `ValueHash.hash(x)` / `eco.hash kind value` may return a filled slot, which is equal by definition.
   This is a JVM-only shortcut that also makes `Kv` lookups on MonoType keys O(1). Native does not
   take it (`eco_hash_value` walks a plain slotted object), but the numbers are identical.
3. `==`, `Debug.toString` and the printers read through accessors (JVM_SHAPE_004), so they never see
   the slot. `Hashed.equal` is unchanged.

**String hash.**
- Definition: over **UTF-16 code units as little-endian byte pairs** (v4). A future byte-array String
  (phase 5, RA/RB) must hash a Latin-1/ASCII `byte[]` as the units `(b, 0)`, never the bytes alone.
  The benchmark checks a table CRC32C over Latin-1 bytes with zero high bytes (`Crc.rawTableLatin1`)
  bit-exact against `ValueHash.stringRaw` for 1,024 keys and a 5,002-unit non-Latin-1 String.
- Cache: give the new String class an `int rawHash` slot (0 = empty; HEAP_088 caches the raw CRC state
  so `++` can compose it; `crc32c::combine`).
- Cost of computing: short Strings (≤ 64 units) are fastest with a table loop and no allocation. Long
  ones can use the `java.util.zip.CRC32C` intrinsic over a widened scratch buffer.
- Today's `stringRaw` allocates a CRC32C object and a byte array on every call.

### 4.3 Switches, profile and bootstrap

**What must flip** (all together):
- `test/jvm/eco-jvm-profile.json`: `hashIntrinsic`/`hashedSpine` → true, or drop the keys.
- `Compiler.Config.jvmProfile` (`Config.elm:823-824`): remove the two `ProfileSetting`s, or set them to
  True. This is the embedded profile that `forJvm` forces for `--output=x.jar` (JVM_DRIVER_001).
- `compiler/tests/Compiler/ConfigJvmProfileTest.elm:53-54` and `test/scripts/jar-output.test.js`.
  Both check that the JSON file equals the embedded profile.
- Docs and invariants: JVM_PROFILE_001 (its switch list, and "no hashed.*"), `profile.md`,
  `docs/jvm-backend.md`.
- `jvm_corpus.py` `VALUE_WORD_OPS` (76) and target set (782).
- eco-jvmc: remove the `profileHintFor` hash hint and the `hash_slot` rejection.

**Effects of the flip:**
- Settings hash: gains `hash=1` and loses `hsp=0`, so every JVM artifact cache key changes and nothing
  stale is reused. The default-config hash is unchanged.
- Stage 1: the JavaScript compiler (`build/compiler/build-xhr`) must be rebuilt so that its embedded
  profile matches.
- **Bootstrap** (JVM_BOOT_001, `test/scripts/jvm-bootstrap.sh:53-75`):
  - M1 is made by the JS host with `--config=$PROFILE`;
  - jar1 then runs a compiler whose own hashing uses the new lowering;
  - jar3 uses the embedded profile.
  The fixed point requires M1 == M2 and jar1 == jar2 == jar3. That holds as long as the compiler's
  output does not depend on hash values (see §2).
- New failure mode: if typed chains and the walker disagree inside the JVM-hosted compiler, Kv lookups
  miss silently. M2 would then diverge from M1, or worse, stay equal while running slower. So run the
  E2E hash tier before the bootstrap.
- Kernel twin table: unchanged, unless new helpers are made kernel symbols (they should not be).
- `jvm-check-kernel-abi.sh`: fewer FNV declarations appear in MLIR, so nothing new to bind.

## 5. The prize: measurements

The benchmark: `RC-method/bench-src/rcbench/*.java`.
- Runtime: JDK 27.0.1.1, default flags (compact headers, compressed oops), against
  `build/jvm/eco-runtime.jar`.
- Method: each case runs in its own JVM, so the call site stays monomorphic. 1,024 keys × 2,000
  passes, 10 warm-up rounds, median of 15 rounds.
- Bit-exact check first: **0 mismatches**. The typed Int, String and tuple chains, the slot, the table
  CRC and the Latin-1 CRC were all compared with `ValueHash`.
- Results: `RC-method/bench-results.txt`.

| key | generic walker (today) | typed / slotted | note |
|---|---|---|---|
| Int | 5.61 ns (`ValueHash.hash(Long)`) | 0.96 ns (inline `mixInt`+`finish`) | the **twin `FNV.hash$J_J` already gets 1.02 ns today**: no prize for Int keys |
| short String (avg ~10 units) | 23.9 ns | 19.2 ns (table CRC, no allocation); **3.06 ns cached** | raw only: intrinsic + allocation 20.5, table 16.3; the String prize needs a slot, so it waits for the new String class |
| (Int, Int) | 15.5 ns | 2.28 ns (chain) | rare in the compiler (11 chains in total) |
| (Hashed, String) | 34.4 ns | 21.8 ns (chain; the String uncached) | |
| MonoType `MCustom` node (Canonical + 2 Strings, module, name, 2 Hashed children) | **135 ns** (`ValueHash.hash`); 135 ns `FNV.hashed` (today's `hashChild`) | **0.49 ns** slot read; 0.54 ns slot + new Hashed | the 13 s lives here: 13 s / 135 ns ≈ 10^8 node walks |

`javap` sizes:

| method | bytes | 325-byte inline limit |
|---|---|---|
| `Hasher.boxed` | ~964 | over |
| `Hasher.jsonNode` | 420 | over |
| `Hasher.array` | 250 | under |
| `stringRaw` | 105 | under |
| `slot` | 96 | under |
| `ValueHash.hash` | 43 | under |
| all prototype typed helpers | 6-45 | under |
| table CRC | 67 | under |
| Latin-1 CRC | 59 | under |

Expected saving on the self-compile:
- **Slots (option A or B with eager fill):** most of the ~13 s cold / ~10 s warm. Each node is then
  walked once instead of once per `hashChild` (plus the construction walk that happens today), and Kv
  lookups on slotted keys become O(1) under the top-level shortcut.
- **String caching** (with the phase-5 String) cuts the remaining walks by about 60% (4 CRCs of ~20 ns
  in a ~135 ns walk).
- **The typed chains alone** (lowering the ops without slots) are worth well under 1 s: Int keys
  already take the twin, and the compiler has 11 tuple/record chains.

Not measured: a full self-compile with the flags on, which cannot lower today, and the share of the
13 s that is `hashChild` against Kv `FNV.hash` of slotted keys. The JFR attribution in
`self-compile-performance.md` puts 14.3% of non-lexer samples in `IR.Mono` `hashChild` → ValueHash.

## 6. Risks and test plan

**Risks**

1. **Silent hash disagreement.** A chain helper or the slot shortcut that differs from `ValueHash`
   produces Kv/SeqDict misses rather than crashes. Specific hazards:
   - an `Empty` String;
   - `-0.0`;
   - a negative items count in `walk` unpacking (it must be a signed shift);
   - a `boolword` compared by `equals` rather than identity;
   - a slot used for a nested object.
2. **Laziness and races.** If `Hashed.hash` becomes lazy, its readers (`ValueHash.boxed`,
   `Hashed.equal`, `hashLong`) must use an accessor. Filling must be iterative. Concurrent fills are
   benign: every writer writes the same int.
3. **Memory.** Option A adds 8 bytes to about half of all constructor objects in every program. It
   must be measured (allocation volume of the self-compile) before it is chosen over option B.
4. **D10.** `ValueHash` already uses `invokedynamic` (`typeSwitch`, lambdas). New hash code must not,
   and the walker should be rewritten with `instanceof` chains, which is also a chance to split
   `boxed` under 325 bytes.
5. **Bootstrap / profile drift.** The JSON profile, the embedded profile, both profile tests and the
   Stage-1 rebuild must change in one step, or `jar-output.test.js` and ConfigJvmProfileTest fail.
6. **HashIdentity tests** stay SKIP-JVM: the representation still differs. The HashedIdentity pair
   must keep passing with absolute native numbers.

**Tests that exercise hashing on the JVM today**
- E2E, in `test/jvm/manifest.tsv`, tier e2e:
  - eco-system: `HashTest`, `HashTypedTest`, `HashBytesTest`, `HashConsTest`, `HashDeepTest`,
    `HashValueCallbackTest`;
  - eco-system Hashed tests: `HashedTest`, `HashedDictTest`, `HashedSetTest`, `HashedSpineTest`,
    `HashedWorkerTest`, `HashedViewTest`, `HashedParityTest`, `HashedRawPrimitiveTest`,
    `HashedIdentityTest`, `HashedIdentityGenericTest`, `HashedHttpMetadataTest`;
  - eco-system Kv/SeqDict/SeqSet tests: `KvCollisionTest`, `KvRandomizedTest`, `SeqDictChurnTest`,
    `SeqDictCollisionTest`, `SeqDictCompactionTest`, `SeqDictEqualityTest`, `SeqDictHashOnceTest`,
    `SeqDictKeyKindsTest`, `SeqDictMapTest`, `SeqDictOrderTest`, `SeqDictRandomizedTest`,
    `SeqDictReprKeysTest`, `SeqDictSemanticsTest`, `SeqDictShapeTest`, `SeqSetTest`;
  - eco-kernel: `HashNegativeSeedTest`.
  `HashIdentityTest` and `HashIdentityGenericTest` are SKIP-JVM.
- Kernel self-tests:
  - `jvm/test/kernel/EcoKernelTest.java:93-119`: absolute native numbers for FNV/Hashed;
  - `KernelTwinsTest.java`, `WalkHoldersTest.java`, `JsArrayTest.java`, `JsonAutoTest.java`;
  - `jvm/test/eco/runtime/ShapeClassesTest.java`.
- Fixtures:
  - `test/jvm/lowering/hash.mlir`: `eco.hash`, all kinds, native numbers;
  - `test/jvm/dialect/kernel-twins.mlir`: FNV twins.

**New fixtures needed**
- `test/jvm/lowering/hash-mix.mlir`:
  - a hand-written chain for `(Int, String)`, `(Float -0.0, Char, Bool)`, `{record with boolword}`;
  - an Empty String field;
  - a `hashed` field.
  Each with CHECK numbers taken from native `ecoc -emit=jit` (the method `hash.mlir` uses).
- `test/jvm/lowering/hash-walk.mlir`: `eco.hash.walk` after a 300-element list, so items go negative,
  then a record field gated by `arith.select`. It checks both unpacked results.
- `test/jvm/lowering/hashed-view.mlir`:
  - `construct.custom … hash_slot` + `eco.hashed.view`;
  - `eco.hash kind hashed` of the view equals `eco.hash kind value` of the plain object;
  - `eco.hashed.value` gives back the object (projection `checkcast` still works) and a raw `i64`
    from a `hashed_Int` wrapper;
  - `==` of view against wrapper.
- `test/jvm/lowering/hashed-worker.mlir`: a `@f$hashed` symbol called and mapped (`// MAP:`).
- `test/jvm/dialect/hash-ops.mlir`: the `jvm.invokestatic` descriptors chosen per kind
  (`mixInt (JJ)J`, … `walk (JJLjava/lang/Object;I)J`) and the signed unpack.
- Change `test/jvm/lowering/error-unsupported-op.mlir`, or add a fixture, so that a hash op is no
  longer expected to be rejected, while unknown kinds still are.
- Runtime self-test (`jvm/test/kernel/`): a randomized check that `HashOps` chains, `walk` and the slot
  shortcut equal `ValueHash.hash` on generated values. Include deep lists and records past the bounds.
- Gates, in order: lowering fixtures; the E2E hash tier above under the flipped profile; the full JVM
  E2E tier; then `jvm-bootstrap` (heavy lock) with M1 == M2 and jar1 == jar2 == jar3.
- Measurement: the cold/warm self-compile JFR profile before and after. The target is the ≈13 s /
  ≈10 s `ValueHash` share.
