//===- jvm-dialect-tool.cpp - parse, verify, print and emit `jvm` MLIR ------===//
//
// The `jvm` dialect describes JVM class files as MLIR. This tool runs the
// dialect's parser, verifiers, passes and emitter on `jvm` modules written by
// hand, so that they can be tested without the `eco` dialect and the lowering
// from it. The target `jvm-dialect-test` uses it for some of the tests in
// test/jvm/dialect/. The compiler driver is eco-jvmc, not this tool.
//
//   jvm-dialect-tool [FILE] [-o OUT] [--emit=mlir|classes|jar|none]
//
// It parses and verifies FILE, runs the passes asked for, and then does what
// `--emit` says. FILE is standard input if it is `-` or missing.
//
//   mlir      Prints the module to OUT, or to standard output if OUT is `-` or
//             missing. This is the default. If FILE is read but processing it
//             fails, the file OUT is deleted, even if it existed before.
//   classes   Writes each class to OUT/<name>.class. A name with slashes gives
//             a file in a subdirectory of OUT.
//   jar       Writes the classes to the jar OUT. If the module has a string
//             attribute `jvm.main_class`, it becomes the jar's Main-Class.
//   none      Writes no module and no class.
//
// A method body can be written to a class file only in stack form, where the
// operands of an op are the top of the JVM's operand stack. The passes work on
// SSA form, the ordinary form of MLIR:
//
//   --peephole            Runs jvm-peephole, which removes needless boxes and
//                         some unused ops. It is given no `KernelTwinTable`
//                         here, so it replaces no kernel call with a variant
//                         that takes or returns raw values.
//   --stackify            Runs jvm-stackify, which turns SSA form into stack
//                         form. With both options, jvm-peephole runs first.
//
// Two options change how FILE is read:
//
//   --split-input-file    Processes each chunk between `// -----` lines as a
//                         module of its own. A chunk that fails does not stop
//                         the others. A `// -----` line is written between the
//                         results, to OUT with `--emit=mlir` and otherwise to
//                         standard output. All chunks have the same OUT, so
//                         with `--emit=jar` a later jar replaces an earlier one.
//   --verify-diagnostics  Compares the diagnostics of parsing and verifying with
//                         annotations such as `expected-error` in FILE, and
//                         prints the mismatches. No pass runs, and no module is
//                         printed or emitted. With `--emit=mlir` a file OUT
//                         still loses its old contents.
//
// Three options do something else and do not read FILE. If several are given, the
// first in this list counts:
//
//   --check-insn-table    Compares the dialect's instruction table with
//                         `CodeBuilder`, which encodes the instructions.
//   --list-ops            Prints the name of every op of the dialect.
//   --bench=N             If N is more than 0, builds N methods of about 5,000
//                         ops, verifies, prints, parses and emits them. With
//                         any other N the option is ignored. Counts and the
//                         result of the round trip go to standard output, times
//                         and peak memory to standard error.
//
// MLIR's own options for its printer, context and pass manager are accepted too,
// such as --mlir-print-op-generic.
//
// The exit status is 2 if `--emit` has another value than those above, or is
// `classes` or `jar` while `-o` is missing or `-`. It is 1 after any other error
// that the tool reports, and also if a comparison fails: of the annotations, of
// the instruction table, or of the text in the round trip of `--bench`.
//
//===----------------------------------------------------------------------===//

#include "CodeBuilder.h"
#include "JarWriter.h"
#include "JvmDialect.h"
#include "JvmEmitter.h"
#include "JvmPeephole.h"
#include "JvmStackify.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"
#include "mlir/Support/ToolUtilities.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <set>
#include <sys/resource.h>

using namespace mlir;
namespace ej = eco::jvm;
namespace ir = eco::jvm::ir;

namespace {

// The options of the command line. The file comment says how they work together.
llvm::cl::opt<std::string> input_file(llvm::cl::Positional, llvm::cl::desc("<input .mlir>"), llvm::cl::init("-"));
llvm::cl::opt<std::string> output_file("o", llvm::cl::desc("output file or directory"), llvm::cl::init("-"));
llvm::cl::opt<std::string> emit("emit", llvm::cl::desc("mlir | classes | jar | none"), llvm::cl::init("mlir"));
llvm::cl::opt<bool> split_input("split-input-file", llvm::cl::desc("process each `// -----` chunk separately"));
llvm::cl::opt<bool> verify_diagnostics("verify-diagnostics", llvm::cl::desc("check expected-* annotations"));
llvm::cl::opt<bool> check_insn_table("check-insn-table", llvm::cl::desc("check the table ops against CodeBuilder"));
llvm::cl::opt<bool> peephole("peephole", llvm::cl::desc("run jvm-peephole (SSA form) first"));
llvm::cl::opt<bool> stackify("stackify", llvm::cl::desc("run jvm-stackify before printing or emitting"));
llvm::cl::opt<bool> list_ops("list-ops", llvm::cl::desc("print the name of every jvm op"));
llvm::cl::opt<int> bench("bench", llvm::cl::desc("scale test: N methods of ~5,000 stack-form ops"), llvm::cl::init(0));

/// Returns the time from `t` until now, in seconds.
double secondsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

/// Returns the largest resident memory this process has had so far, in MiB. It takes `ru_maxrss` to be in KiB, the unit
/// Linux uses.
long peakRssMb() {
    struct rusage u {};
    getrusage(RUSAGE_SELF, &u);
    return u.ru_maxrss / 1024;
}

/// Emits the classes of `module` and writes them to the place that `-o` names. `--emit` must be `classes` or `jar`. The
/// classes must be verified. A class that has a method in SSA form fails.
///
/// A class that fails does not stop the others. All errors are printed to standard error at the end, and the function
/// then returns failure. By that time the good classes have been written with `--emit=classes`, while a jar is written
/// only if there was no error.
LogicalResult emitOutputs(ModuleOp module) {
    std::vector<std::string> errors;
    ej::JarWriter jar;
    if (auto main = module->getAttrOfType<StringAttr>("jvm.main_class")) {
        jar.setMainClass(std::string_view(main.getValue().data(), main.getValue().size()));
    }
    bool ok = ir::emitModule(
        module,
        [&](ir::EmittedClass &&c) {
            if (emit == "classes") {
                ej::Status s = ej::writeFileAtomically(output_file + "/" + c.name + ".class", c.bytes);
                if (!s) {
                    errors.push_back(s.error().message);
                }
            } else if (ej::Status s = jar.addClass(c.name, std::move(c.bytes)); !s) {
                errors.push_back(s.error().message);
            }
            return true;
        },
        errors);
    if (ok && errors.empty() && emit == "jar") {
        if (ej::Status s = jar.writeFile(output_file); !s) {
            errors.push_back(s.error().message);
        }
    }
    for (const std::string &e : errors) {
        llvm::errs() << "jvm-dialect-tool: " << e << "\n";
    }
    return success(ok && errors.empty());
}

/// Parses and verifies the module in `buffer`, runs the passes asked for, and prints it to `os` or emits it, as the
/// options say. `os` is used only with `--emit=mlir`.
///
/// Returns failure if any step fails. With `--verify-diagnostics` the result is instead whether the diagnostics of
/// parsing and verifying are those that the annotations in `buffer` expect, and nothing is done after that.
LogicalResult processBuffer(std::unique_ptr<llvm::MemoryBuffer> buffer, llvm::raw_ostream &os, MLIRContext &ctx) {
    auto sm = std::make_shared<llvm::SourceMgr>();
    sm->AddNewSourceBuffer(std::move(buffer), llvm::SMLoc());
    std::unique_ptr<SourceMgrDiagnosticVerifierHandler> verifier;
    std::unique_ptr<SourceMgrDiagnosticHandler> handler;
    std::unique_ptr<ScopedDiagnosticHandler> verifier_scope;
    if (verify_diagnostics) {
        verifier = std::make_unique<SourceMgrDiagnosticVerifierHandler>(*sm, &ctx);
        verifier_scope = verifier->registerInContext(&ctx);
    } else {
        handler = std::make_unique<SourceMgrDiagnosticHandler>(*sm, &ctx);
    }
    ParserConfig config(&ctx, /*verifyAfterParse=*/true);
    OwningOpRef<ModuleOp> module = parseSourceFile<ModuleOp>(sm, config);
    if (verify_diagnostics) {
        // A module that does not parse is not a failure here if the annotations expect its errors.
        return verifier->verify();
    }
    if (!module) {
        return failure();
    }
    if (peephole || stackify) {
        PassManager pm(&ctx);
        if (failed(applyPassManagerCLOptions(pm))) {
            return failure();
        }
        if (peephole) {
            pm.addPass(ir::createJvmPeepholePass());
        }
        if (stackify) {
            pm.addPass(ir::createJvmStackifyPass());
        }
        if (failed(pm.run(*module))) {
            return failure();
        }
    }
    if (emit == "mlir") {
        module->print(os, OpPrintingFlags());
        os << "\n";
        return success();
    }
    if (emit == "none") {
        return success();
    }
    return emitOutputs(*module);
}

// ========== --check-insn-table ==========

/// Compares the instruction table, the rows of JvmOps.td that define the ops with the `SimpleInsn` interface, with
/// `CodeBuilder`. Prints the differences it finds to standard error and a summary to standard output, and returns the
/// exit status: 0 if they agree and 1 if not. The dialect must be loaded in `ctx`.
///
/// For each of these ops it builds a method that pushes operands of the kinds in the row, emits the row's `ej::Op`, and
/// pops the results. It checks that
///
/// - `CodeBuilder` accepts the operands. It tells int, long, float, double and reference apart, but not one type of
///   reference from another.
/// - The results take as many stack slots in all as the row says. A result of another kind with the same number of
///   slots, such as a float for an int, is not noticed.
/// - The opcode written is the one in the row. This is not checked if `CodeBuilder` reported an error.
///
/// It also checks that each `ej::Op` belongs to exactly one op of the dialect.
int checkInsnTable(MLIRContext &ctx) {
    std::set<unsigned> seen;
    unsigned count = 0;
    bool ok = true;
    for (RegisteredOperationName name : ctx.getRegisteredOperations()) {
        auto *iface = name.getInterface<ir::SimpleInsn>();
        if (!iface) {
            continue;
        }
        count++;
        ej::Op op = iface->cbOp();
        llvm::StringRef sig = iface->signature();
        auto [ins, outs] = sig.split('>');
        if (!seen.insert(static_cast<unsigned>(op)).second) {
            llvm::errs() << name.getStringRef() << ": a second op for the same CodeBuilder Op\n";
            ok = false;
        }
        ej::ClassWriter cw("check/T");
        ej::CodeBuilder cb(cw, ej::Acc::Public | ej::Acc::Static, "m", "()V");
        unsigned pushes = 0;
        for (size_t i = 0; i < ins.size(); ++i, ++pushes) {
            switch (ins[i]) {
            case 'I':
                cb.iconst(0);
                break;
            case 'J':
                cb.lconst(0);
                break;
            case 'F':
                cb.fconst(0.0f);
                break;
            case 'D':
                cb.dconst(0.0);
                break;
            case '[':
                ++i; // Skips the letter of the element type. CodeBuilder tracks only that a value is a reference.
                [[fallthrough]];
            default:
                cb.aconstNull();
                break;
            }
        }
        uint32_t depth_before = cb.stackDepth();
        cb.op(op);
        uint32_t want_after = 0;
        for (size_t i = 0; i < outs.size(); ++i) {
            if (outs[i] == '[') {
                ++i;
            }
            want_after += (outs[i] == 'J' || outs[i] == 'D') ? 2 : 1;
        }
        if (!cb.hasError() && cb.stackDepth() != want_after) {
            llvm::errs() << name.getStringRef() << ": CodeBuilder leaves " << cb.stackDepth()
                         << " stack slots, the table row \"" << sig << "\" says " << want_after << "\n";
            ok = false;
        }
        for (size_t i = outs.size(); i-- > 0;) {
            if (outs[i] == 'J' || outs[i] == 'D') {
                cb.pop2();
            } else if (outs[i] != '[') {
                cb.pop();
            }
        }
        cb.returnValue();
        auto m = cb.finish();
        if (!m) {
            llvm::errs() << name.getStringRef() << ": CodeBuilder rejects the table row \"" << sig
                         << "\": " << m.error().message << "\n";
            ok = false;
            continue;
        }
        (void)depth_before;
        // `attributes` starts with the Code attribute: name (2 bytes), length (4), max_stack (2), max_locals (2),
        // code_length (4), then the code. There are no locals and so no prologue, and each push above is one byte
        // long, so the instruction is at offset `pushes` of the code.
        ej::u8 written = m->attributes[14 + pushes];
        if (written != iface->opcode()) {
            llvm::errs() << name.getStringRef() << ": opcode 0x" << llvm::utohexstr(iface->opcode())
                         << " in the table, CodeBuilder writes 0x" << llvm::utohexstr(written) << "\n";
            ok = false;
        }
    }
    // ArrayLength is the last enumerator.
    unsigned n_ops = static_cast<unsigned>(ej::Op::ArrayLength) + 1;
    for (unsigned i = 0; i < n_ops; ++i) {
        if (!seen.count(i)) {
            llvm::errs() << "CodeBuilder Op #" << i << " has no table op\n";
            ok = false;
        }
    }
    llvm::outs() << "insn-table: " << count << " table ops, " << n_ops << " CodeBuilder Ops: "
                 << (ok ? "agree" : "DISAGREE") << "\n";
    return ok ? 0 : 1;
}

// ========== --bench ==========

/// Builds a module for `--bench` with `n` methods in stack form, at most 500 to a class, and sets `ops` to the number
/// of ops in their bodies.
///
/// Each body has 5,005 ops in six blocks. It is a loop that counts to 3. The loop has a block that tests the counter
/// and three blocks that each repeat a sequence of nine ops 185 times: load, lconst, ladd and store; getstatic,
/// checkcast, invokestatic and pop; iinc. The field read and the method called, `f` and `id`, are members of the same
/// class, so the verifier looks them up. `ops` does not count the body of `id`.
///
/// The dialect must be loaded in `ctx`, which must outlive the module.
OwningOpRef<ModuleOp> buildBenchModule(MLIRContext &ctx, int n, size_t &ops) {
    OpBuilder b(&ctx);
    Location loc = b.getUnknownLoc();
    OwningOpRef<ModuleOp> module = ModuleOp::create(loc);
    Type i32 = b.getI32Type(), i64 = b.getI64Type();
    Type obj = ir::RefType::get(&ctx, "java/lang/Object");
    Type str = ir::RefType::get(&ctx, "java/lang/String");
    auto access = [&](ir::MethodAccess a) { return ir::MethodAccessAttr::get(&ctx, a); };
    ir::ClassOp cls;
    std::string cls_name;
    ops = 0;
    for (int i = 0; i < n; ++i) {
        if (i % 500 == 0) {
            b.setInsertionPointToEnd(module->getBody());
            cls_name = "bench/C" + std::to_string(i / 500);
            cls = ir::ClassOp::create(b, loc, b.getStringAttr(cls_name), StringAttr(), b.getStringAttr("java/lang/Object"),
                                      ir::ClassAccessAttr::get(&ctx, ir::ClassAccess::Public | ir::ClassAccess::Super),
                                      b.getStrArrayAttr({}), StringAttr());
            cls.getBody().emplaceBlock();
            b.setInsertionPointToEnd(&cls.getMembers());
            ir::FieldOp::create(b, loc, b.getStringAttr("f"), StringAttr(), b.getStringAttr("Ljava/lang/Object;"),
                                ir::FieldAccessAttr::get(&ctx, ir::FieldAccess::Static));
            auto id = ir::MethodOp::create(b, loc, b.getStringAttr("id"), StringAttr(),
                                           b.getStringAttr("(Ljava/lang/String;)Ljava/lang/String;"),
                                           access(ir::MethodAccess::Public | ir::MethodAccess::Static), b.getUnitAttr(),
                                           b.getTypeArrayAttr({str}));
            OpBuilder::InsertionGuard g(b);
            b.setInsertionPointToEnd(&id.getBody().emplaceBlock());
            Value v = ir::LoadOp::create(b, loc, str, b.getI32IntegerAttr(0));
            ir::ReturnOp::create(b, loc, v);
        }
        b.setInsertionPointToEnd(&cls.getMembers());
        auto meth = ir::MethodOp::create(b, loc, b.getStringAttr("m" + std::to_string(i)), StringAttr(),
                                         b.getStringAttr("(J)J"), access(ir::MethodAccess::Public | ir::MethodAccess::Static),
                                         b.getUnitAttr(), b.getTypeArrayAttr({i64, i32}));
        Region &r = meth.getBody();
        Block *entry = &r.emplaceBlock();
        Block *head = &r.emplaceBlock();
        std::vector<Block *> body;
        for (int k = 0; k < 3; ++k) {
            body.push_back(&r.emplaceBlock());
        }
        Block *exit = &r.emplaceBlock();
        b.setInsertionPointToEnd(entry);
        ir::FallthroughOp::create(b, loc, head);
        b.setInsertionPointToEnd(head);
        Value c = ir::LoadOp::create(b, loc, i32, b.getI32IntegerAttr(1));
        Value lim = ir::IConstOp::create(b, loc, i32, b.getI32IntegerAttr(3));
        ir::IfICmpOp::create(b, loc, ir::Cond::ge, c, lim, exit, body[0]);
        ops += 4;
        for (int k = 0; k < 3; ++k) {
            b.setInsertionPointToEnd(body[k]);
            for (int j = 0; j < 185; ++j) {
                Value l = ir::LoadOp::create(b, loc, i64, b.getI32IntegerAttr(0));
                Value k64 = ir::LConstOp::create(b, loc, i64, b.getI64IntegerAttr(j));
                Value s = ir::LAddOp::create(b, loc, i64, l, k64);
                ir::StoreOp::create(b, loc, s, b.getI32IntegerAttr(0));
                Value f = ir::GetStaticOp::create(b, loc, obj,
                                                  SymbolRefAttr::get(b.getStringAttr(cls_name), {FlatSymbolRefAttr::get(b.getStringAttr("f"))}),
                                                  b.getStringAttr("Ljava/lang/Object;"));
                Value cs = ir::CheckCastOp::create(b, loc, str, f);
                auto call = ir::InvokeStaticOp::create(
                    b, loc, TypeRange{str}, SymbolRefAttr::get(b.getStringAttr(cls_name), {FlatSymbolRefAttr::get(b.getStringAttr("id"))}),
                    b.getStringAttr("(Ljava/lang/String;)Ljava/lang/String;"), ValueRange{cs}, UnitAttr());
                ir::PopOp::create(b, loc, call.getR());
                ir::IIncOp::create(b, loc, b.getI32IntegerAttr(1), b.getI32IntegerAttr(0));
                ops += 9;
            }
            if (k < 2) {
                ir::FallthroughOp::create(b, loc, body[k + 1]);
            } else {
                ir::IIncOp::create(b, loc, b.getI32IntegerAttr(1), b.getI32IntegerAttr(1));
                ir::GotoOp::create(b, loc, ValueRange{}, head);
                ops++;
            }
            ops++;
        }
        b.setInsertionPointToEnd(exit);
        Value res = ir::LoadOp::create(b, loc, i64, b.getI32IntegerAttr(0));
        ir::ReturnOp::create(b, loc, res);
        ops += 2;
    }
    return module;
}

/// Runs `--bench` with `n` methods, which must be more than 0, and returns the exit status. The dialect must be loaded
/// in `ctx`.
///
/// Builds the module, verifies it, prints it, parses the text and prints the result again, and emits the classes, which
/// are not written to a file. The status is 1 if the module does not verify, the text does not parse, the two texts
/// differ or a class cannot be emitted. The first two end the run at once.
///
/// Counts, the outcome of the round trip and the size of the printed text go to standard output. Times, peak
/// memory and the total size of the class files go to standard error. The parsing time includes verification.
int runBench(MLIRContext &ctx, int n) {
    auto t0 = std::chrono::steady_clock::now();
    size_t ops = 0;
    OwningOpRef<ModuleOp> module = buildBenchModule(ctx, n, ops);
    double t_build = secondsSince(t0);
    long rss_built = peakRssMb();

    auto t1 = std::chrono::steady_clock::now();
    if (failed(verify(*module))) {
        llvm::errs() << "bench: the module does not verify\n";
        return 1;
    }
    double t_verify = secondsSince(t1);

    auto t2 = std::chrono::steady_clock::now();
    std::string text;
    {
        llvm::raw_string_ostream os(text);
        module->print(os);
    }
    double t_print = secondsSince(t2);
    auto t3 = std::chrono::steady_clock::now();
    ParserConfig config(&ctx, /*verifyAfterParse=*/true);
    OwningOpRef<ModuleOp> reparsed = parseSourceString<ModuleOp>(text, config);
    double t_parse = secondsSince(t3);
    if (!reparsed) {
        llvm::errs() << "bench: the printed module does not parse\n";
        return 1;
    }
    std::string text2;
    {
        llvm::raw_string_ostream os(text2);
        reparsed->print(os);
    }
    bool round_trip = text == text2;
    size_t text_mb = text.size() >> 20;
    reparsed = nullptr;
    text.clear();
    text.shrink_to_fit();
    text2.clear();
    text2.shrink_to_fit();

    auto t4 = std::chrono::steady_clock::now();
    std::vector<std::string> errors;
    size_t classes = 0, bytes = 0;
    bool ok = ir::emitModule(
        *module,
        [&](ir::EmittedClass &&c) {
            classes++;
            bytes += c.bytes.size();
            return true;
        },
        errors, /*erase_emitted=*/true);
    double t_emit = secondsSince(t4);
    for (const std::string &e : errors) {
        llvm::errs() << "bench: " << e << "\n";
    }
    llvm::outs() << "bench: " << n << " methods, " << ops << " ops\n";
    llvm::outs() << "bench: round trip " << (round_trip ? "identical" : "DIFFERENT") << " (" << text_mb << " MB text)\n";
    llvm::outs() << "bench: emitted " << classes << " classes" << (ok ? "" : " WITH ERRORS") << "\n";
    llvm::errs() << llvm::format("bench: build %.2f s, verify %.2f s, print %.2f s, parse+verify %.2f s, emit %.2f s; "
                                 "%.0f ns/op built; peak RSS %ld MB after build, %ld MB total; %zu class bytes\n",
                                 t_build, t_verify, t_print, t_parse, t_emit, 1e9 * t_build / static_cast<double>(ops),
                                 rss_built, peakRssMb(), bytes);
    return ok && round_trip ? 0 : 1;
}

} // namespace

/// Runs the tool. The file comment describes the options and the exit status.
int main(int argc, char **argv) {
    llvm::InitLLVM init(argc, argv);
    registerAsmPrinterCLOptions();
    registerMLIRContextCLOptions();
    registerPassManagerCLOptions();
    llvm::cl::ParseCommandLineOptions(argc, argv, "jvm dialect test driver\n");
    if (emit != "mlir" && emit != "classes" && emit != "jar" && emit != "none") {
        llvm::errs() << "jvm-dialect-tool: --emit must be mlir, classes, jar or none\n";
        return 2;
    }
    if ((emit == "classes" || emit == "jar") && output_file == "-") {
        llvm::errs() << "jvm-dialect-tool: --emit=" << emit << " needs -o\n";
        return 2;
    }

    DialectRegistry registry;
    registry.insert<ir::JvmDialect>();
    MLIRContext ctx(registry);
    ctx.loadAllAvailableDialects();
    // When this is on, MLIR attaches the op, as a note, to a diagnostic reported on it. The annotations would then have
    // to expect that note as well.
    ctx.printOpOnDiagnostic(!verify_diagnostics);

    if (check_insn_table) {
        return checkInsnTable(ctx);
    }
    if (list_ops) {
        for (RegisteredOperationName name : ctx.getRegisteredOperations()) {
            if (name.getDialectNamespace() == "jvm") {
                llvm::outs() << name.getStringRef() << "\n";
            }
        }
        return 0;
    }
    if (bench > 0) {
        return runBench(ctx, bench);
    }

    std::string err;
    std::unique_ptr<llvm::MemoryBuffer> file = openInputFile(input_file, &err);
    if (!file) {
        llvm::errs() << "jvm-dialect-tool: " << err << "\n";
        return 1;
    }
    bool to_stdout = emit != "mlir" || output_file == "-";
    std::unique_ptr<llvm::ToolOutputFile> out;
    if (!to_stdout) {
        out = openOutputFile(output_file, &err);
        if (!out) {
            llvm::errs() << "jvm-dialect-tool: " << err << "\n";
            return 1;
        }
    }
    llvm::raw_ostream &os = out ? out->os() : llvm::outs();
    auto chunk = [&](std::unique_ptr<llvm::MemoryBuffer> buffer, llvm::raw_ostream &o) {
        return processBuffer(std::move(buffer), o, ctx);
    };
    LogicalResult r = splitAndProcessBuffer(std::move(file), chunk, os, split_input ? kDefaultSplitMarker : "",
                                            split_input ? "// -----" : "");
    if (failed(r)) {
        return 1;
    }
    if (out) {
        out->keep();
    }
    return 0;
}
