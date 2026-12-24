module Eco.GC exposing (GCReport, minorGC, majorGC)

{-| Lets a program ask for a garbage collection at a moment it chooses, and see
what the collection did.

The memory belongs to whatever runs the program, so what a request achieves
depends on it. Native code has eco's own heap, in two parts: a nursery, which a
minor collection collects, and an old generation, which a major collection
collects. On the JVM and under JavaScript the heap is the virtual machine's, and
so is the decision how, or whether, to collect.

Each collection answers with a `GCReport`. Its values are observations, for
logging only. They vary from run to run and from host to host, so a program must
not decide anything by them.


# Collections

@docs GCReport, minorGC, majorGC

-}

import Eco.Kernel.GC
import Json.Decode as D
import Task exposing (Task)


{-| What one collection did: how long it took, and the state of memory around
it. A field ending in `Ns` is a time in nanoseconds. The memory fields are in
bytes. A figure the host does not have is 0, unless said otherwise below.

`kind` is `"minor"` or `"major"`, after the collection asked for, or `"error"`
when the kernel's report could not be read. Every other field is then 0, though
a collection may have run.

`collected` is 0 when JavaScript offers no way to collect, as in Node without
`--expose-gc`, and otherwise 1. That includes a minor collection on the JVM,
which does nothing.

`totalNs` covers the whole request natively, and only the collection elsewhere.
`gcNs`, `sweepNs`, `shrinkNs`, `discardNs` and `trimNs` are the steps of a native
major collection, which `majorGC` describes. Any other request has only the
first, and the rest are 0.

`rssBefore`, `rssAfterDiscard` and `rssAfter` are the resident set size of the
process, which is the memory it occupies: at the start, once released pages have
been discarded, and at the end. Only a native major collection measures the last
two separately. Elsewhere they are the same.

The fields starting with `old` describe the old generation natively, and the
whole heap elsewhere. Natively, "in use" is memory acquired and not yet
released, and "pending" is memory released and waiting to be discarded, so still
occupied. `oldHighWater` is the most ever committed natively, the most in use
that any report has seen on the JVM, and the present size of the heap under
JavaScript, where it can fall.

`liveAfterMark` is what the last major collection found alive, or 0 when the
request ran none. On the JVM and under JavaScript it is the memory in use after
a major collection.

`releasedBytes` is what the old generation gave up during the request, or on the
JVM how far the memory in use fell. `shrinkReleasedBytes` is how much the old
generation's memory in use fell in the shrink step. `discardedBytes` is how much
released memory was handed over to be discarded. `nurseryCommitted` is the size
of the nursery afterwards.

`minorCount` and `majorCount` are totals so far, not only for this request. On
the JVM they count requests, and under JavaScript they are 0. Natively,
`majorsRun` is the number of major collections in this request, and a minor
collection can lead to one. Elsewhere it is 1 when a major collection was asked
for and `collected` is 1, and otherwise 0.

`trimResult` is what the C library's `malloc_trim` returned, or -1 when it was
not called. On the JVM it is 0.

-}
type alias GCReport =
    { kind : String
    , collected : Int
    , totalNs : Int
    , gcNs : Int
    , sweepNs : Int
    , shrinkNs : Int
    , discardNs : Int
    , trimNs : Int
    , rssBefore : Int
    , rssAfterDiscard : Int
    , rssAfter : Int
    , oldInUseBefore : Int
    , oldInUseAfter : Int
    , oldPendingBefore : Int
    , oldPendingAfter : Int
    , oldHighWater : Int
    , liveAfterMark : Int
    , releasedBytes : Int
    , shrinkReleasedBytes : Int
    , discardedBytes : Int
    , nurseryCommitted : Int
    , minorCount : Int
    , majorCount : Int
    , majorsRun : Int
    , trimResult : Int
    }


{-| A task that asks for a minor collection each time it runs, and gives the
report.

Natively this collects the nursery, and can go on to run a major collection. On
the JVM it does nothing but report. Under JavaScript it collects only where the
host exposes a `gc` function.

-}
minorGC : Task Never GCReport
minorGC =
    Task.map decode minorRaw


{-| A task that asks for a major collection each time it runs, and gives the
report.

Natively it goes on to give up unused memory. After the collection it finishes
the sweep, which frees what was found dead, shrinks the old generation, and
discards the pages that were released, unless discarding is turned off. Where
the C library is glibc it also trims the memory held by `malloc`.

On the JVM it is a call of `System.gc()`, which is a request. Under JavaScript
it collects only where the host exposes a `gc` function.

-}
majorGC : Task Never GCReport
majorGC =
    Task.map decode majorRaw


{-| The task behind `minorGC`, giving the report as the kernel's JSON text.
-}
minorRaw : Task Never String
minorRaw =
    Eco.Kernel.GC.minorGC


{-| The task behind `majorGC`, giving the report as the kernel's JSON text.
-}
majorRaw : Task Never String
majorRaw =
    Eco.Kernel.GC.majorGC



-- DECODING


{-| Reads a report from the kernel's JSON text, giving `zero` when the text is
not a complete report.
-}
decode : String -> GCReport
decode json =
    case D.decodeString reportDecoder json of
        Ok report ->
            report

        Err _ ->
            zero


{-| Produces a decoder that applies the function from the second decoder to the
value from the first, so that a record of many fields can be decoded one field
at a time.
-}
andMap : D.Decoder a -> D.Decoder (a -> b) -> D.Decoder b
andMap =
    D.map2 (|>)


{-| A decoder for a complete report: a JSON object with a key for each field of
`GCReport`, under the field's own name. A missing key is an error.

The fields are applied by position, so they must stay in the order in which
`GCReport` declares them.

-}
reportDecoder : D.Decoder GCReport
reportDecoder =
    D.succeed GCReport
        |> andMap (D.field "kind" D.string)
        |> andMap (D.field "collected" D.int)
        |> andMap (D.field "totalNs" D.int)
        |> andMap (D.field "gcNs" D.int)
        |> andMap (D.field "sweepNs" D.int)
        |> andMap (D.field "shrinkNs" D.int)
        |> andMap (D.field "discardNs" D.int)
        |> andMap (D.field "trimNs" D.int)
        |> andMap (D.field "rssBefore" D.int)
        |> andMap (D.field "rssAfterDiscard" D.int)
        |> andMap (D.field "rssAfter" D.int)
        |> andMap (D.field "oldInUseBefore" D.int)
        |> andMap (D.field "oldInUseAfter" D.int)
        |> andMap (D.field "oldPendingBefore" D.int)
        |> andMap (D.field "oldPendingAfter" D.int)
        |> andMap (D.field "oldHighWater" D.int)
        |> andMap (D.field "liveAfterMark" D.int)
        |> andMap (D.field "releasedBytes" D.int)
        |> andMap (D.field "shrinkReleasedBytes" D.int)
        |> andMap (D.field "discardedBytes" D.int)
        |> andMap (D.field "nurseryCommitted" D.int)
        |> andMap (D.field "minorCount" D.int)
        |> andMap (D.field "majorCount" D.int)
        |> andMap (D.field "majorsRun" D.int)
        |> andMap (D.field "trimResult" D.int)


{-| The report given when the kernel's could not be read: its `kind` is
`"error"` and every number is 0.
-}
zero : GCReport
zero =
    { kind = "error"
    , collected = 0
    , totalNs = 0
    , gcNs = 0
    , sweepNs = 0
    , shrinkNs = 0
    , discardNs = 0
    , trimNs = 0
    , rssBefore = 0
    , rssAfterDiscard = 0
    , rssAfter = 0
    , oldInUseBefore = 0
    , oldInUseAfter = 0
    , oldPendingBefore = 0
    , oldPendingAfter = 0
    , oldHighWater = 0
    , liveAfterMark = 0
    , releasedBytes = 0
    , shrinkReleasedBytes = 0
    , discardedBytes = 0
    , nurseryCommitted = 0
    , minorCount = 0
    , majorCount = 0
    , majorsRun = 0
    , trimResult = 0
    }
