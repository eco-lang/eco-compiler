//===- EcoProgramParts.h - Lower a program part by part -------------------===//
//
// `lowerProgramInParts` gives the LLVM-dialect module of a program as `runEcoToLLVMPipeline` does, but lowers each
// fragment of the program's bundle alone. What a fragment's lowering takes from the rest of the program is its
// `PartInterface`, and nothing else, so the lowered fragment is a function of the fragment's bytes, the interface and the
// compiler. That is what makes it possible to keep it for the next run.
//
// The steps are:
//
//   1. Parse the fragments, and note what each defines and which outside symbols it names.
//   2. Declare the outside functions in each fragment and run the early passes (`buildPartEarlyPipeline`) on it. This
//      also shows which of its functions could build their lists on the scratch stack (`UnwindExchange`), which uses
//      forbid that, and which of its constants are pure.
//   3. Decide from all fragments together, and make each fragment's interface.
//   4. Lower each fragment against its interface. A fragment that the decisions do not touch goes on from step 2.
//   5. Splice the lowered fragments into one module, keeping one of several equal copies of a symbol.
//   6. Make what belongs to the program as a whole (`linkProgramParts`) and run the passes that must see all of it
//      (`buildProgramPipeline`).
//
// With a `PartStore`, the result of steps 1, 2 and 4 for each fragment is kept under a key that covers all that the step
// reads. A fragment for which all three are found is not parsed at all; only its lowered form is.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_PARTS_H
#define ECO_PROGRAM_PARTS_H

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

/// What the lowering of one fragment is told of the rest of the program.
struct PartInterface {
    /// A symbol that the fragment names or defines, with the facts that were decided or read elsewhere.
    struct Symbol {
        /// Where the symbol is defined.
        enum Class : uint8_t {
            Own = 0,      ///< In the fragment. Listed only when `unwindKind` says something.
            Function = 1, ///< A function of another fragment.
            Other = 2,    ///< Something else of another fragment, such as a global.
        };
        std::string name;
        Class cls = Function;
        std::string type;        ///< The type of a `Function`, as MLIR prints it, and empty otherwise.
        bool cafMemo = false;    ///< Whether a `Function` carries `eco.caf_memo`.
        bool cafPure = false;    ///< Whether a `Function` with `cafMemo` has a body that `isPureCafBody` accepts.
        /// The element kind if the function builds its list on the scratch stack (`UnwindExchange::chosen`), or -1.
        int64_t unwindKind = -1;
    };
    bool listChunks = false;     ///< Whether a function of the program carries `eco.list_chunks`.
    std::vector<Symbol> symbols; ///< In byte-wise name order, each name once.

    /// Returns the interface as bytes. Interfaces with equal bytes give equal lowerings of a fragment.
    std::string encode() const;
};

/// What a `PartStore` keeps for a fragment, by the step of `lowerProgramInParts` that makes it.
enum class PartEntry : uint8_t {
    Symbols = 1, ///< Step 1: what the fragment defines and names.
    Facts = 2,   ///< Step 2: its share of what the exchange decides from.
    Lowered = 3, ///< Step 4: its lowered module, and what is left to `linkProgramParts`.
};

/// The digest that an entry of a `PartStore` is kept under.
///
/// It covers the kind of the entry, the version of its format, the fragment's bytes and what the step was told of the rest
/// of the program. It does not cover the build of the compiler or the settings that change its output, which a store that
/// outlasts the process must add.
using PartKey = std::array<uint8_t, 32>;

/// Keeps the results of lowering fragments. Both functions are called from several threads at once.
class PartStore {
public:
    virtual ~PartStore() = default;
    /// Returns the bytes that were stored under `kind` and `key`, undamaged, or null if there are none.
    virtual std::unique_ptr<llvm::MemoryBuffer> load(PartEntry kind, const PartKey &key) = 0;
    /// Offers `bytes` to be kept under `kind` and `key`. Whether they are is up to the store.
    virtual void store(PartEntry kind, const PartKey &key, std::string bytes) = 0;
};

/// The times of the steps of `lowerProgramInParts`, in seconds, and some counts.
struct PartsStats {
    unsigned parts = 0;        ///< The fragments of the program.
    unsigned rerun = 0;        ///< Those lowered again from the start in step 4.
    unsigned duplicates = 0;   ///< The equal copies dropped in step 5.
    uint64_t interfaceBytes = 0;
    /// The fragments whose entry of each kind was found in the store, and those that had to be parsed.
    unsigned symbolHits = 0, factHits = 0, loweredHits = 0, parsed = 0;
    /// Covers the keys of all `Lowered` entries in program order, so it stands for the program that they make up.
    PartKey loweredKeys{};
    double parse = 0, early = 0, exchange = 0, late = 0, splice = 0, link = 0, program = 0;
};

/// Lowers the program in the bundle `bytes`, closed world, and returns its module in the LLVM dialect.
///
/// The module holds the same ops as that of `runEcoToLLVMPipeline` with `closedWorldPipelineOptions()`, but top-level ops
/// may be in another order. `context` must have the required dialects loaded, and its thread pool is used.
///
/// An error means that this way of lowering does not apply to the program, or that the program is not valid; the message
/// says which part was the reason. The caller should then lower the program as a whole, which reports a fault in it.
/// `store` and `stats` may be null. An entry of the store that cannot be decoded counts as missing. If `scan` is not null,
/// it must be empty and is filled with the scan of the program. After an error its contents have no meaning.
///
/// With `scan`, the bodies of functions that were found in the store are not read: `ProgramScan::bodies` has them. Without it
/// the module is complete.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> lowerProgramInParts(llvm::StringRef bytes, mlir::MLIRContext &context,
                                                                      PartStore *store = nullptr,
                                                                      PartsStats *stats = nullptr,
                                                                      std::shared_ptr<symscan::ProgramScan> scan = nullptr);

/// Returns `module`, which must not have been lowered yet, as a bundle with one fragment for each top-level op. As in the
/// front end's bundles, a fragment also has a copy of each declaration of a kernel or runtime function that it uses.
///
/// This is for tests: a function is then lowered with nothing but what `lowerProgramInParts` tells it of all the others.
std::string bundleOfOperations(mlir::ModuleOp module);

} // namespace eco

#endif // ECO_PROGRAM_PARTS_H
