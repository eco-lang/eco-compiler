#ifndef ECO_NURSERYSPACE_H
#define ECO_NURSERYSPACE_H

// Most Elm values are dead soon after they are made, so a heap gives new objects a space of their own that is cheap to
// allocate in and cheap to empty. That space is the nursery, and an object in it is *young*. `NurserySpace` is the
// nursery of one heap, together with the *minor collection* that empties it.
//
// Allocation moves one pointer towards a limit. A minor collection starts from the roots, copies the live objects out,
// and leaves the dead ones where they are for the space to be reused whole. Its cost therefore follows what survives,
// not what was allocated, and there is no free list.
//
// The limit is where a minor collection becomes due, and usually not the end of the memory. Nothing in this component
// collects when the limit is reached. `allocate` returns null, and the heap that owns the nursery, `ThreadLocalHeap`,
// decides what to do. Compiled code allocates from the same pointer and limit without a call.
//
// An object that lives on is *promoted*: copied into the old generation, `OldGenSpace`. How it gets there depends on
// the layout of the nursery, which `HeapConfig::nursery_regions` selects. The default setting is automatic, and
// `HeapConfig::resolveNurseryRegions` turns it into region mode. Semi-space mode has to be asked for, with 0.
//
// - In *region mode* the *mutator*, the thread that runs Elm code, allocates in an extent called *eden*. A minor
//   collection copies the survivors of eden into another extent, and never promotes. An extent of survivors is promoted
//   later as a whole, by a *tenure job*, which may run on a collector thread while the mutator runs. The results of a
//   job reach the heap when the job is *merged*, normally inside a later pause. `NurseryRegions.hpp` describes the
//   extents and defines their data.
//
// - In *semi-space mode* there are two extents of equal capacity, *from-space* and *to-space*. The mutator allocates in
//   from-space. A minor collection copies each live object to to-space and adds one to its age, or promotes it if its
//   age, the `age` field of its header, has reached the promotion age. The two extents then swap roles. The copies now
//   at the start of from-space are the *survivor prefix*, and allocation goes on after them.
//
// Several private functions are named after from-space and to-space but are called in either mode. In region mode they
// treat the whole nursery as from-space, and to-space is empty.
//
// No record is kept of references from old objects to young ones, and the mutator has no write barrier, because such
// references are not supposed to exist. Elm values are immutable, so an object refers only to objects made before it
// or together with it, and these are due for promotion no later than it is. The exception is an object that runtime
// code is still filling in, a *builder*, whose header has the `builder` bit set. A builder keeps age 0 and is never
// promoted. If other code writes a young reference into an object that has survived, nothing finds that reference
// after the object is promoted. Validate builds (`ECO_HEAP_VALIDATE`) check for this.
//
// Two kinds of young thing lie outside the nursery's memory, in blocks of the old generation, and are never moved. A
// *young large object* (YLOS in names here) is aged and promoted where it is. The contents of a large String or
// Bytes, its *large body*, are not an object: the String or Bytes is a small header object that refers to them. For
// an external one, the body is a record of where the contents are. A minor collection stamps each body whose header
// it reaches, unless it promotes the header, which makes the body old too. `OldGenSpace` then frees the young bodies
// left without the stamp.
//
// A minor collection may copy on several threads. The claim protocol of `MinorWork.hpp` settles which of them copies
// an object. They divide the extent they copy into in pieces (LABs, defined there too) and cover any unused end left
// among the copies with a *filler*, a dead object with tag `Tag_Free`. Region mode also turns dead survivors into
// fillers. The figures that decide when to collect and when to grow count *object bytes*, which leave fillers out, so
// that they do not depend on the number of threads.
//
// A nursery belongs to the mutator that owns its heap. No lock protects it, so no other thread may call it. Threads
// that help with a collection or a tenure job are the exception, and they enter through private functions. An address
// in the nursery must be taken as good only until the next minor collection, unless it is held in a root, which the
// collection updates.
//
// Most of this header is the private machinery of the collections, in three groups: the serial copier (`evacuate`,
// `scanObject`); the parallel copier, defined in NurseryParallel.cpp, where many names end in `P`; and region mode,
// defined in NurseryRegion.cpp and NurseryTenure.cpp, where many names end in `R` or begin with `tenure`.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include "AllocatorCommon.hpp"
#include "MarkWork.hpp"
#include "MinorWork.hpp"
#include "NurseryRegions.hpp"
#include "P1Census.hpp"
#include "GCStats.hpp"
#include "OldGenSpace.hpp"
#include "RootSet.hpp"
#include "StackMapRoots.hpp"

namespace Elm {

class Allocator;
class ThreadLocalHeap;
class NurserySpaceTestAccess;

/// The nursery of one heap and its minor collector.
///
/// A new `NurserySpace` holds no memory. A friend must give it some by calling `initialize` before it is used. It then
/// holds one slot of the `Allocator`'s nursery region, which it gives back when it is destroyed.
///
/// In region mode the owner must call `tenureTeardown` before destroying the nursery and before destroying the old
/// generation, because the destructor does not finish a tenure job. A `NurserySpace` cannot be copied or moved, and
/// compiled code keeps the address of its allocation state.
///
/// Everything here is for the mutator that owns the heap, and takes no lock against a second caller. The helper threads
/// of a collection have finished with the nursery when the call that used them returns. The one kind of work that goes
/// on after a call is a tenure job that `tenureLaunch` started on the collector, which lasts until `tenureJoin` or
/// `tenureTeardown`.
class NurserySpace {
public:
    /// Creates a nursery that holds no memory. `initialize` must be called before anything is allocated.
    NurserySpace();
    ~NurserySpace();

    /// The nursery's allocation state: the next free byte, and the limit that an allocation may not pass.
    ///
    /// An allocation of `size` bytes, a multiple of 8, fits if `ptr + size <= end`. `end` is normally the point at
    /// which a minor collection becomes due, so that one comparison answers both whether there is room and whether to
    /// collect. Memory may remain past it. `end` may also be below `ptr`, which means that a collection is due, so
    /// `end - ptr` must not be taken as an unsigned size.
    ///
    /// This is the live state, not a copy. Compiled code allocates by reading and writing it at the address `bumpState`
    /// returns, so `ptr` must stay at offset 0 and `end` at offset 8. The members are public, and nothing checks what
    /// is written to them.
    struct NurseryBump {
        char* ptr;
        char* end;
    };
    static_assert(offsetof(NurseryBump, ptr) == 0 && offsetof(NurseryBump, end) == 8,
                  "NurseryBump layout is ABI for the inline-alloc expansion");

    /// Returns the address of the allocation state. It is the same for the life of the nursery, and its contents change
    /// with each allocation and collection. It works in both modes.
    NurseryBump* bumpState() { return &bump_; }

    /// Returns the lowest address at which an object has been allocated since the last minor collection. Every object
    /// from there to the bump pointer has survived no collection, and no other object of the nursery has.
    char* freshBase() const { return survivor_end_; }

    /// Allocates `size` bytes, rounded up to a multiple of 8, and returns their address, or null if they do not fit
    /// below the limit.
    ///
    /// It never collects, and works in both modes. After a null the caller should run a minor collection and try
    /// again; the nursery does not do it. That try can fail too, when the survivors leave too little room below the
    /// limit. `failSoftUnclamp` then raises the limit, and even after that the result may be null.
    ///
    /// The bytes are not cleared. The caller must make them one object, or several that fill them exactly, before
    /// anything that may collect. The address must be taken as good only until the next minor collection.
    ///
    /// In region mode no object that is put in the bytes may be larger than `regionLargeCap`, though several objects
    /// together may be. That is not checked here, and a minor collection aborts when it copies a larger object that
    /// is not a builder.
    ///
    /// It is inline so that the runtime's allocations need no call. Only the slow path is timed, so this one reads no
    /// clock.
    void* allocate(size_t size) {
        size = (size + 7) & ~static_cast<size_t>(7);
        if (__builtin_expect(bump_.ptr + size <= bump_.end, 1)) {
            void* result = bump_.ptr;
            bump_.ptr += size;
            GC_STATS_MINOR_RECORD_ALLOC(stats, size);
            return result;
        }
        return allocateSlow(size);
    }

    /// Returns the roots that a collection of this heap starts from, apart from those that stack maps describe. The
    /// reference is good for the life of the nursery.
    RootSet& getRootSet() { return root_set; }

#if ENABLE_GC_STATS
    /// Returns the statistics of this nursery. The reference is good for its life, and later work changes what it
    /// shows.
    const GCStats& getStats() const { return stats; }
    /// Returns the statistics of this nursery, for update. The reference is good for the life of the nursery.
    GCStats& getStats() { return stats; }
#endif

#if ECO_HEAP_VALIDATE
    // Public in validate builds, because a free function in NurserySpace.cpp calls the first.

    /// Returns whether `ptr` lies between the start of the extent that the mutator allocates in (from-space, or eden in
    /// region mode) and the bump pointer.
    bool isInFromSpaceAllocatedRegion(void* ptr) const;
    /// Returns whether `ptr` lies in the part of to-space that the serial minor in progress has copied into. The answer
    /// means nothing between minors. Always false in region mode.
    bool isInToSpaceAllocatedRegion(void* ptr) const;
#endif

private:
    const HeapConfig* config_;  ///< Not owned, and must outlive the nursery. Null before `initialize`.
    Allocator* allocator_;  ///< Not owned, and must outlive the nursery. Null before `initialize`.

    /// The two extents of semi-space mode. In region mode it is unused and its capacity is 0.
    NurserySlicePair slice_;
    bool from_is_low_;  ///< Whether from-space is the low extent. Always true in region mode.

    /// The capacity that each extent may grow to: the smaller of the allocator's slice size and the configured maximum.
    size_t growth_ceiling_bytes_;

    /// The address ranges that `contains` tests. In semi-space mode they are the two extents. In region mode the low
    /// range is the heap's whole slot of the nursery region, gaps between extents included, and the high range is empty
    /// (both null).
    char* low_base_;
    char* low_end_;
    char* high_base_;
    char* high_end_;

    NurseryBump bump_;

    /// The promoted objects of the current minor collection. For the serial copier it is also the queue of those still
    /// to scan. The parallel copier fills it only in validate and census builds. It is kept between collections to
    /// reuse its capacity.
    std::vector<void*> promoted_buf_;

    /// Where the serial copier puts its next copy. After a parallel copy it is the end of the copies, and in region
    /// mode the end of those that are not builders. In semi-space mode `checkAndGrow` reads it, before the swap.
    char* copy_ptr_;
    /// The end of the survivor prefix. In region mode, where eden starts empty, the start of eden. Semi-space set-up
    /// does not write it, so it is null before the first minor collection and stale after a `reset`.
    char* survivor_end_ = nullptr;
    /// The filler bytes in the survivor prefix. 0 after a serial minor and in region mode.
    size_t filler_bytes_ = 0;
    /// The filler bytes among the copies in to-space, for the minor in progress. 0 in region mode.
    size_t filler_bytes_to_ = 0;
    /// The end of to-space, for the minor in progress.
    char* copy_end_;
    /// The start of the first copy in to-space that the serial copier has not scanned.
    char* scan_ptr_;

    /// The fraction of the capacity that survivors may fill before the nursery grows. From the config.
    float growth_threshold_;

    /// The fraction of the capacity, in object bytes, at which a minor collection becomes due. From the config; see
    /// `threshold_total_bytes_`.
    float gc_threshold_;

    /// Values from the config and the allocator, copied here by `refreshCapacityCaches` so that the work done for each
    /// object does not reach through `config_` and `allocator_`.
    Elm::u32 promotion_age_ = 1;
    bool use_hybrid_dfs_ = true;
    char* heap_base_ = nullptr;
    size_t heap_reserved_ = 0;

    /// The capacity of one extent in bytes, the same for all of them.
    size_t from_capacity_bytes_;
    uint64_t minor_seq_ = 0;  ///< See `minorSeq`.
public:
    /// Returns the capacity in bytes of the extent the mutator allocates in: from-space, or eden in region mode. A
    /// minor collection may raise it.
    size_t capacityBytes() const { return from_capacity_bytes_; }
    /// Returns how many minor collections this nursery has started, in either mode. An address of a nursery object
    /// taken when the number was lower may be stale.
    uint64_t minorSeq() const { return minor_seq_; }
    /// Returns the number of object bytes in the nursery at which a minor collection normally becomes due. Survivors of
    /// the last one count. The limit in force can differ, as `computeAllocEnd`, `requestMinor` and `failSoftUnclamp`
    /// set it.
    size_t minorThresholdBytes() const { return threshold_total_bytes_; }
    /// Makes a minor collection due now, by lowering the limit to the bump pointer, and returns true. If nothing more
    /// fitted below the limit already, changes nothing and returns false.
    ///
    /// It does not collect. Until the limit is raised, an allocation from the nursery, inline or not, finds no room,
    /// and it is for the caller to collect. Any room found earlier with `ThreadLocalHeap::ensureNursery` is gone, so
    /// it must not be called while code still relies on such room. It works in both modes.
    bool requestMinor() {
        if (bump_.end <= bump_.ptr) return false;
        bump_.end = bump_.ptr;
        return true;
    }
    /// Calls `f(void*)` on each object of the survivor prefix in address order, skipping fillers, and returns how many
    /// there were. If `bytes_out` is not null, it receives their total size in bytes.
    ///
    /// Semi-space mode only. For either mode use `forEachYoung`. It must be called after a minor collection and before
    /// the next allocation, because it takes the bump pointer as the end of the prefix; this is asserted, as is that
    /// the walk ends there and that the fillers add up to the recorded figure. `f` must not allocate, collect, or
    /// change the size of an object.
    // TLA-REGION(NSH.forEachSurvivor) begin
    template <typename F> size_t forEachSurvivor(F&& f, size_t* bytes_out = nullptr) {
        assert(bump_.ptr == survivor_end_ &&
               "IM7: nursery allocated since the last minor; the survivor prefix is not exact");
        char* p = fromBase();
        char* const end = bump_.ptr;
        size_t n = 0;
        size_t fillers = 0;
        while (p < end) {
            const size_t sz = getObjectSize(p);
#if ECO_HEAP_VALIDATE
            if (getHeader(p)->tag > Tag_Forward || sz == 0 || p + sz > end) {
                std::fprintf(stderr, "[heap-validate] IM7: bad survivor at %p (tag %u, size %zu)\n",
                             static_cast<void*>(p), (unsigned)getHeader(p)->tag, sz);
                std::fflush(stderr);
                std::abort();
            }
#endif
            if (getHeader(p)->tag == Tag_Free) {
                fillers += sz;
            } else {
                f(static_cast<void*>(p));
                ++n;
            }
            p += sz;
        }
        assert(p == end && "IM7: survivor walk overran bump_.ptr");
        assert(fillers == filler_bytes_ && "HEAP_068: survivor-prefix fillers != filler_bytes_");
        if (bytes_out) *bytes_out = static_cast<size_t>(end - fromBase()) - fillers;
        return n;
    }
    // TLA-REGION(NSH.forEachSurvivor) end
    /// Returns whether `forEachYoung` is allowed now, and in semi-space mode `forEachSurvivor` too. In region mode
    /// that is whether eden is empty. In semi-space mode it is whether nothing has been allocated since the last
    /// minor collection, and it is false before the first one. After a `reset` to semi-space mode the answer means
    /// nothing until the next minor collection.
    bool survivorPrefixExact() const {
        if (rg_) return bump_.ptr == rg_->eden_base;
        return bump_.ptr == survivor_end_;
    }

    // Region mode, and the walk of young objects for either mode.

    /// Returns whether the nursery is in region mode. False before `initialize`.
    bool regionMode() const { return rg_ != nullptr; }
    /// Returns the state of the region nursery, or null in semi-space mode. The pointer is good until the nursery is
    /// reset or destroyed.
    RegionState* regionState() { return rg_.get(); }
    /// Returns the state of the region nursery, or null in semi-space mode. The pointer is good until the nursery is
    /// reset or destroyed.
    const RegionState* regionState() const { return rg_.get(); }
    /// Calls `f(void*)` on each young object in the nursery's own memory, skipping fillers, and returns how many there
    /// were. If `bytes_out` is not null, it receives their total size in bytes. Works in both modes. Young large
    /// objects are not visited.
    ///
    /// In semi-space mode this is `forEachSurvivor`. In region mode it visits the survivors in the Young and Tenuring
    /// extents, and the builders in the Young extent of age 1. Some of those objects may be dead. It must be called
    /// after a minor collection and before the next allocation, while eden is empty, which is asserted. `f` must not
    /// allocate, collect, or change the size of an object.
    template <typename F> size_t forEachYoung(F&& f, size_t* bytes_out = nullptr);
    /// Waits for the tenure job that `tenureLaunch` started, or finishes it here, and then merges its results into the
    /// heap. Does nothing in semi-space mode or when there is no unmerged job.
    ///
    /// It must be called in a pause, before each region-mode minor collection and before a stop-the-world major
    /// collection. A minor collection aborts if the job of the extent it retires is not merged. On return no thread
    /// of the tenure collector is using the heap. Background marking threads of the old generation may still be
    /// running. With `why` 0 or 1, the references to promoted objects that the job recorded, in survivors and in
    /// large objects, have been updated. Those in roots, in builders and in objects allocated since the job was
    /// launched still hold the old address. The next minor collection updates them, and until then `majorRedirect`
    /// gives the copy.
    ///
    /// `oldgen` is the old generation of the same heap. `why` is 0 before a minor collection and 1 before a major one.
    /// With 2, work left over runs on this thread alone and the merge is made without `heal` (see `mergeJob`), so the
    /// heap must not be collected again. If the job is still running, `HeapConfig::tenure_help` decides whether to wait
    /// for it or to stop it and finish it here. If `rec` is not null, the merge's measurements are written to it.
    void tenureJoin(OldGenSpace& oldgen, int why, MinorGCRecord* rec = nullptr);
    /// Starts the tenure job for the extent that the last minor collection handed over. Does nothing in semi-space
    /// mode, when no extent was handed over, or when the job of that minor is already merged. Outside semi-space mode
    /// it aborts if there is an unmerged job, whether or not an extent was handed over.
    ///
    /// With `HeapConfig::tenure_mode` 2 the job is started on the heap's collector threads and may go on after this
    /// returns, until `tenureJoin` or `tenureTeardown`. If a fork refuses the start or stops the job, those functions
    /// do the work that is left. With mode 1, and also with mode 2 when the old generation cannot reserve all the
    /// space that the job may need, the job is finished before this returns. It is not merged in either case.
    ///
    /// It must be the last collection work of the pause, since from here on the job may be reading the extent and
    /// writing to `oldgen`, the old generation of the same heap. `oldgen` is kept until the job is merged.
    void tenureLaunch(OldGenSpace& oldgen);
    /// Stops the tenure collector, finishes and merges any job left on this thread, and destroys the collector. Does
    /// nothing in semi-space mode.
    ///
    /// It is for a heap that will not be collected again: references to the objects that the job promoted are not
    /// updated. It must run while `oldgen`, the old generation of the same heap, still exists. It joins the collector's
    /// threads, so the caller must hold no lock that a fork handler takes. Calling it again does nothing.
    void tenureTeardown(OldGenSpace& oldgen);
    /// Returns the object that a stop-the-world mark must follow in place of the nursery object `obj`: its copy in the
    /// old generation if a merged tenure job has promoted it, and otherwise `obj`. Aborts if `obj` is among the
    /// survivors of an extent whose job is merged and has no copy. Region mode only. The answer holds until the next
    /// minor collection.
    void* majorRedirect(void* obj) const;
    /// Turns the dead survivors in every Young extent into fillers, so that no later walk of the extents follows their
    /// references into memory that a major collection freed. An object is dead if the stop-the-world mark that has just
    /// finished in `og` did not reach it.
    ///
    /// It must be called after that mark, in the same pause. Builder areas and the Tenuring extent are left alone.
    /// Region mode only. Aborts inside a minor collection and while a tenure job is unmerged.
    void zapDeadAfterMajor(OldGenSpace& og);
    /// Returns the size in bytes of the largest object that may be allocated in the nursery. In region mode it is the
    /// largest size class of the old generation, so that every survivor has a size class for a tenure job to copy it
    /// into. In a nursery that has only been in semi-space mode, and before `initialize`, it is `SIZE_MAX`. The
    /// caller of `allocate` must keep each object to it.
    size_t regionLargeCap() const { return region_large_cap_; }

    // ========== Region nursery ==========

    // Test controls for the region nursery. Each is off at 0 or false. Set them only between collections.

    /// When n is not 0, a tenure job skips every n-th object that it should start from, so that a check must fire.
    uint64_t test_tenure_skip_start_every_ = 0;
    /// The merge leaves one reference to a promoted object as it was, so that a check must fire.
    bool test_heal_skip_one_ = false;
    /// The merge does not turn the dead objects of ageing extents into fillers, nor clear the slots of dead ageing
    /// young large objects.
    bool test_skip_zap_ = false;
    /// The region minor does not stamp the large bodies held by the hand-over and ageing extents, so that they are
    /// swept.
    bool test_no_body_remark_ = false;
    /// When not 0, each tenure job on the exact engine (`runJobExact`) stops once after this many items, and has to be
    /// finished by whatever finishes a stopped job.
    uint64_t test_tenure_force_stop_after_ = 0;
    /// How many microseconds a tenure job on the exact engine sleeps after each item.
    uint64_t test_tenure_sleep_us_ = 0;
    /// Whether to record in `test_layout_` where the exact engine put each copy.
    bool test_record_layout_ = false;
    /// The recorded addresses of the merged jobs in order. A marker word that holds the number of the minor collection
    /// comes before those of each job.
    std::vector<uintptr_t> test_layout_;
private:
    /// The addresses recorded for the current job. The merge moves them into `test_layout_`.
    std::vector<uintptr_t> J_layout_;
    /// The state of the region nursery. Null in semi-space mode.
    std::unique_ptr<RegionState> rg_;
    size_t region_large_cap_ = SIZE_MAX;  ///< See `regionLargeCap`.
    /// Acquires the nursery's extents and sets up region mode with eden empty. Aborts if the memory cannot be committed
    /// or the configured geometry is not valid.
    void initRegions();
    /// Gives the extents back to the allocator and drops the region state. Does nothing in semi-space mode. No tenure
    /// job may be running.
    void releaseRegions();
    /// Runs the minor collection of region mode, for `minorGC`, with the same arguments.
    void minorGCRegion(OldGenSpace& oldgen, const StackMapRoots& stackmap_roots,
                       MinorGCRecord* rec);
    friend struct RegionEnvAccess;
private:

    // ========== Collection state ==========

    /// The number of object bytes at which a minor collection becomes due: the capacity times `gc_threshold_`, but no
    /// more than the capacity less `HeapConfig::nurseryReserveBytes`, so that a minor normally leaves room, though
    /// perhaps only past the limit (`failSoftUnclamp`), for the largest object below the large-object threshold.
    size_t threshold_total_bytes_;

    RootSet root_set;

#if ENABLE_GC_STATS
    GCStats stats;
#endif

    /// The heap this nursery belongs to, or null if it was initialized from an `Allocator`. Not owned, and must outlive
    /// the nursery.
    ThreadLocalHeap* thread_heap_;

    /// Whether a minor collection is in progress. Set and cleared together with the old generation's own flag
    /// (`OldGenSpace::setInMinorGC`), and still set during the sweep of large bodies that ends a minor.
    bool minor_gc_running_ = false;

#if ECO_HEAP_VALIDATE
    /// Whether a minor collection is copying, which tells the stale-pointer check whether an address in to-space is
    /// legal. Set for a shorter time than `minor_gc_running_`.
    bool in_minor_gc_ = false;
    /// Whether the serial copier is scanning a promoted object, whose children must be old enough to promote too.
    bool in_phase3_   = false;
#endif

#if P1_CENSUS_COMPILED
    // The survivor-write census, detector N of `P1Census.hpp`. The end of a minor collection records hashes of the
    // survivors. In semi-space mode the start of the next one hashes them again. In region mode only `tenureJoin`
    // does that, when it has a job to merge and `why` is not 2. Records that no check reaches are dropped. A
    // difference is a write into an object that had already survived. Census mode 1 counts these and mode 2 aborts.

    /// One object of the survivor prefix as the census recorded it.
    struct CensusEntry {
        uint32_t offset_q;  ///< Its offset from `census_base_`, in 8-byte words.
        uint32_t size;  ///< In bytes.
        uint64_t hash;
        uint32_t copy_off;  ///< Index of its copy in `census_copy_`, or `UINT32_MAX` if it has none.
        uint8_t  builder;  ///< Its builder bit when recorded. A builder may be written, so it is not compared.
    };
    /// The recorded survivors of semi-space mode. Region mode keeps its own in `RegionState::census`.
    std::vector<CensusEntry> census_;
    std::vector<uint64_t>    census_copy_;  ///< Copies of the recorded non-builders of at most 128 bytes.
    char* census_base_ = nullptr;  ///< The start of from-space when `census_` was recorded.
    int   census_forced_ = -1;  ///< -1 follows the census mode; a test sets 0 to force it off, 1 on.
    uint64_t census_minor_seq_ = 0;  ///< Minor collections counted for `p1::onMinorStart`.
    /// A young large object as the census recorded it, by address, since these do not move.
    struct CensusYlosEntry {
        void*    obj;
        uint32_t size;
        uint64_t hash;
    };
    /// The recorded young large objects of semi-space mode. They are dropped unchecked if a major collection has run
    /// since.
    std::vector<CensusYlosEntry> census_ylos_;
    uint64_t census_ylos_epoch_ = 0;  ///< `OldGenSpace::majorEpoch` when they were recorded.
    /// Returns whether the census runs: as a test has forced it, and otherwise whether the census mode is not 0.
    bool  censusEnabled() const;
    /// Records the survivors of the semi-space minor that is ending.
    void  censusRecord(OldGenSpace& oldgen);
    /// Hashes the recorded survivors again and counts any that changed; in mode 2 it aborts at the first instead,
    /// unless a test has forced the census. Drops the records.
    void  censusCheck(OldGenSpace& oldgen);
#endif

    /// The colour of the last minor collection to start, which flips at each start. A minor stamps with it each large
    /// body whose header it reaches and does not promote, and each young large object it reaches, and in region mode
    /// also those that belong to an extent of survivors not yet tenured. `OldGenSpace::sweepNurseryLargeBodies` then
    /// frees those that are still young and have the other colour. What is allocated between minors is given the
    /// current colour, so the next minor finds it unstamped.
    bool minor_color_ = false;

    /// The young large objects that this minor reached and that stay young. In region mode, only those that joined
    /// the extent being filled. For the serial copier it is also the queue of those still to scan.
    std::vector<void*> young_large_scan_;

    // ========== Internal methods ==========

    /// Gives this nursery memory from `allocator`, as `config` sets out, with no owning heap. Both are kept and must
    /// outlive the nursery. The nursery must not hold memory already.
    void initialize(Allocator* allocator, const HeapConfig* config);

    /// Gives this nursery memory from the `Allocator` of `heap`, as `config` sets out. `heap` and `config` are kept and
    /// must outlive the nursery. The nursery must not hold memory already.
    void initialize(ThreadLocalHeap* heap, const HeapConfig* config);

    /// Acquires memory for the configured mode and initial capacity and sets up allocation in it. `allocator_` and
    /// `config_` must be set. `nursery_regions` 1 selects region mode, and any other value semi-space mode. Taking a
    /// slot when none is free aborts, as `Allocator` describes.
    void initializeFromConfig();

    /// Runs a minor collection, in either mode, on the mutator's thread. Afterwards a nursery address that was not in a
    /// root or in a live object must be taken as stale.
    ///
    /// Each object in from-space, or in region mode in eden or the builder area of the last fill, that can be reached
    /// from the roots, which are `root_set` and `stackmap_roots`, is copied, and the references to it are updated. In
    /// semi-space mode an object that has reached the promotion age, and is neither pinned nor a builder, is copied
    /// into `oldgen`, the old generation of the same heap. In region mode nothing is promoted, and the extents move
    /// on as `NurseryRegions.hpp` describes. In both modes the nursery may then grow, and
    /// `OldGenSpace::sweepNurseryLargeBodies` frees the large bodies and young large objects found dead, or puts that
    /// off, as it describes.
    ///
    /// This is only the copying step. `ThreadLocalHeap::minorGC` is the function to call for a collection: it gathers
    /// `stackmap_roots` first, and in region mode calls `tenureJoin` before this and `tenureLaunch` after it. If `rec`
    /// is not null and phase timers are compiled in, the measurements are written to it.
    void minorGC(OldGenSpace &oldgen, const StackMapRoots& stackmap_roots,
                 MinorGCRecord* rec = nullptr);

    /// Fills the part of to-space after the copies, if the environment asks for it: with zeroes if
    /// `ECO_NURSERY_BULK_CLEAR` starts with 1; or, in validate builds, with the byte 0xD8 if `ECO_NURSERY_POISON` does,
    /// which takes precedence, so that a collection catches a pointer field that was never written. Otherwise does
    /// nothing. Semi-space mode only, between the copying and the swap.
    void clearToSpaceFreeRegion();

#if ECO_HEAP_VALIDATE
    /// Overwrites the allocated part of from-space with the byte 0xDD, after a semi-space minor has emptied it, so that
    /// a reference the minor failed to update leads to data that the checks reject.
    void poisonOldFromSpaceUsedRegion();

    /// Walks the allocated part of from-space, and aborts with a report at an object whose tag, size or string hash is
    /// not valid, or a `Tag_Custom` with no fields, which should be an embedded constant. Semi-space mode only, before
    /// anything is copied.
    void preEvacuationFromSpaceWalk();

    /// Checks that the nursery address `ptr` is in a part of the nursery that holds objects, and otherwise prints a
    /// report and stops the program. In semi-space mode those parts are the allocated part of from-space and, while a
    /// minor is copying, the copies in to-space. In region mode the check is `regionAssertValidPointer`. `ptr` must be
    /// in the nursery (asserted).
    void debugAssertValidNurseryPointer(void* ptr) const;
    /// Aborts with a report if `ptr` is in the nursery but not in the allocated part of eden or the filled part of an
    /// extent in use. Region mode only.
    void regionAssertValidPointer(void* ptr) const;
#endif

    /// Returns the start of from-space. In region mode it is the start of the nursery slot. A semi-space minor
    /// collection changes it.
    inline char* fromBase() const { return from_is_low_ ? low_base_ : high_base_; }
    /// Returns the start of to-space, or null in region mode. A semi-space minor collection changes it.
    inline char* toBase()   const { return from_is_low_ ? high_base_ : low_base_; }

    /// Returns whether `ptr` is an address in this nursery's memory, whether or not an object is there. In region mode
    /// that is the whole slot, including the gaps between extents. False for young large objects and for large bodies,
    /// which lie in the old generation. `ptr` may be any address.
    inline bool contains(void *ptr) const {
        char* p = static_cast<char*>(ptr);
        return (p >= low_base_ && p < low_end_) ||
               (p >= high_base_ && p < high_end_);
    }

    /// Returns whether `ptr` is in the from-space extent. In region mode this is the same as `contains`.
    inline bool isInFromSpace(void* ptr) const {
        char* p = static_cast<char*>(ptr);
        if (from_is_low_) {
            return p >= low_base_ && p < low_end_;
        } else {
            return p >= high_base_ && p < high_end_;
        }
    }

    /// Returns whether `ptr` is in the to-space extent. Always false in region mode.
    inline bool isInToSpace(void* ptr) const {
        char* p = static_cast<char*>(ptr);
        if (from_is_low_) {
            return p >= high_base_ && p < high_end_;
        } else {
            return p >= low_base_ && p < low_end_;
        }
    }

    /// Sets the ends of both semi-space extents from their starts and the capacity. Must be called after every change
    /// of capacity, or a minor would not copy the objects in the part that was added.
    void updateBounds();

    /// Returns the bytes from the start of from-space to the bump pointer: the survivors of the last minor collection,
    /// fillers included, and what has been allocated since. In region mode, the object bytes of the last fill, builders
    /// included, and what eden holds.
    size_t bytesAllocated() const;
public:
    /// Returns the object bytes that count towards the next minor collection: what survived the last one, and what has
    /// been allocated since. In region mode only the survivors that the last minor copied count, not those in older
    /// extents. This is the figure to compare with `minorThresholdBytes`.
    size_t objectBytesAllocated() const { return bytesAllocated() - filler_bytes_; }
    /// Returns the filler bytes in the survivor prefix. 0 in region mode.
    size_t fillerBytes() const { return filler_bytes_; }
private:

    /// Copies the config and allocator values that are cached in members, and recomputes the capacity and
    /// `threshold_total_bytes_`. Must be called after the capacity changes.
    void refreshCapacityCaches();

    /// Returns the limit for `bump_.end`, for a nursery in which nothing has been allocated since the last minor.
    ///
    /// The limit is where the object bytes reach `threshold_total_bytes_`. If the survivors alone are at or past that
    /// point, a limit there would leave no room to allocate, so the limit is as far as the extent may be filled: to
    /// its end, or in region mode to its capacity less the bytes of the last fill. In semi-space mode the limit stops
    /// at the end of the extent when the fillers would push it past.
    char* computeAllocEnd();

    /// Empties the nursery, gives back its memory and sets it up again at its initial capacity, under `new_config` if
    /// that is not null. Every object in it is gone, and its address with it. The mode may change.
    ///
    /// The roots are cleared, and `stats` is not. In region mode a tenure job is finished first, into `oldgen`.
    /// `new_config` is kept and must outlive the nursery.
    void reset(OldGenSpace &oldgen, const HeapConfig* new_config = nullptr);

    /// Returns null, for `allocate` when `size` bytes do not fit. In statistics builds it counts the time it took.
    void* allocateSlow(size_t size);

    /// Returns whether `n` bytes fit below the limit now. It allocates nothing and does not collect, despite its name.
    /// The room lasts until it is allocated, a collection runs, or `requestMinor` is called.
    bool ensureHeadroom(size_t n);

    /// Raises the limit to as far as the extent may be filled, past the point at which a minor collection is due. In
    /// region mode that is its capacity less the bytes of the last fill.
    ///
    /// It is for use when a minor collection has just run and the limit still leaves too little room for one request.
    /// The new limit lasts until the next minor collection or `requestMinor`.
    void failSoftUnclamp();

    /// Returns `size` bytes of to-space for the serial copier's next copy. To-space is as large as from-space, so it
    /// cannot run out; if it did, an assertion fails, or null is returned when assertions are off.
    void* copyToSpace(size_t size);

    /// Returns whether the serial copier has copies in to-space left to scan.
    bool scanHasMore() const;

    /// Grows the extents if the survivors of the minor that has just copied fill more than `growth_threshold_` of one.
    /// The step is about half the capacity, up to the growth ceiling. If the allocator refuses, nothing changes. In
    /// region mode this is `regionCheckAndGrow`; in semi-space mode it must be called before the swap.
    void checkAndGrow();

    // ========== Evacuation ==========

    // The serial copier of semi-space mode. Each function updates its slot in place, and appends what it promotes to
    // `promoted_objects`, which may be null; the caller must then see to the scan of promoted objects itself.

    /// Makes `ptr` refer to its target's new address if the target is in from-space, copying or promoting the target
    /// first unless that has been done. If the target is a young large object, reaches it (`reachYoungLarge`) and
    /// leaves `ptr` alone, as it does for null, an embedded constant, and a target anywhere else. The constructor tag
    /// that a word may carry is kept.
    void evacuate(HPointer &ptr, OldGenSpace &oldgen, std::vector<void*> *promoted_objects);
    /// Does what `evacuate` does for `ptr`, a word that holds a raw heap address, as the globals of compiled code do.
    /// Leaves embedded constants, null and addresses outside the heap as they are.
    void evacuateJitPtr(uint64_t &ptr, OldGenSpace &oldgen, std::vector<void*> *promoted_objects);
    /// Does what `evacuate` does for `encoded`, a word that holds the bits of an `HPointer`, as root scanners report.
    void evacuateValueSlot(uint64_t &encoded, OldGenSpace &oldgen, std::vector<void*> *promoted_objects);
    /// Evacuates `val` if `is_boxed`. Otherwise it holds an Int, Float or Char, and this does nothing.
    inline void evacuateUnboxable(Unboxable &val, bool is_boxed, OldGenSpace &oldgen,
                                  std::vector<void*> *promoted_objects) {
        if (is_boxed) evacuate(val.p, oldgen, promoted_objects);
    }

    /// Returns `size` bytes of the old generation for the serial copier's next promotion, or null if there is no room.
    /// In statistics builds it can go through a promotion worker instead (`test_serial_promo_via_ctx_`).
    inline void* promoteAllocate(OldGenSpace& oldgen, size_t size) {
#if ENABLE_GC_STATS
        if (__builtin_expect(promo_w0_ != nullptr, 0))
            return oldgen.allocatePromotion(*promo_w0_, size, /*per_alloc_sweep=*/true);
#endif
        return oldgen.allocate(size);
    }
#if ENABLE_GC_STATS
    /// The promotion worker that the serial copier allocates through, or null to use `OldGenSpace::allocate`. Not
    /// owned. Set only during a serial minor.
    OldGenSpace::PromoWorker* promo_w0_ = nullptr;
#endif
public:
    // Test controls for the semi-space minor. Each is off at 0 or false. Set them only between collections.

    /// The serial copier promotes through a promotion context with one worker, which must place each object where
    /// `OldGenSpace::allocate` would. It works only in statistics builds with a bitmap old generation.
    bool test_serial_promo_via_ctx_ = false;
    /// Each minor uses the parallel copier, even with one thread and little allocated, unless its waste might overflow
    /// to-space. It works only with a bitmap old generation.
    bool test_force_parallel_engine_ = false;
    /// When n is not 0, a parallel worker copies every n-th survivor a second time, so that a check must fire.
    uint64_t test_minor_double_copy_every_ = 0;
    /// The parallel copier leaves one unused LAB tail without a filler, so that a check must fire.
    bool test_minor_skip_filler_ = false;
private:

    // The parallel minor of semi-space mode (NurseryParallel.cpp).

    /// What one thread of a parallel copying run works with: its *grey* objects, which are copied but not yet scanned,
    /// its LAB, and its counts. Parallel and region minors use it, and so do the parallel engines of a tenure job,
    /// where a count can mean something else.
    ///
    /// A slot is used by one thread at a time, except that other threads steal from `deque`.
    struct MinorWorker {
        unsigned index = 0;  ///< The slot's index, also that of its promotion worker.
        /// The private grey entries are `stack[head, size)`. The owner takes the newest first, from the back, or with
        /// `fifo_order_` the oldest first, from `head`.
        std::vector<uint64_t> stack;
        size_t head = 0;
        std::atomic<uint64_t> priv{0};  ///< The number of private entries. Written, never read.
        uint64_t pops = 0;  ///< Private entries taken; paces `publishHalfP`.
        markwork::WorkStealingDeque deque{10};  ///< The grey entries that other threads may steal.
        markwork::MarkerCounters ctr;
        minorwork::Lab lab;
        minorwork::LabCounters lc;
        GCStats::MinorCopyCounts copies;
        uint64_t n_surv = 0, b_surv = 0, n_prom = 0, n_ylos_prom = 0;  ///< Objects and bytes copied or promoted.
        uint64_t claim_races = 0, busy_waits = 0, spine_splits = 0, chunks = 0;
        uint64_t ylos_reach_calls = 0, ylos_scans = 0;
        uint64_t busy_ns = 0;
        uint64_t claims_won = 0;  ///< Counts for `test_minor_double_copy_every_`.
        /// The large bodies whose headers this worker copied as survivors, and those whose headers it promoted. They
        /// are reported to the old generation after the workers have stopped.
        std::vector<HPointer> lb_seen, lb_promoted;
        /// Young large objects this worker reached that stay young; in region mode, only those that join the extent
        /// being filled.
        std::vector<void*> ylos_young;
#if ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED
        /// The objects this worker promoted, for the checks and the census.
        std::vector<void*> promoted_log;
#endif
        /// Clears the grey entries on the stack, the LAB, the lists and the counts, for a new run. Leaves `index`,
        /// `deque` and `ctr`.
        void resetRun();
    };
    /// The environments of the copying runs: a parallel minor, a region minor, a tenure job on the exact engine and a
    /// tenure job on several threads. Each is defined beside the code that uses it.
    struct MinorEnv;
    friend struct MinorEnv;
    struct RegionEnv;
    friend struct RegionEnv;
    struct TenureHeapEnv;
    friend struct TenureHeapEnv;
    struct TenureParEnv;
    friend struct TenureParEnv;

    // The region minor (NurseryRegion.cpp) and the tenure job (NurseryTenure.cpp).

    /// What kind of thing holds a reference that the region minor follows. A grey entry carries its value in 3 bits.
    ///
    /// In order: a copy of a survivor; a young large object that stays young; a builder; a young large object that
    /// belongs to the extent being handed over; and a root. For the first two a reference into the hand-over extent is
    /// recorded as a slot for the merge to update. For the others only the target is recorded.
    enum : uint32_t { kColSurv = 0, kColYoungYlos = 1, kColBuilder = 2, kColHandYlos = 3, kColRoot = 4 };
    /// Handles the reference `slot`, held by something of kind `col`, for the region minor.
    ///
    /// A target in eden, or in the builder area of the previous fill, is copied into the fill unless it has been
    /// already, and `slot` is updated. A target in the retiring extent has a copy in the old generation, and `slot` is
    /// updated to that. A target in the hand-over extent or an ageing extent stays where it is and is recorded for the
    /// tenure job. A young large object is reached. For null, a constant and any other live target it does nothing.
    /// Aborts at an address in an unused extent.
    void evacuateR(MinorWorker& w, region::RegionWorker& rw, HPointer& slot, uint32_t col);
    /// Copies `obj`, which `w` has claimed, into the fill, or into the fill's builder area if it is a builder,
    /// publishes the copy's address in the header of `obj`, and returns the copy. `hw` is the header word from before
    /// the claim. Aborts if `obj` has a nonzero age, or if the fill or its builder area runs out. For an object that
    /// is not a builder, it also aborts if the object has no size class in the old generation or is too small for the
    /// shadow's granule.
    void* copyClaimedR(MinorWorker& w, region::RegionWorker& rw, void* obj, uint64_t hw);
    /// Scans the grey entry `e` for `w`: calls `evacuateR` on the child slots of its object, or of one chunk of a large
    /// array.
    void scanEntryR(MinorWorker& w, uint64_t e);
    /// Copies the list cells that follow `prev` one after another, up to `MINOR_SPINE_RUN` of them, and then evacuates
    /// their heads. A longer run is continued when its last copy is scanned. `col` is the kind of `prev`.
    void spineRunR(MinorWorker& w, region::RegionWorker& rw, Cons* prev, uint32_t col);
    /// Reaches `obj` if it is a young large object; otherwise does nothing. The address of `obj` does not change.
    ///
    /// One that belongs to an ageing extent is recorded for the tenure job. Any other is queued for scanning, in place,
    /// the first time that this minor reaches it. If it is neither a builder nor a member of the hand-over extent, it
    /// is also given age 1 and joins the extent now being filled. Locks `ylos_mu_`.
    void reachYoungLargeR(MinorWorker& w, region::RegionWorker& rw, void* obj);
    /// Returns the old-generation copy of `t`, a survivor in the retiring extent, and counts it in `rw` if `rw` is not
    /// null. Aborts if `t` is not among that extent's survivors or has no copy.
    void* resolveRetire(void* t, region::RegionWorker* rw);
    /// Runs member `member` of the gang that drains a region minor. `ctx` is a `RegionRunArgs`, and must outlive the
    /// run.
    static void regionWorkerEntry(void* ctx, unsigned member);
    /// Makes the results of the finished tenure job part of the heap, and marks the job merged.
    ///
    /// It returns the job's grant and hands the large bodies it promoted to the old generation. If `heal`, it also
    /// promotes the young large objects of the job's extent that were reached, updates the references recorded for the
    /// job to the copies, turns the dead objects of the ageing extents into fillers, and sets the references in dead
    /// young large objects of those extents to Empty. Without `heal` the heap must not be collected again. If `rec` is
    /// not null, the job's measurements are written to it.
    void mergeJob(OldGenSpace& oldgen, bool heal, MinorGCRecord* rec);
    /// Runs the tenure job on this thread, allocating from its grant, until it is done or stopped. `stop`, if not null,
    /// is a flag that another thread may set to stop it. A stopped job can be run again to go on. Aborts if the job has
    /// no grant.
    void runJobExact(OldGenSpace& oldgen, const std::atomic<bool>* stop);
    /// Runs what is left of the tenure job's mark and sweep of the ageing extents, if anything: on this thread when `n`
    /// is 1, and otherwise on up to `n` members of the old generation's gang. Must be called in a pause, with no
    /// collector on the job.
    void finishJobMarkPhases(OldGenSpace& oldgen, unsigned n = 1);
    /// The environment of the parallel ageing mark, defined in NurseryTenure.cpp.
    struct AgeParEnv;
    friend struct AgeParEnv;
    /// Runs member `member` of the gang that does the ageing mark. `ctx` holds the arguments of the run and must
    /// outlive it.
    static void ageParEntry(void* ctx, unsigned member);
    /// Finishes the tenure job on up to `n` members of the old generation's gang, in a pause. It returns the job's
    /// unused grant first and allocates through a promotion context instead.
    void runJobParallel(OldGenSpace& oldgen, unsigned n);
    /// Runs the tenure job on a collector thread, with `runJobExact`, until it is done or stopped. `ctx` is the
    /// nursery. Only member 0 works; for any other `member` it returns at once.
    static void tenureEntry(void* ctx, unsigned member);
    /// Runs member `member` of the gang that finishes a tenure job in a pause. `ctx` holds the arguments and must
    /// outlive the run.
    static void tenureParEntry(void* ctx, unsigned member);
    /// Runs member `member` of the tenure collector on a job that the members share. `ctx` is the nursery.
    static void tenureConcEntry(void* ctx, unsigned member);
    /// Creates the slots `ws[0, n)` that do not exist yet and resets them all for a run.
    void tenureParSetup(std::unique_ptr<MinorWorker>* ws, unsigned n);
    /// Prepares slots `[B, V)` of `tenure_workers_` for threads beyond the `B` collector members of a stopped run, adds
    /// the marker counts of that run to the statistics, and resets the marker counts of all `V` slots.
    void tenureParSetupExtra(unsigned B, unsigned V);
    /// Deals the tenuring work that the job has left, but not its ageing mark, round-robin into the deques of
    /// `ws[0, n)`. No thread may be using the slots, and the start of the run must make the deques visible to its
    /// threads.
    void tenureParDistribute(std::unique_ptr<MinorWorker>* ws, unsigned n);
    /// Adds the results of `ws[0, n)` to the job, in slot order, and resets the slots. The run must have ended. Aborts
    /// if a slot still holds work.
    void tenureParCollect(std::unique_ptr<MinorWorker>* ws, unsigned n);
    /// Starts the tenure job on the `B` members of the tenure collector, each with its own slot, and returns while it
    /// runs. If a fork in progress refuses the launch, no member runs, and `tenureJoin` or `tenureTeardown` does the
    /// work.
    void tenureConcLaunch(OldGenSpace& oldgen, unsigned B);
    /// Finishes a job that `tenureConcLaunch` started, after its members have stopped. Work that is left is done on
    /// this thread if `on_this_thread`, and otherwise on up to `help_n` members of the old generation's gang. Then
    /// collects the results and adds the members' use of the grant to it.
    void tenureConcFinish(OldGenSpace& oldgen, unsigned help_n, bool on_this_thread);
    /// The state of a tenure job that several collector members share: their slots, their places in the grant, the
    /// control of the run (null when there is none), and the number of slots in use.
    std::unique_ptr<MinorWorker> tenure_workers_[OldGenSpace::kMaxMinorWorkers];
    std::vector<OldGenSpace::TenureMemberCursor> tenure_mcs_;
    std::unique_ptr<markwork::SliceControl> tenure_ctl_;
    unsigned tenure_par_n_ = 0;
    /// Grows every extent, and the shadows of the survivor extents, if the object bytes that the last minor copied are
    /// more than `growth_threshold_` of the capacity. The step is as in `checkAndGrow`, and if the allocator refuses,
    /// nothing changes.
    void regionCheckAndGrow();
    /// Copies the statistics of the region nursery into `stats`. Does nothing in builds without statistics.
    void syncRegionStats();
    /// Aborts if, at the end of a region minor, a survivor refers to a part of the nursery that it must not, such as
    /// a freed extent. On every 64th call it also aborts if a marked object in a uniform old-generation block refers
    /// to the nursery's memory. Young large objects, and blocks granted to a tenure job, are left out. Validate
    /// builds only.
    void regionEndMinorValidate(OldGenSpace& oldgen);
#if P1_CENSUS_COMPILED
    /// Records the survivors of the region minor that is ending.
    void censusRecordRegion(OldGenSpace& oldgen);
    /// Hashes the recorded survivors again and counts any that changed; in mode 2 it aborts at the first instead,
    /// unless a test has forced the census. Drops the records. It must run before the merge of a tenure job, which
    /// updates references in survivors.
    void censusCheckRegion(OldGenSpace& oldgen);
#endif
    /// The slots of the parallel and region minor collections, of `runJobParallel` and of the parallel ageing mark.
    /// Created on first use and kept.
    std::unique_ptr<MinorWorker> minor_workers_[OldGenSpace::kMaxMinorWorkers];
    /// The space that a parallel or region minor copies into, and how it is shared out.
    minorwork::ToSpace tospace_;
    /// The old generation of the parallel or region minor in progress, and otherwise null. Not owned.
    OldGenSpace* par_oldgen_ = nullptr;
    /// The promotion context of the parallel minor in progress, and otherwise null. Not owned.
    OldGenSpace::PromoCtx* par_ctx_ = nullptr;
    /// The number of worker slots in use by a minor, or by a tenure job run in a pause. It can exceed the number of
    /// threads.
    unsigned par_n_ = 0;
    /// Held by a parallel or region minor's threads while they read or change what the old generation records about a
    /// young large object.
    std::mutex ylos_mu_;
    /// The number of objects that the last semi-space minor promoted, or the last merged tenure job. It sets how much
    /// the old generation sweeps before the next parallel or region minor copies.
    size_t last_minor_promoted_ = 0;
    bool prefetch_children_ = false;  ///< From the config, at each parallel or region minor.
    bool fifo_order_ = false;  ///< From the config, at each parallel minor. See `MinorWorker::stack`.

    /// Returns how many threads the next semi-space minor copies on with the parallel copier, or 0 for the serial
    /// copier.
    ///
    /// It is 0 when the old generation is set to one minor thread, when fewer than `minor_parallel_min_bytes` object
    /// bytes are allocated, and when the most that the LABs could waste might overflow to-space.
    /// `test_force_parallel_engine_` overrides the first two.
    unsigned chooseMinorWorkers(OldGenSpace& oldgen);
    /// Does the copying of a semi-space minor on `n` threads. This thread evacuates the roots first, and all of them
    /// then drain the grey objects together. The growth, the swap and the rest are left to `minorGC`, whose arguments
    /// it takes.
    void minorGCParallel(OldGenSpace& oldgen, const StackMapRoots& stackmap_roots,
                         MinorGCRecord* rec, unsigned n);
    /// Runs member `member` of the gang that drains a parallel minor. `ctx` is a `MinorRunArgs`, and must outlive the
    /// run.
    static void minorWorkerEntry(void* ctx, unsigned member);
    /// Does what `evacuate` does, for worker `w` of the parallel minor. Several workers may reach one target at once,
    /// and one of them copies it. `parent_old` says that what holds `slot` has been promoted, so that validate builds
    /// can abort at a target too young to follow it. A poisoned word aborts in validate builds whatever
    /// `ECO_POISON_NONFATAL` says.
    void evacuateP(MinorWorker& w, HPointer& slot, bool parent_old);
    /// Does what `evacuateP` does for `raw`, a root that holds a raw heap address.
    void evacuateRawP(MinorWorker& w, uint64_t& raw);
    /// Copies or promotes `obj`, which `w` has claimed, publishes the copy's address in the header of `obj`, and
    /// returns the copy. `hw` is the header word from before the claim, and `parent_old` is as for `evacuateP`. Aborts
    /// if the old generation has no room for a promotion.
    void* copyClaimed(MinorWorker& w, void* obj, uint64_t hw, bool parent_old);
    /// Waits until the thread that claimed `obj` has published its copy, and returns the forward word. Counts the wait
    /// in `w`.
    uint64_t waitPublishedP(MinorWorker& w, void* obj);
    /// Scans the grey entry `e` for `w`: calls `evacuateP` on the child slots of its object, or of one chunk of a large
    /// array.
    void scanEntryP(MinorWorker& w, uint64_t e);
    /// Does what `spineRunR` does, for the parallel minor.
    void spineRunP(MinorWorker& w, Cons* prev);
    /// Does what `reachYoungLarge` does, for worker `w` of the parallel minor, which gets `obj` as a grey entry if it
    /// was not reached before. `parent_old` is as for `evacuateP`. Locks `ylos_mu_`.
    void reachYoungLargeP(MinorWorker& w, void* obj, bool parent_old);
    /// Adds `e` to `w`'s private grey entries, and now and then shares some of them (`publishHalfP`).
    void pushGreyP(MinorWorker& w, uint64_t e);
    /// Moves half of `w`'s private entries to its deque, where others can steal them, if there are at least 64 and the
    /// deque looks empty. The half that the owner would take next stays private.
    void publishHalfP(MinorWorker& w);
    /// Moves all of `w`'s private entries to its deque.
    void publishAllP(MinorWorker& w);
    /// Makes the `bytes` bytes at `p` a filler. `bytes` must be a multiple of 8, at least 8, and fit in the 32-bit size
    /// of a header; none of this is checked. Only the header is written.
    static void writeFiller(char* p, size_t bytes);

    /// Returns whether a semi-space minor promotes an object in from-space whose header is `hdr`: it has reached the
    /// promotion age and is neither pinned nor a builder.
    inline bool shouldPromote(const Header* hdr) const {
        return hdr->age >= promotion_age_ && !hdr->pin && !hdr->builder;
    }
    /// Evacuates the child slots of `obj` for the serial copier. For the header of a large String or Bytes, calls
    /// `OldGenSpace::markLargeBodySeen` on its body instead, which does nothing if the header has been promoted.
    void scanObject(void *obj, OldGenSpace &oldgen, std::vector<void*> *promoted_objects);

    /// Reaches `obj` for the serial copier if it is a young large object, and returns whether it is one. Its address
    /// does not change.
    ///
    /// The first time that a minor reaches it, it is stamped with the minor's colour. If it has reached the promotion
    /// age and is not a builder it is promoted where it is, and queued for scanning on `promoted_objects`, or on
    /// `young_large_scan_` if that is null. Otherwise it is queued on `young_large_scan_`, aged by one unless it is
    /// a builder. Later times do nothing more.
    bool reachYoungLarge(void* obj, OldGenSpace& oldgen,
                         std::vector<void*>* promoted_objects);
#if ECO_HEAP_VALIDATE
    /// Aborts if a young large object is not pinned, is a builder with a nonzero age, or lies outside the bounding box
    /// that `OldGenSpace::mayBeYoungLarge` tests.
    void validateYoungLarge(OldGenSpace& oldgen) const;
    /// Aborts if an object in `promoted` refers to an address in the nursery or to a young large object.
    void validatePromotedHaveNoYoungChildren(OldGenSpace& oldgen,
                                             const std::vector<void*>& promoted) const;
#endif

    // Two-pass list copying for the serial minor: the cells of a list are copied one after another, and their heads
    // after, so that the cells one pass copies to to-space lie next to each other.

    /// Copies or promotes the list cells from `ptr` on, one after another, and updates `ptr` and the tail of each copy.
    /// It stops at the end of the list, at a target outside from-space, at one that already has a copy, and at one that
    /// is not a list cell, which it evacuates.
    ///
    /// Returns the first copy, in to-space or the old generation, or null if it copied no cell. The heads are left for
    /// `evacuateListHeads`; `needs_head_pass` is set to whether any copied cell has a head that is boxed and not a
    /// constant.
    void* evacuateListSpine(HPointer &ptr, OldGenSpace &oldgen,
                            std::vector<void*> *promoted_objects,
                            bool &needs_head_pass);

    /// Evacuates the boxed heads of the list cells from `first_cons` on, for as long as the tails lead to list cells in
    /// to-space or the old generation. Does nothing if `first_cons` is null.
    void evacuateListHeads(void* first_cons, OldGenSpace &oldgen,
                           std::vector<void*> *promoted_objects);

    friend class Allocator;
    friend class ThreadLocalHeap;
    friend class OldGenSpace;
    friend class NurserySpaceTestAccess;
};

// ============================================================================
// Test Access Helper
// ============================================================================

/// Access to the private state of a `NurserySpace`, for tests.
///
/// The functions are for the thread that owns the heap. An address that one returns describes the nursery at the time
/// of the call, and any collection, growth or reset may change it.
class NurserySpaceTestAccess {
public:
    /// Finishes and merges the tenure job now, if there is one, as at the start of a minor collection.
    static void tenureFlush(NurserySpace& nursery, OldGenSpace& oldgen) {
        nursery.tenureJoin(oldgen, 0, nullptr);
    }
    /// Returns the state of the region nursery, or null in semi-space mode. Good until the nursery is reset or
    /// destroyed.
    static RegionState* region(NurserySpace& nursery) { return nursery.rg_.get(); }

    /// Returns `NurserySpace::contains`.
    static bool contains(const NurserySpace& nursery, void* ptr) {
        return nursery.contains(ptr);
    }

    /// Returns `NurserySpace::bytesAllocated`.
    static size_t bytesAllocated(const NurserySpace& nursery) {
        return nursery.bytesAllocated();
    }

    /// Returns `NurserySpace::isInFromSpace`.
    static bool isInFromSpace(const NurserySpace& nursery, void* ptr) {
        return nursery.isInFromSpace(ptr);
    }

    /// Returns `NurserySpace::isInToSpace`.
    static bool isInToSpace(const NurserySpace& nursery, void* ptr) {
        return nursery.isInToSpace(ptr);
    }

    /// Calls `NurserySpace::clearToSpaceFreeRegion`.
    static void clearToSpaceFreeRegion(NurserySpace& nursery) {
        nursery.clearToSpaceFreeRegion();
    }

    // Extents.

    /// Returns the capacity of one extent in bytes.
    static size_t capacity(const NurserySpace& nursery) {
        return nursery.from_capacity_bytes_;
    }

    /// Returns the start of from-space, or of the nursery slot in region mode.
    static char* fromBase(const NurserySpace& nursery) { return nursery.fromBase(); }
    /// Returns the start of to-space, or null in region mode.
    static char* toBase(const NurserySpace& nursery)   { return nursery.toBase(); }

    /// Returns the end of from-space's capacity. Semi-space mode only.
    static char* fromEnd(const NurserySpace& nursery) {
        return nursery.fromBase() + nursery.from_capacity_bytes_;
    }

    /// Returns the start of the extent the mutator allocates in: from-space, or the current eden in region mode.
    static char* allocBase(const NurserySpace& nursery) {
        return nursery.rg_ ? nursery.rg_->eden_base : nursery.fromBase();
    }
    /// Returns the end of that extent's capacity.
    static char* allocEnd(const NurserySpace& nursery) {
        return nursery.rg_ ? nursery.rg_->eden_base + nursery.rg_->set.capacity : fromEnd(nursery);
    }

    /// Returns the capacity each extent may grow to.
    static size_t growthCeiling(const NurserySpace& nursery) {
        return nursery.growth_ceiling_bytes_;
    }

    /// Returns the number of the allocator slot that a semi-space nursery holds.
    static size_t sliceSlot(const NurserySpace& nursery) {
        return nursery.slice_.slot;
    }

    /// Returns whether from-space is the extent at the lower addresses. Always true in region mode.
    static bool fromIsLow(const NurserySpace& nursery) { return nursery.from_is_low_; }

    /// Calls `NurserySpace::checkAndGrow`.
    static void checkAndGrow(NurserySpace& nursery) { nursery.checkAndGrow(); }

    // The allocation limit.

    /// Returns `NurserySpace::ensureHeadroom`.
    static bool ensureHeadroom(NurserySpace& nursery, size_t n) {
        return nursery.ensureHeadroom(n);
    }

    /// Calls `NurserySpace::failSoftUnclamp`.
    static void failSoftUnclamp(NurserySpace& nursery) {
        nursery.failSoftUnclamp();
    }

    /// Returns the bytes between the bump pointer and the limit, which is what `ensureHeadroom` compares with, or 0
    /// when the limit is below the bump pointer.
    static size_t headroom(const NurserySpace& nursery) {
        const uintptr_t p = reinterpret_cast<uintptr_t>(nursery.bump_.ptr);
        const uintptr_t e = reinterpret_cast<uintptr_t>(nursery.bump_.end);
        return e >= p ? static_cast<size_t>(e - p) : 0;
    }

    /// Returns the bump pointer, the address of the next free byte.
    static char* bumpPtr(const NurserySpace& nursery) { return nursery.bump_.ptr; }
    /// Returns the allocation limit.
    static char* bumpEnd(const NurserySpace& nursery) { return nursery.bump_.end; }
    /// Sets the allocation limit to `end`, which must not be past the end of the extent. This is not checked.
    static void setBumpEnd(NurserySpace& nursery, char* end) { nursery.bump_.end = end; }
#if P1_CENSUS_COMPILED
    /// Forces the survivor-write census on or off for `nursery`.
    static void setSurvivorWriteCensus(NurserySpace& nursery, bool on) {
        nursery.census_forced_ = on ? 1 : 0;
    }
    /// The process-wide counts of the survivor-write census: objects hashed again, those that had changed, builders
    /// left out, and how many of `checked` were young large objects.
    struct CensusCounts { uint64_t checked, mismatched, skipped_builder, ylos_checked; };
    /// Returns the survivor-write census's counts.
    static CensusCounts survivorWriteCensusCounts();
    /// Returns how many of the changed survivors had tag `tag`, `sub` and first changed word `word`. `sub` is the
    /// constructor of a `Tag_Custom` or a number the census gave to a closure's evaluator, and otherwise 0. For young
    /// large objects and in region mode it is always 0. `word` is 0xFFFF when it is not known, as for objects over
    /// 128 bytes, young large objects and region mode.
    static uint64_t survivorWriteCensusHits(int tag, uint32_t sub, uint16_t word);
    /// Clears the counts and tables of the survivor-write census.
    static void resetSurvivorWriteCensus();
#endif

    /// Advances the bump pointer by `bytes` without checking the limit, so that a test can place it exactly. The bytes
    /// skipped do not hold an object, which a walk of the nursery would trip over.
    static void bumpBy(NurserySpace& nursery, size_t bytes) {
        nursery.bump_.ptr += bytes;
    }

    // Fillers and object bytes.

    /// Adds a filler of `bytes` bytes to the end of the survivor prefix, like one that a parallel minor leaves, and
    /// recomputes the limit. Semi-space mode only, right after a minor collection. `bytes` must be a multiple of 8 and
    /// at least 8. Both are asserted, the mode is not.
    static void appendFillerAfterMinor(NurserySpace& nursery, size_t bytes) {
        assert(nursery.bump_.ptr == nursery.survivor_end_ && bytes >= 8 && bytes % 8 == 0);
        Header* h = reinterpret_cast<Header*>(nursery.bump_.ptr);
        std::memset(h, 0, sizeof(Header));
        h->tag = Tag_Free;
        h->size = static_cast<u32>(bytes);
        nursery.bump_.ptr += bytes;
        nursery.survivor_end_ = nursery.bump_.ptr;
        nursery.filler_bytes_ += bytes;
        nursery.bump_.end = nursery.computeAllocEnd();
    }
    /// Returns the filler bytes in the survivor prefix.
    static size_t fillerBytes(const NurserySpace& nursery) { return nursery.filler_bytes_; }
    /// Returns `NurserySpace::objectBytesAllocated`.
    static size_t objectBytesAllocated(const NurserySpace& nursery) {
        return nursery.objectBytesAllocated();
    }
    /// Runs `checkAndGrow` as if a semi-space minor had copied `raw` bytes into to-space, `fillers` of them in fillers.
    static void checkAndGrowAt(NurserySpace& nursery, size_t raw, size_t fillers) {
        nursery.copy_ptr_ = nursery.toBase() + raw;
        nursery.filler_bytes_to_ = fillers;
        nursery.checkAndGrow();
        nursery.filler_bytes_to_ = 0;
    }

    /// Sets the allocation limit to `headroom` bytes past the bump pointer, as if a minor collection came due there.
    static void clampEnd(NurserySpace& nursery, size_t headroom) {
        nursery.bump_.end = nursery.bump_.ptr + headroom;
    }
};

// TLA-REGION(NSH.forEachYoung) begin
template <typename F>
size_t NurserySpace::forEachYoung(F&& f, size_t* bytes_out) {
    if (!rg_) return forEachSurvivor(f, bytes_out);
    assert(bump_.ptr == rg_->eden_base && "IM7: eden is not empty; the young walk is not exact");
    size_t n = 0, bytes = 0;
    auto walk = [&](char* lo, char* hi) {
        for (char* p = lo; p < hi;) {
            const size_t sz = getObjectSize(p);
#if ECO_HEAP_VALIDATE
            if (getHeader(p)->tag > Tag_Forward || sz == 0 || p + sz > hi) {
                std::fprintf(stderr, "[heap-validate] IM7: bad young object at %p (tag %u, size %zu)\n",
                             static_cast<void*>(p), (unsigned)getHeader(p)->tag, sz);
                std::fflush(stderr);
                std::abort();
            }
#endif
            if (getHeader(p)->tag != Tag_Free) {
                f(static_cast<void*>(p));
                ++n;
                bytes += sz;
            }
            p += sz;
        }
    };
    // Only the extent of age 1 is walked for builders: the next minor copies its builders on, so those left in an older
    // extent's builder area are dead.
    for (unsigned i = 0; i < rg_->n_surv; ++i) {
        region::Extent& X = rg_->x[i];
        if (X.state == region::XState::Young) {
            walk(X.base, X.surv_top);
            if (X.age == 1) walk(X.bld_lo, X.bld_hi);
        } else if (X.state == region::XState::Tenuring) {
            walk(X.base, X.surv_top);
        }
    }
    if (bytes_out) *bytes_out = bytes;
    return n;
}
// TLA-REGION(NSH.forEachYoung) end

} // namespace Elm

#endif // ECO_NURSERYSPACE_H
