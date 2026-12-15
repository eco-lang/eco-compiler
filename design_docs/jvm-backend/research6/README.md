# Research 6: the slowest JVM benchmarks against eco native (2026-12-14)

Scope: the ten slowest rows of the earlier native-vs-JVM run (`../benchmarks-native-vs-jvm.md`).
Each report explains the gap, the native technique behind it, and a measured JVM prototype.

| Report | Workloads | Earlier → final tree | Measured with prototype |
|---|---|---|---|
| [R1-string-search.md](R1-string-search.md) | string-search-contains/indexes-{flat,utf8,rope} | 11.8-33.5x → 1.7-4.2x | 0.56-1.03x (cached `java.lang.String` view + `indexOf(int)` intrinsic) |
| [R1-string-search.md](R1-string-search.md) | string-eq-prefix | 25.4x → 0.81x | already fixed by hash rejection (phase 5) |
| [R2-bytes-frame.md](R2-bytes-frame.md) | bytes-frame, bytes-frame-prefixed | 15.6 / 12.7x → unchanged | about 1.6 / 1.5x (bytes encoder fusion lowered in eco-jvmc) |
| [R3-list-take-drop.md](R3-list-take-drop.md) | list-take-drop | 11.1x → 10.75x (honest ~8.4x) | 4.7x (forward cons construction); 6x with the one-hour take fix |
| [R4-chunked-lists.md](R4-chunked-lists.md) | native chunked lists; list-take-drop, list-length and the ListSpans rows | 4.7x / 182x after R3 | about 1x with chunk views as `Cons` subclasses (consumers first, staged) |

Ranked recommendations across the three reports:
1. Lower fused bytes encoders in eco-jvmc and enable `bytesFusion.enabled` in the JVM profile (R2).
2. Cached-view string search with a rarest-unit filter, plus a first+last pair-filter fallback (R1).
3. Forward cons construction in `ListOps`/`Rt.listAppend`/`ListBuilder`/List kernels (R3; needs a
   JVM_REP_004 amendment); the bounded length walk in `ListOps.take` as an immediate fix.
4. Chunked lists as `Cons` views, consumers before producers (R4), after item 3.
5. Deferred: Vector API (launcher/`--add-modules`, cold start), GC tuning.

Implementation plan: `plans/jvm-phase6-00-master.md` and children.
