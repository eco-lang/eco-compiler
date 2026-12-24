//===- SysWorkPool.hpp - Worker pool for short blocking syscalls ----------===//
//
// eco/system kernels need calls such as stat, open and readdir that may block, and the eco thread, which runs
// all Elm code, must not wait on them. This component runs such calls on a few shared worker threads and
// completes the Tasks that wait for them on the eco thread.
//
// One rule shapes everything here: a worker thread must never touch the Elm heap. A job is therefore split in
// two. Its *work* runs on a worker and produces a plain C++ value, held in a `PoolResult`. Its *completion*
// runs later on the eco thread and builds a Task from that value. In between, the result waits in a queue
// until `poolDrain`, which the pool adds to the eco/system async source (`addDrainSource`), pops it.
//
// A job is tied to the Task that waits for it by a resume token. Before `submit`, the caller parks the Task's
// resume closure and acquires the hold keyed by its token, as `Scheduler::parkResume` does. That hold keeps
// the event loop running, and must be released exactly once. Who releases it depends on how the job ends:
//
//   * The job finishes: `poolDrain` releases it, after resuming the Task if its resume is still parked. A kill
//     handle made by `makeKillHandle` takes the resume. Killing a Task that has no kill handle leaves it parked, so
//     the drain still completes the job, and only the resumed process is dropped.
//   * The job has a *hand-off* (`HandoffFn`) and that takes the token over, to start further work under it:
//     that work releases the hold, and the drain does not.
//   * `SysWorkPool::cancel` removes the job before a worker starts it: no result will arrive, so whoever
//     cancelled it releases the hold. A kill handle made by `makeKillHandle` does so.
//
// There are at most four workers, shared by all jobs, so a job that waits a long time delays the others.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_SYS_WORK_POOL_HPP
#define ECO_SYSTEM_CORE_SYS_WORK_POOL_HPP

#include "eco-system/Core/Core.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>

namespace Eco::System {

/// The result of one pool job: a value of any move-constructible type, or nothing, owned by this object.
///
/// It exists so that jobs with different result types share one queue. A result is made on a worker thread and
/// the collector does not see it, so the value must not refer to the Elm heap. `of` refuses an `HPointer` or
/// `Unboxable` at compile time, but cannot see one inside another type.
///
/// A `PoolResult` can be moved but not copied. Moving hands the value over, and the moved-from object is
/// empty. Destroying or resetting it destroys the value.
class PoolResult {
public:
    /// Creates an empty result.
    PoolResult() = default;
    /// Takes over the value of `o`, if any, leaving `o` empty.
    PoolResult(PoolResult&& o) noexcept { moveFrom(o); }
    /// Destroys the value held here, if any, and takes over that of `o`, leaving `o` empty. Assigning an
    /// object to itself does nothing.
    PoolResult& operator=(PoolResult&& o) noexcept {
        if (this != &o) { reset(); moveFrom(o); }
        return *this;
    }
    PoolResult(const PoolResult&) = delete;
    PoolResult& operator=(const PoolResult&) = delete;
    ~PoolResult() { reset(); }

    /// Returns a result holding `v`, moved or copied in, as a `std::decay_t<T>`. Throws whatever that
    /// type's constructor throws. A value of more than 64 bytes, of extended alignment, or whose move
    /// constructor may throw takes a separate C++ heap allocation, which may throw `std::bad_alloc`.
    template <typename T>
    static PoolResult of(T&& v) {
        using U = std::decay_t<T>;
        static_assert(!std::is_same_v<U, HPointer> && !std::is_same_v<U, Unboxable>,
                      "PoolResult must not hold heap references (G1)");
        static_assert(std::is_move_constructible_v<U>, "PoolResult needs a movable type");
        PoolResult r;
        if constexpr (fitsInline<U>()) {
            r.ptr_ = ::new (static_cast<void*>(r.buf_)) U(std::forward<T>(v));
            r.inline_ = true;
        } else {
            r.ptr_ = new U(std::forward<T>(v));
            r.inline_ = false;
        }
        r.vt_ = &vtableFor<U>;
        return r;
    }

    /// Returns whether the result holds no value.
    bool empty() const { return vt_ == nullptr; }

    /// Returns whether the result holds a value of exactly type `T`. `of` stores a decayed type, so `T` must
    /// have no `const` or reference to match.
    template <typename T>
    bool holds() const { return vt_ == &vtableFor<T>; }

    /// Returns the held value, which must be of type `T` as `holds` decides. On a mismatch, including an
    /// empty result, prints a message to stderr and aborts the process. The reference is valid until the
    /// result is reset, assigned to, moved from or destroyed.
    template <typename T>
    T& as() {
        if (!holds<T>()) {
            std::fprintf(stderr, "[eco-system] FATAL: PoolResult::as<T>() type mismatch\n");
            std::fflush(stderr);
            std::abort();
        }
        return *static_cast<T*>(ptr_);
    }

    /// Destroys the held value, if any, leaving the result empty.
    void reset() {
        if (vt_) {
            if (inline_) vt_->destroyInline(ptr_);
            else vt_->destroyHeap(ptr_);
        }
        vt_ = nullptr;
        ptr_ = nullptr;
        inline_ = false;
    }

private:
    /// The size in bytes of the inline buffer, the largest value held without a separate allocation.
    static constexpr size_t kInline = 64;

    /// The operations on one held type: destroying it inline or on the C++ heap, and moving an inline
    /// value. There is one table per type, and its address identifies the type for `holds`.
    struct VTable {
        void (*destroyInline)(void*);
        void (*destroyHeap)(void*);
        void* (*moveInline)(void* dst, void* src);   // move src into dst, destroy src, return dst
    };

    /// Returns whether a value of type `U` is held inline: small enough for the buffer, aligned no more
    /// strictly than it, and with a move constructor that cannot throw, so that moving a result cannot fail.
    template <typename U>
    static constexpr bool fitsInline() {
        return sizeof(U) <= kInline && alignof(U) <= alignof(std::max_align_t) &&
               std::is_nothrow_move_constructible_v<U>;
    }

    /// Destroys the inline `U` at `p` without freeing its storage.
    template <typename U>
    static void destroyInlineImpl(void* p) { static_cast<U*>(p)->~U(); }
    /// Destroys and frees the `U` at `p`, which `of` allocated with `new`.
    template <typename U>
    static void destroyHeapImpl(void* p) { delete static_cast<U*>(p); }
    /// Move-constructs the inline `U` at `src` into the storage at `dst`, destroys the one at `src`, and
    /// returns the new object's address. For a type that is never held inline it does nothing and returns
    /// null.
    template <typename U>
    static void* moveInlineImpl(void* dst, void* src) {
        if constexpr (fitsInline<U>()) {
            U* s = static_cast<U*>(src);
            U* d = ::new (dst) U(std::move(*s));
            s->~U();
            return d;
        } else {
            (void)dst; (void)src;
            return nullptr;   // never inline
        }
    }

    /// The operations on a held `U`. The address of this object identifies the type.
    template <typename U>
    static inline const VTable vtableFor{&destroyInlineImpl<U>, &destroyHeapImpl<U>,
                                         &moveInlineImpl<U>};

    /// Takes the value of `o`, which must not be this object, into this empty object, leaving `o` empty.
    /// An inline value is moved into this object's buffer; a heap value's pointer is taken over.
    void moveFrom(PoolResult& o) noexcept {
        vt_ = o.vt_;
        inline_ = o.inline_;
        if (!vt_) { ptr_ = nullptr; return; }
        if (inline_) ptr_ = vt_->moveInline(buf_, o.ptr_);   // destroys o's copy
        else ptr_ = o.ptr_;
        o.vt_ = nullptr;
        o.ptr_ = nullptr;
        o.inline_ = false;
    }

    alignas(std::max_align_t) unsigned char buf_[kInline];
    void* ptr_ = nullptr;          ///< The held value, in `buf_` or on the C++ heap; null when empty.
    const VTable* vt_ = nullptr;   ///< The held type's operations; null exactly when empty.
    bool inline_ = false;          ///< Whether the value is in `buf_` rather than separately allocated.
};

/// A job's completion: returns the Task that the waiting Task is resumed with, built from the job's result.
///
/// `poolDrain` calls it on the eco thread, at most once for a job. It is not called when the job's work or
/// hand-off threw, when the resume is no longer parked (a kill handle made by `makeKillHandle` takes it), or when a
/// hand-off took the token over. It may allocate on the Elm heap and may move the value out of the result, but must not
/// keep a reference to it, since the drain destroys it afterwards. If it throws, the drain resumes the Task with
/// `detail::failureFor` of the job's shape instead, which for `ErrShape::Never` ends the process.
using CompleteFn = HPointer (*)(PoolResult&);

/// A job's hand-off: offered the job's token and result before `poolDrain` completes the job, so that it can start
/// further work under the same token.
///
/// `poolDrain` calls it on the eco thread, once for each finished job that has one, even if the job's work threw (the
/// result is then a `PoolException`) or the waiting Task was killed. The drain has not looked for the resume yet, so
/// a hand-off must recognise a killed Task itself, from its own record of the kill handle's cancel.
///
/// Returning true means it took the token over: the parked resume and the hold now belong to the work it started, and
/// the drain neither resumes the Task nor releases the hold. It then destroys the result, so the hand-off must have
/// moved or copied out whatever that work needs. Returning false has the drain finish the job as usual, with the same
/// result, so the hand-off must have left that intact. A hand-off that throws must have taken nothing over: the drain
/// then finishes the job as if its work had thrown that exception.
using HandoffFn = bool (*)(uint64_t token, PoolResult&);

/// The result that stands in for a job's own when its work or its hand-off throws. It carries the exception's message,
/// or a fixed message for an exception not derived from `std::exception`. If copying the message ran out of
/// memory, `what` is empty.
///
/// `poolDrain` does not pass it to the completion. Unless a hand-off took the token over or the resume is no longer
/// parked, the drain resumes the Task with `detail::failureFor` of the job's shape and this message, or "out of memory
/// in kernel" for an empty one. For `ErrShape::Never` that ends the process.
struct PoolException {
    std::string what;
};

/// The process's pool of worker threads for short blocking calls.
///
/// There is one pool, obtained through `instance`. Once `instance` has returned it, it is never destroyed, and
/// its workers are detached threads that run for the life of the process, so exiting the process never
/// destroys the pool under a running worker.
///
/// Jobs are started in the order they were submitted, by whichever worker is free, so several may run at once
/// and finish in any order. Results are delivered in the order they were queued by the workers.
class SysWorkPool {
public:
    /// Returns the pool, creating it and starting its workers on the first call. The first call must be
    /// made on the eco thread, since creating the pool binds `Scheduler::instance()`. If starting a
    /// worker thread fails with `std::system_error`, the pool runs with those already started and says so once on
    /// stderr, or, if there are none, the call throws that error and the next call tries again.
    static SysWorkPool& instance();

    /// Queues a job for `token`, a resume token whose resume the caller has parked and whose hold it has
    /// acquired, as `Scheduler::parkResume` does. Must be called on the eco thread. If it throws, no job was
    /// queued, and the resume and the hold are still the caller's to deal with.
    ///
    /// A worker runs `work`, which must not touch the Elm heap or call Elm. `work` is destroyed on that worker
    /// before its result is queued. If the resume is still parked when `poolDrain` reaches the result, the drain
    /// passes the result to `complete`, which must not be null, and resumes the Task with what that returns, or with
    /// `detail::failureFor(shape, message)` if `work` or `complete` threw; for `ErrShape::Never` that ends the
    /// process. A kill handle made by `makeKillHandle` takes the resume; without a kill handle, killing the Task does
    /// not keep `complete` from running.
    void submit(uint64_t token, std::function<PoolResult()> work,
                CompleteFn complete, ErrShape shape = ErrShape::FErr);
    /// Queues a job as the other overload does, whose result is first offered to `handoff`, as `HandoffFn` describes.
    /// A two-step operation can so start its second step under the same token, with no Task in between to be
    /// killed. A null `handoff` means none.
    void submit(uint64_t token, std::function<PoolResult()> work,
                CompleteFn complete, ErrShape shape, HandoffFn handoff);

    /// Removes the job for `token` if no worker has started it, and returns whether it removed one. A job
    /// that is running or finished is left alone, and its result still reaches `poolDrain`. On true, the
    /// caller must release the token's hold, since no result will arrive to release it. This is what
    /// `CancelFn` requires, so `cancel` can be given to `makeKillHandle`, whose handle then releases it.
    ///
    /// The removed job's work is destroyed on the calling thread. The search through the queued jobs is
    /// linear. If there is no pool yet, this creates it, under the rules of `instance`.
    static bool cancel(uint64_t token);

    /// One finished job, as it waits for `poolDrain`.
    struct Item {
        uint64_t token = 0;
        /// What the job's work returned, or a `PoolException` if it threw.
        PoolResult result;
        CompleteFn complete = nullptr;
        /// The failure shape for a `PoolException` result or a throwing `complete`.
        ErrShape shape = ErrShape::FErr;
        /// The job's hand-off, or null for none.
        HandoffFn handoff = nullptr;
    };

    /// Moves the finished job that was queued first into `out`, replacing what it held, and returns true. When
    /// none is waiting, returns false at once and leaves `out` unchanged. The caller takes on the duty to resume
    /// the job's Task and release its hold.
    bool tryPop(Item& out);
    /// Returns whether a finished job is waiting. May be called from any thread, and takes no lock, so the
    /// Scheduler can call it with its own lock held.
    bool hasReady() const { return readyCount_.load(std::memory_order_acquire) > 0; }

    /// Returns the number of worker threads: the smaller of 4 and `std::thread::hardware_concurrency()`, or 1 when that
    /// reports 0. If starting a worker failed after at least one had started, it is the number started before the
    /// failure, since no later one is tried.
    size_t threadCount() const { return nThreads_; }

#if ECO_TEST_HOOKS
    /// Test-only: makes the next `submit` throw `std::bad_alloc` before it queues anything. The fault
    /// fires once and then disarms itself. Any thread may arm it.
    static void failNextSubmitForTest();

    /// A function that starts one worker thread running `body`, detached. It reports a failure by throwing,
    /// as `std::thread`'s constructor does (`std::system_error`).
    using StartWorkerFn = void (*)(std::function<void()> body);
    /// Test-only: replaces the function that starts each worker, and returns the previous one. Null restores
    /// the default, which starts a detached `std::thread`. It has an effect only if called before `instance`
    /// creates the pool, so that a test can make starting a worker fail.
    static StartWorkerFn setWorkerStarterForTest(StartWorkerFn fn);
#endif

private:
    /// Binds the Scheduler and starts the worker threads. Throws the `std::system_error` of a failure to
    /// start the first.
    SysWorkPool();
    ~SysWorkPool() = default;

    /// Runs one worker for ever: takes the oldest queued job, waiting while there is none, runs it, queues
    /// its result and wakes the Scheduler. An exception from the job's work becomes a `PoolException` result.
    /// If the result cannot be queued, it ends the process with `Eco::Kernel::reportFatal`.
    void workerLoop();

    /// One job waiting for a worker.
    struct Job {
        uint64_t token;
        std::function<PoolResult()> work;
        CompleteFn complete;
        ErrShape shape;
        HandoffFn handoff = nullptr;
    };

    // Jobs not yet started, guarded by `jobsMutex_`. Workers wait on `jobsCV_` while the queue is empty.
    std::mutex jobsMutex_;
    std::condition_variable jobsCV_;
    std::deque<Job> jobs_;

    // Finished jobs, guarded by `readyMutex_`. `readyCount_` is the number of them, kept so that `hasReady`
    // need not take the lock.
    std::mutex readyMutex_;
    std::deque<Item> ready_;
    std::atomic<size_t> readyCount_{0};

    /// The process's Scheduler, which is never destroyed. The constructor sets it, before it starts a worker,
    /// so that workers need not call `Scheduler::instance()`. Null only until then.
    Scheduler* sched_ = nullptr;
    size_t nThreads_ = 0;
};

/// Completes every finished pool job, resuming the Task that waits for it. Must be called on the eco thread. It is
/// the pool's drain in the eco/system async source, and may also be called directly.
///
/// A job with a hand-off is first offered to it, and if the hand-off took the token over, the drain then only destroys
/// the result. Otherwise the drain takes the resume parked under the job's token. If there is none, as when a kill
/// handle has taken it, the result is dropped. If there is one, it is called with the Task the job's `CompleteFn`
/// returns, or with a failure of the job's shape if the work, the hand-off or the completion threw (for
/// `ErrShape::Never`, that ends the process instead). In both cases the token's hold is then released, once.
///
/// If any Task was resumed, it finally runs the Scheduler's queue with `Scheduler::drain`. An exception thrown while
/// the drain builds a failure Task or calls a resume leaves this function: that job's hold is still released, but the
/// results behind it stay queued and the Scheduler's queue is not run.
void poolDrain();

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_SYS_WORK_POOL_HPP
