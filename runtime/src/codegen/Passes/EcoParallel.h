//===- EcoParallel.h - Chunked parallel loops over the MLIR thread pool ---===//
//
// Work that visits every function of a large module can be spread over MLIR's
// thread pool, but `mlir::parallelFor` and `mlir::parallelForEach` do too much
// bookkeeping per element when there are many small elements. They give each
// element an order number, so that diagnostics come out in element order, and
// recording and clearing that number each take a mutex shared by all the
// threads. With tens of thousands of elements the threads contend for it.
//
// `forEachChunk` makes the element a chunk, which is a contiguous range of
// indices, and limits the number of chunks. The mutex is then taken per chunk.
// Diagnostics still come out in chunk order, and within a chunk in the order the
// callback emits them. The limit allows several chunks per thread, so that
// a thread whose chunks are cheap can take more of them.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_PASSES_ECOPARALLEL_H
#define ECO_PASSES_ECOPARALLEL_H

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Threading.h"

#include <algorithm>
#include <cstddef>

namespace eco {

/// Calls `fn(lo, hi)` for non-empty half-open ranges that together cover `[0, n)`
/// exactly once, in parallel on `ctx`'s thread pool, and returns when all the
/// calls have. Does nothing when `n` is 0.
///
/// The same `fn` object may be called from several threads at once, so a call
/// must not touch anything another call writes, unless it synchronizes. Where the ranges
/// begin and end depends on the number of threads, so a result that must be
/// reproducible must not depend on it.
///
/// The number of ranges is `n / minPerChunk` rounded up, but at most 8 times the
/// context's thread count. `minPerChunk` must not be 0. It sets the number of
/// ranges and is not a strict minimum: 17 indices with a `minPerChunk` of 16 make
/// ranges of 8 and 9.
///
/// `fn(0, n)` is called once, on the calling thread, when there is only one range, when
/// multithreading is disabled on `ctx`, or when `serial` is true. `serial` is for
/// a caller that must keep the work on its own thread, for instance because that
/// thread runs at a low priority.
template <typename Fn>
void forEachChunk(mlir::MLIRContext *ctx, size_t n, Fn &&fn,
                  size_t minPerChunk = 16, bool serial = false) {
    if (n == 0)
        return;
    size_t nChunks = 1;
    if (!serial && ctx->isMultithreadingEnabled()) {
        size_t byWork = (n + minPerChunk - 1) / minPerChunk;
        nChunks = std::min<size_t>(byWork, 8 * ctx->getNumThreads());
    }
    if (nChunks <= 1) {
        fn(size_t(0), n);
        return;
    }
    mlir::parallelFor(ctx, 0, nChunks, [&](size_t c) {
        fn(n * c / nChunks, n * (c + 1) / nChunks);
    });
}

} // namespace eco

#endif // ECO_PASSES_ECOPARALLEL_H
