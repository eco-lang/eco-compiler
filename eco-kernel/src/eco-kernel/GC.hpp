// An Elm program can ask for a garbage collection and find out what it did, through the Elm module `Eco.GC`. This
// header declares the two kernel functions behind that module in native programs.
//
// Each function only makes a Task. The collection happens when the Task runs, once for each run, and not when the
// function is called. The collection itself is the allocator's: `Elm::Allocator::collectMinor` or
// `Elm::Allocator::collectMajorAndRelease`, which return an `Elm::GCReport`, a record of counters and timings taken
// before and after.
//
// The Task succeeds with that report as an Elm String holding one JSON object, which `Eco.GC` decodes. A String keeps
// the C++ code and the Elm code from having to agree on the layout of a record. What they do have to agree on, by
// hand, is the set of keys: `kind`, which is `"minor"` or `"major"`; `collected`, which is always 1 here; and the name
// of each other report field in camel case, such as `totalNs` for `total_ns`, with an integer value. The JavaScript and
// JVM versions of this kernel are separate code that writes the same keys, so a change to the keys has to be made in
// all of them. If a report could not be formatted, the String would be `{"kind":"error"}`.
//
// The report is for logging, and a program must not choose what to do by it. Its timings and resident set sizes vary
// from run to run, and several other fields mean something else, or are always 0, in the JavaScript and JVM versions.
// Nothing enforces this.

#ifndef ECO_GC_HPP
#define ECO_GC_HPP

#include <cstdint>

namespace Eco::Kernel::GC {

/// Returns the word of a new Task that, each time it runs, runs a minor collection and succeeds with its report. A
/// minor collection is one of the nursery, where most new objects are made. It may also do some of the work of a major
/// collection; the report's `majorsRun` counts only a major whose mark it completed.
///
/// The word is the bits of an `Elm::HPointer`, and is not rooted. Making the Task allocates, so the call is itself a
/// GC point: it may run a collection, which can move or free an object the caller has not rooted.
uint64_t minorGC();

/// Returns the word of a new Task that, each time it runs, runs a major collection, releases unused memory, and
/// succeeds with a report of both.
///
/// The Task does more than collect. It finishes the sweep, shrinks the old generation, and gives unused memory back to
/// the operating system as far as `Elm::Allocator::collectMajorAndRelease` describes. All of this is done before the
/// Task succeeds.
///
/// The word is not rooted, and the call is a GC point, as for `minorGC`.
uint64_t majorGC();

} // namespace Eco::Kernel::GC

#endif // ECO_GC_HPP
