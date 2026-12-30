#ifndef ECO_MVAR_HPP
#define ECO_MVAR_HPP

// All Elm processes run on one thread, so a process that has to wait for another cannot block. MVars are how a
// native program's processes wait for each other and hand each other values.
//
// An *MVar* is a box that is either empty or full, a full one holding one value. It is named by an integer id. Ids
// count up from 1 and are never reused, not even after `drop`. A process that reads or takes from an empty MVar, or
// puts into a full one, is *parked*: it is set aside until another process's operation lets it go on, and other
// processes run meanwhile. A parked process has a hold (`Liveness.hpp`) of kind `HoldKind::Task`, which keeps the
// event loop running. An MVar has three queues of parked processes, each in arrival order:
//
// - *readers* called `read` while it was empty. The next value to arrive resumes all of them.
// - *takers* called `take` while it was empty. The next value to arrive goes to the first one, which consumes it.
// - *putters* called `put` while it was full, each with its value. When a take empties the MVar, the first one's
//   value goes in and that process is resumed with Unit.
//
// So, between operations, a full MVar has no readers or takers, and an empty one has no putters.
//
// Killing a parked process does not take it out of its queue or release its hold. A value that reaches a killed taker
// is lost, and the value of a killed putter still goes in when its turn comes.
//
// `read`, `take`, `put` and `drop` only make a Task. The operation happens when the Task runs, and again each time it
// runs, so a Task value can be shared. The `id` they take is the 64 bits of the Int that `newEmpty` returned. If no
// MVar has that id when the Task runs, `drop` succeeds and the others fail with the IO error tuple of
// `KernelHelpers.hpp`: tag 0, an empty path and the message "MVar not found: <id>".
//
// A value has a *slot kind*, which says what its 64 bits are: 0 the word of an `HPointer`, 1 a raw Int, 2 a raw Float,
// 3 a raw Char. An MVar keeps a value in the kind it was put with, and hands it on in that kind without boxing it.
// The values are kept outside the Elm heap, where the collector finds them only through the scanner that
// `registerGcRootScanner` describes.
//
// Every function here must be called on the eco thread, the one that runs Elm code: the state is shared and nothing
// locks it. `read`, `take`, `put` and `drop` allocate on the Elm heap, so each is a *GC point*, a call that may run a
// collection. The Task word each returns is not rooted.

#include <cstdint>

namespace Eco::Kernel::MVar {

/// Creates an empty MVar and returns its id. It does so at once, not in a Task, and does not collect.
int64_t newEmpty();

/// Returns the word of a Task that succeeds with the value in MVar `id` and leaves it there. If the MVar is empty, the
/// process that runs the Task is parked, and the Task succeeds with the next value to arrive.
uint64_t read(uint64_t id);

/// Returns the word of a Task that takes the value out of MVar `id` and succeeds with it. If the MVar is empty, the
/// process that runs the Task is parked until it is the first taker when a value arrives.
///
/// If putters are parked, the first one's value goes into the MVar and that process is queued to run ahead of the one
/// that took.
uint64_t take(uint64_t id);

/// Returns the word of a Task that puts a value into MVar `id` and succeeds with Unit. If the MVar is full, the process
/// that runs the Task is parked until a take makes room for its value.
///
/// `bits` is the value and `kind` its slot kind, which must be 0 to 3 and is not checked. The Task keeps a value of
/// kind 0 reachable, but the caller must root `bits` if it uses the word after this call.
///
/// A value that arrives in an empty MVar resumes every reader and then goes to the first taker. It stays in the MVar
/// only if there was no taker.
uint64_t put(uint64_t id, uint64_t bits, uint8_t kind);

/// Returns the word of a Task that removes MVar `id`, with any value in it, and succeeds with Unit. An `id` that names
/// no MVar is not an error.
///
/// Processes parked on the MVar never resume. Their holds are released, so they no longer keep the event loop
/// running, and the values of parked putters are discarded.
uint64_t drop(uint64_t id);

/// Makes the collector keep the values of kind 0 that MVars and parked putters hold, and update their words when the
/// objects move.
///
/// It adds a root scanner to the calling thread's root set, once per heap generation (`Allocator::heapGeneration`);
/// another call in the same generation does nothing. The thread must have a heap. After `Allocator::reset`, which
/// starts a new generation, no call is needed: the first MVar operation to run discards the MVars of the old heap and
/// adds the scanner for the new one. If `Allocator::cleanupThread` destroys the heap that has the scanner, a heap that
/// replaces it in the same generation gets none.
void registerGcRootScanner();

} // namespace Eco::Kernel::MVar

#endif // ECO_MVAR_HPP
