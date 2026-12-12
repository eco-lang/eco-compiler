//===- jvm-dialect-tool.cpp - parse, verify, print and emit `jvm` MLIR ------===//
//
// The test driver of the `jvm` dialect (test/jvm/dialect/, target
// jvm-dialect-test). It links only MLIR core, the dialect and the emitter.
//
//   jvm-dialect-tool FILE [-o OUT] [--emit=mlir|classes|jar|none]
//       Parses and verifies FILE (`-` for stdin), then prints it (mlir, the
//       default), writes each class to OUT/<name>.class (classes), writes a jar
//       to OUT with Main-Class from the `jvm.main_class` module attribute (jar),
//       or only verifies (none). Exit status 1 on any error.
//   --split-input-file    process each `// -----` chunk on its own
//   --verify-diagnostics  check `expected-error` (etc.) annotations instead of
//                         printing diagnostics (the verifier-negative fixtures)
//   --peephole            run jvm-peephole (SSA form) first
//   --stackify            run jvm-stackify (SSA form -> stack form) first (after --peephole)
//   --check-insn-table    check every table-generated op against CodeBuilder
//   --list-ops            print the name of every jvm op (the coverage fixture)
//   --bench=N             build N stack-form methods of ~5,000 ops, verify, print
//                         and reparse, emit; report times and peak memory
//   plus MLIR's printer options (--mlir-print-op-generic, ...).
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

double secondsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

long peakRssMb() {
    struct rusage u {};
    getrusage(RUSAGE_SELF, &u);
    return u.ru_maxrss / 1024;
}

// Writes the module's classes (`classes`: a directory; `jar`: a jar file).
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

// Parses, verifies and prints or emits one buffer.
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
        // Only the annotations decide.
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

// Checks every op with the SimpleInsn interface: CodeBuilder accepts its CodeBuilder Op with
// operands of the table row's kinds, leaves results of the row's kinds, and writes the row's
// opcode; and every CodeBuilder Op has exactly one table op.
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
                ++i; // The array's element letter; CodeBuilder tracks only "reference".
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
        // Code attribute: name(2) length(4) max_stack(2) max_locals(2) code_length(4), then code; every
        // sample push above is one byte, so the instruction is at offset `pushes`.
        ej::u8 written = m->attributes[14 + pushes];
        if (written != iface->opcode()) {
            llvm::errs() << name.getStringRef() << ": opcode 0x" << llvm::utohexstr(iface->opcode())
                         << " in the table, CodeBuilder writes 0x" << llvm::utohexstr(written) << "\n";
            ok = false;
        }
    }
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

// Builds `n` stack-form methods in classes of 500. Each is a counted loop whose body does, 250
// times: load, lconst, ladd, store; getstatic, checkcast, invokestatic of an in-module method,
// pop; iinc - about 5,000 ops per method in 6 blocks.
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
            // id(String)String, the callee.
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
    // As mlir-opt: an expected diagnostic must not carry the op dump as a note.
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
