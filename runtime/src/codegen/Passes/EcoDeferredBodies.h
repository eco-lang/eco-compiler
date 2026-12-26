//===- EcoDeferredBodies.h - Function bodies read when they are needed ----===//
//
// A program that starts lazily needs few of its functions' bodies, and reading them all takes most of the time of loading
// a lowered module. `DeferredBodies` reads the other parts of modules from bytecode and leaves the bodies for later.
//
// A function whose body has not been read looks like a declaration: its region is empty. So as long as a program has such
// functions, whether a function is defined must be asked of its `symscan::SymbolScan` and not of the operation. That also
// keeps threads apart, because the region of one function can be filled while other functions are in use.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_DEFERRED_BODIES_H
#define ECO_DEFERRED_BODIES_H

#include "mlir/Bytecode/BytecodeReader.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace eco {

/// The functions of a program whose bodies are still in the bytecode they were read from.
///
/// First the modules are read with `readModule`, and `index` is called once. Until then only `readModule` may be called, from
/// any thread. Afterwards `ensure` and `ensureAll` may be called from any thread. `forget` and `setAfterRead` may not run at
/// the same time as anything else.
///
/// This object points to the functions and does not own them. It may outlive them if it is then only destroyed. The
/// BytecodeReader asks for a call of its `finalize`, which would read or erase the functions that are left; it only asserts
/// that, and LLVM is built without assertions here, so the readers are destroyed without it.
class DeferredBodies {
public:
    /// Reads the module at `offset` of `bytes`, a multiple of 8, without the bodies of its functions. Returns null, with a
    /// diagnostic, if it cannot be read. `bytes` is kept.
    mlir::OwningOpRef<mlir::ModuleOp> readModule(std::unique_ptr<llvm::MemoryBuffer> bytes, size_t offset,
                                                 mlir::MLIRContext *context);

    /// Ends the reading of modules.
    void index();

    /// Makes sure that `op` is complete. Does nothing for an operation that has no body to be read, or is not known here.
    /// Returns false, with a diagnostic, if the body cannot be read.
    bool ensure(mlir::Operation *op) const;

    /// Does `ensure` for every function, one after the other. Stops early, and returns false, if one fails or if `stop`,
    /// which may be null, returns true.
    bool ensureAll(llvm::function_ref<bool()> stop = nullptr) const;

    /// Must be called before `op` is erased, because another operation could get its address.
    void forget(mlir::Operation *op);

    /// Sets a function to be called with each function right after its body has been read, before anyone else sees it.
    void setAfterRead(std::function<void(mlir::Operation *)> fn) { afterRead_ = std::move(fn); }

private:
    /// One module's bytecode. The reader works on one function at a time.
    struct Source {
        explicit Source(mlir::MLIRContext *context) : config(context, /*verifyAfterParse=*/false) {}
        mlir::ParserConfig config;                 ///< The reader keeps a reference to it.
        std::unique_ptr<llvm::MemoryBuffer> bytes;
        std::unique_ptr<mlir::BytecodeReader> reader;
        std::mutex mutex;                          ///< Held while the reader is in use.
        std::vector<mlir::Operation *> functions;  ///< Those left unread. Only for `index`.
    };
    /// One function that was left unread.
    struct Body {
        explicit Body(Source *source) : source(source) {}
        Source *source;
        std::atomic<bool> read{false};  ///< Set, under the source's mutex, when the function is complete.
    };

    std::mutex mutex_;                  ///< Guards `sources_` until `index`.
    std::deque<Source> sources_;
    std::deque<Body> bodies_;
    llvm::DenseMap<mlir::Operation *, Body *> bodyOf_;
    std::function<void(mlir::Operation *)> afterRead_;
};

} // namespace eco

#endif // ECO_DEFERRED_BODIES_H
