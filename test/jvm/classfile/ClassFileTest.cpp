//===- ClassFileTest.cpp - Tests of the JVM class-file and jar writer -------===//
//
// Writes classes exercising every CodeBuilder emit function, runs each on the
// pinned JDK with -Xverify:all and compares its standard output with the
// expected text, and runs `javap -v` on every class file (it must parse, show
// major version 71, and show the instruction forms the test is about: wide,
// goto_w, ldc_w, ldc2_w, tableswitch, lookupswitch, full_frame). Then writes
// jars and runs them with `java -cp` and `java -jar`, checks they are byte-for-
// byte reproducible and that JarInputStream accepts every entry's CRC, and
// checks the writer's documented errors (negative tests, no JVM needed).
//
// Usage: eco-jvm-classfile-test --java J --javac C --javap P --src DIR --out DIR
// (target jvm-classfile-test passes the pinned JDK's tools). Exit status 0
// iff every check passed.
//
//===----------------------------------------------------------------------===//

#include "ClassFile.h"
#include "CodeBuilder.h"
#include "JarWriter.h"

#include <sys/wait.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using namespace eco::jvm;

namespace {

// ========== Harness ==========

struct Config {
    std::string java, javac, javap, src, out;
};

Config cfg;
int passed = 0;
int failed = 0;

void check(bool ok, const std::string &name, const std::string &detail = "") {
    if (ok) {
        passed++;
        std::printf("PASS %s\n", name.c_str());
    } else {
        failed++;
        std::printf("FAIL %s\n", name.c_str());
        if (!detail.empty()) {
            std::printf("     %s\n", detail.c_str());
        }
    }
    std::fflush(stdout);
}

std::string quote(const std::string &s) {
    std::string r = "'";
    for (char c : s) {
        if (c == '\'') {
            r += "'\\''";
        } else {
            r += c;
        }
    }
    return r + "'";
}

struct RunResult {
    int exit_code = -1;
    std::string out;
};

// Runs a shell command, capturing standard output (standard error is redirected by the caller).
RunResult run(const std::string &cmd) {
    RunResult r;
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) {
        return r;
    }
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, p)) > 0) {
        r.out.append(buf, n);
    }
    int st = pclose(p);
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return r;
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string classesDir() { return cfg.out + "/classes"; }

// Serializes a class into classes/<name>.class; returns false (and records a failure) on error.
bool save(ClassWriter &cw, std::vector<u8> *bytes_out = nullptr) {
    auto bytes = cw.finish();
    if (!bytes) {
        check(false, "write " + cw.thisClass(), bytes.error().message);
        return false;
    }
    Status s = writeFileAtomically(classesDir() + "/" + cw.thisClass() + ".class", *bytes);
    if (!s) {
        check(false, "save " + cw.thisClass(), s.error().message);
        return false;
    }
    if (bytes_out) {
        *bytes_out = *bytes;
    }
    return true;
}

// Finishes a method into its class; records a failure on error.
bool addTo(ClassWriter &cw, CodeBuilder &cb) {
    auto m = cb.finish();
    if (!m) {
        check(false, "finish " + cb.methodLabel(), m.error().message);
        return false;
    }
    Status s = cw.addMethod(std::move(*m));
    if (!s) {
        check(false, "add " + cb.methodLabel(), s.error().message);
        return false;
    }
    return true;
}

std::string firstDiff(const std::string &want, const std::string &got) {
    size_t i = 0;
    while (i < want.size() && i < got.size() && want[i] == got[i]) {
        i++;
    }
    size_t line_start = want.rfind('\n', i == 0 ? 0 : i - 1);
    line_start = line_start == std::string::npos ? 0 : line_start + 1;
    auto lineAt = [](const std::string &s, size_t at) {
        size_t e = s.find('\n', at);
        return s.substr(at, e == std::string::npos ? std::string::npos : e - at);
    };
    return "first difference at byte " + std::to_string(i) + ": want \"" + lineAt(want, line_start) +
           "\", got \"" + (line_start <= got.size() ? lineAt(got, line_start) : "") + "\"";
}

// Runs `java -Xverify:all -cp <cp> <main>` and compares standard output (and the exit code).
void runJava(const std::string &name, const std::string &cp_args, const std::string &expected,
             int expected_exit = 0, const std::string &stderr_must_contain = "") {
    std::string err = cfg.out + "/" + name + ".stderr";
    std::string cmd = quote(cfg.java) + " -Xverify:all -XX:TieredStopAtLevel=1 -Dstdout.encoding=UTF-8 " + cp_args +
                      " 2>" + quote(err);
    RunResult r = run(cmd);
    std::string errtext = readFile(err);
    bool ok = r.exit_code == expected_exit && r.out == expected &&
              (stderr_must_contain.empty() || errtext.find(stderr_must_contain) != std::string::npos);
    std::string detail;
    if (!ok) {
        detail = "exit " + std::to_string(r.exit_code) + " (want " + std::to_string(expected_exit) + "); ";
        if (r.out != expected) {
            detail += firstDiff(expected, r.out) + "; ";
        }
        detail += "stderr: " + errtext.substr(0, 1500);
    }
    check(ok, "run " + name, detail);
}

void runClass(const std::string &cls, const std::string &expected, int expected_exit = 0,
              const std::string &stderr_must_contain = "") {
    runJava(cls, "-cp " + quote(classesDir()) + " " + cls, expected, expected_exit, stderr_must_contain);
}

// Runs javap -v -p -c on a class file; it must succeed, show major version 71 and contain each
// of `needles`.
void javap(const std::string &cls, const std::vector<std::string> &needles = {}) {
    std::string path = classesDir() + "/" + cls + ".class";
    std::string err = cfg.out + "/" + std::string(std::filesystem::path(cls).filename()) + ".javap.stderr";
    RunResult r = run(quote(cfg.javap) + " -v -p -c " + quote(path) + " 2>" + quote(err));
    std::ofstream(cfg.out + "/" + std::string(std::filesystem::path(cls).filename()) + ".javap") << r.out;
    std::string missing;
    if (r.out.find("major version: 71") == std::string::npos) {
        missing += " 'major version: 71'";
    }
    for (const std::string &n : needles) {
        if (r.out.find(n) == std::string::npos) {
            missing += " '" + n + "'";
        }
    }
    bool ok = r.exit_code == 0 && missing.empty() && readFile(err).find("Error") == std::string::npos;
    check(ok, "javap " + cls,
          "exit " + std::to_string(r.exit_code) + (missing.empty() ? "" : ", missing:" + missing) + " " +
              readFile(err).substr(0, 500));
}

// ========== Emission helpers ==========

constexpr const char *MainDesc = "([Ljava/lang/String;)V";
constexpr u16 PublicStatic = Acc::Public | Acc::Static;

const char *printDesc(JType t) {
    switch (t) {
    case JType::Int:
        return "(I)V";
    case JType::Long:
        return "(J)V";
    case JType::Float:
        return "(F)V";
    case JType::Double:
        return "(D)V";
    default:
        return "(Ljava/lang/Object;)V";
    }
}

/**
 * A method that prints values, collecting the output it should produce.
 */
struct Printer {
    CodeBuilder &cb;
    std::string expected;

    // Prints the value `push` leaves on the stack (of type t); expects `want`.
    void print(JType t, const std::function<void()> &push, const std::string &want) {
        cb.getStatic("java/lang/System", "out", "Ljava/io/PrintStream;");
        push();
        cb.invokeVirtual("java/io/PrintStream", "println", printDesc(t));
        expected += want + "\n";
    }
    void text(const std::string &s) {
        print(JType::Ref, [&] { cb.ldcString(s); }, s);
    }
};

// ========== T01: arithmetic, conversions, comparisons ==========

void testArith() {
    ClassWriter cw("T01Arith");
    cw.setSourceFile("T01Arith.elm");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    auto bin = [&](JType t, std::function<void()> a, std::function<void()> b, Op o, const std::string &want) {
        p.print(t, [&] { a(); b(); cb.op(o); }, want);
    };
    auto I = [&](i32 v) { return [&cb, v] { cb.iconst(v); }; };
    auto J = [&](i64 v) { return [&cb, v] { cb.lconst(v); }; };
    auto D = [&](double v) { return [&cb, v] { cb.dconst(v); }; };
    auto F = [&](float v) { return [&cb, v] { cb.fconst(v); }; };
    cb.op(Op::Nop);
    bin(JType::Int, I(7), I(5), Op::IAdd, "12");
    bin(JType::Int, I(7), I(5), Op::ISub, "2");
    bin(JType::Int, I(7), I(-5), Op::IMul, "-35");
    bin(JType::Int, I(-7), I(2), Op::IDiv, "-3");
    bin(JType::Int, I(-7), I(2), Op::IRem, "-1");
    p.print(JType::Int, [&] { cb.iconst(7); cb.op(Op::INeg); }, "-7");
    bin(JType::Int, I(1), I(33), Op::IShl, "2");
    bin(JType::Int, I(-16), I(2), Op::IShr, "-4");
    bin(JType::Int, I(-16), I(28), Op::IUShr, "15");
    bin(JType::Int, I(12), I(10), Op::IAnd, "8");
    bin(JType::Int, I(12), I(10), Op::IOr, "14");
    bin(JType::Int, I(12), I(10), Op::IXor, "6");
    bin(JType::Long, J(4000000000LL), J(5), Op::LAdd, "4000000005");
    bin(JType::Long, J(5), J(4000000000LL), Op::LSub, "-3999999995");
    bin(JType::Long, J(3000000000LL), J(3), Op::LMul, "9000000000");
    bin(JType::Long, J(-9), J(2), Op::LDiv, "-4");
    bin(JType::Long, J(-9), J(2), Op::LRem, "-1");
    p.print(JType::Long, [&] { cb.lconst(4000000000LL); cb.op(Op::LNeg); }, "-4000000000");
    bin(JType::Long, J(1), I(40), Op::LShl, "1099511627776");
    bin(JType::Long, J(-1024), I(3), Op::LShr, "-128");
    bin(JType::Long, J(-1), I(60), Op::LUShr, "15");
    bin(JType::Long, J(12), J(10), Op::LAnd, "8");
    bin(JType::Long, J(12), J(10), Op::LOr, "14");
    bin(JType::Long, J(12), J(10), Op::LXor, "6");
    bin(JType::Double, D(1.5), D(2.25), Op::DAdd, "3.75");
    bin(JType::Double, D(1.5), D(2.25), Op::DSub, "-0.75");
    bin(JType::Double, D(1.5), D(2.25), Op::DMul, "3.375");
    bin(JType::Double, D(1.0), D(4.0), Op::DDiv, "0.25");
    bin(JType::Double, D(7.5), D(2.0), Op::DRem, "1.5");
    p.print(JType::Double, [&] { cb.dconst(1.5); cb.op(Op::DNeg); }, "-1.5");
    bin(JType::Float, F(1.5f), F(2.25f), Op::FAdd, "3.75");
    bin(JType::Float, F(1.5f), F(2.25f), Op::FSub, "-0.75");
    bin(JType::Float, F(1.5f), F(2.25f), Op::FMul, "3.375");
    bin(JType::Float, F(1.0f), F(4.0f), Op::FDiv, "0.25");
    bin(JType::Float, F(7.5f), F(2.0f), Op::FRem, "1.5");
    p.print(JType::Float, [&] { cb.fconst(1.5f); cb.op(Op::FNeg); }, "-1.5");
    auto conv = [&](JType t, std::function<void()> a, Op o, const std::string &want) {
        p.print(t, [&] { a(); cb.op(o); }, want);
    };
    conv(JType::Long, I(-5), Op::I2L, "-5");
    conv(JType::Float, I(3), Op::I2F, "3.0");
    conv(JType::Double, I(7), Op::I2D, "7.0");
    conv(JType::Int, J(4294967297LL), Op::L2I, "1");
    conv(JType::Float, J(1LL << 24), Op::L2F, "1.6777216E7");
    conv(JType::Double, J(3), Op::L2D, "3.0");
    conv(JType::Int, F(3.75f), Op::F2I, "3");
    conv(JType::Long, F(-2.5f), Op::F2L, "-2");
    conv(JType::Double, F(0.5f), Op::F2D, "0.5");
    conv(JType::Int, D(1e10), Op::D2I, "2147483647");
    conv(JType::Long, D(-7.9), Op::D2L, "-7");
    conv(JType::Float, D(0.25), Op::D2F, "0.25");
    conv(JType::Int, I(200), Op::I2B, "-56");
    conv(JType::Int, I(65601), Op::I2C, "65");
    conv(JType::Int, I(40000), Op::I2S, "-25536");
    double nan = std::numeric_limits<double>::quiet_NaN();
    float fnan = std::numeric_limits<float>::quiet_NaN();
    bin(JType::Int, J(3), J(5), Op::LCmp, "-1");
    bin(JType::Int, F(fnan), F(1.0f), Op::FCmpL, "-1");
    bin(JType::Int, F(fnan), F(1.0f), Op::FCmpG, "1");
    bin(JType::Int, D(nan), D(1.0), Op::DCmpL, "-1");
    bin(JType::Int, D(nan), D(1.0), Op::DCmpG, "1");
    bin(JType::Int, D(2.0), D(1.0), Op::DCmpL, "1");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T01Arith", p.expected);
        javap("T01Arith", {"SourceFile: \"T01Arith.elm\"", "lcmp", "dcmpg", "i2c"});
    }
}

// ========== T02: constants and ldc / ldc_w / ldc2_w selection ==========

void testConstants() {
    ClassWriter cw("T02Consts");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    for (i32 v : {-1, 0, 5, 6, -128, 127, 128, -129, 32767, -32768, 32768, std::numeric_limits<i32>::min(),
                  std::numeric_limits<i32>::max()}) {
        p.print(JType::Int, [&] { cb.iconst(v); }, std::to_string(v));
    }
    for (i64 v : {i64(0), i64(1), i64(-1), i64(2), i64(32767), i64(-32768), i64(32768), i64(1) << 40,
                  std::numeric_limits<i64>::min()}) {
        p.print(JType::Long, [&] { cb.lconst(v); }, std::to_string(v));
    }
    p.print(JType::Float, [&] { cb.fconst(0.0f); }, "0.0");
    p.print(JType::Float, [&] { cb.fconst(1.0f); }, "1.0");
    p.print(JType::Float, [&] { cb.fconst(2.0f); }, "2.0");
    p.print(JType::Float, [&] { cb.fconst(-0.0f); }, "-0.0");
    p.print(JType::Float, [&] { cb.fconst(3.5f); }, "3.5");
    p.print(JType::Double, [&] { cb.dconst(0.0); }, "0.0");
    p.print(JType::Double, [&] { cb.dconst(1.0); }, "1.0");
    p.print(JType::Double, [&] { cb.dconst(-0.0); }, "-0.0");
    p.print(JType::Double, [&] { cb.dconst(2.5); }, "2.5");
    p.print(JType::Double, [&] { cb.dconst(1e300); }, "1.0E300");
    p.print(JType::Double, [&] { cb.dconst(std::numeric_limits<double>::quiet_NaN()); }, "NaN");
    p.print(JType::Ref, [&] { cb.aconstNull(); }, "null");
    p.text("hello");
    p.text("h\xC3\xA9llo \xF0\x9F\x98\x80"); // "héllo 😀"
    // "a\0b": modified UTF-8 encodes U+0000 as C0 80; Java sees three chars, the middle one 0.
    std::string nul("a\0b", 3);
    p.print(JType::Int, [&] { cb.ldcString(nul); cb.invokeVirtual("java/lang/String", "length", "()I"); }, "3");
    p.print(JType::Int, [&] {
        cb.ldcString(nul);
        cb.iconst(1);
        cb.invokeVirtual("java/lang/String", "charAt", "(I)C");
    }, "0");
    // A supplementary character is a surrogate pair: length 2, code point 0x1F600.
    p.print(JType::Int, [&] {
        cb.ldcString("\xF0\x9F\x98\x80");
        cb.invokeVirtual("java/lang/String", "length", "()I");
    }, "2");
    p.print(JType::Int, [&] {
        cb.ldcString("\xF0\x9F\x98\x80");
        cb.iconst(0);
        cb.invokeVirtual("java/lang/String", "codePointAt", "(I)I");
    }, "128512");
    p.print(JType::Ref, [&] {
        cb.ldcClass("java/lang/String");
        cb.invokeVirtual("java/lang/Class", "getName", "()Ljava/lang/String;");
    }, "java.lang.String");
    p.print(JType::Ref, [&] {
        cb.ldcClass("[J");
        cb.invokeVirtual("java/lang/Class", "getName", "()Ljava/lang/String;");
    }, "[J");
    p.print(JType::Ref, [&] { cb.ldcMethodType("([Ljava/lang/Object;)Ljava/lang/Object;"); }, "(Object[])Object");
    // Push the pool past index 255: later single-slot constants need ldc_w.
    for (int i = 0; i < 300; i++) {
        (void)cw.pool().utf8("filler" + std::to_string(i));
    }
    p.text("late string");
    p.print(JType::Int, [&] { cb.iconst(123456789); }, "123456789");
    p.print(JType::Float, [&] { cb.fconst(6.5f); }, "6.5");
    p.print(JType::Long, [&] { cb.lconst(987654321012LL); }, "987654321012");
    p.print(JType::Double, [&] { cb.dconst(-6.25); }, "-6.25");
    p.print(JType::Ref, [&] {
        cb.ldcClass("java/lang/Integer");
        cb.invokeVirtual("java/lang/Class", "getName", "()Ljava/lang/String;");
    }, "java.lang.Integer");
    p.print(JType::Ref, [&] { cb.ldcMethodType("(JD)I"); }, "(long,double)int");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T02Consts", p.expected);
        javap("T02Consts", {"ldc_w", "ldc2_w", "ldc           #", "iconst_m1", "bipush", "sipush",
                            "lconst_1", "fconst_2", "dconst_1", "aconst_null", "// MethodType"});
    }
}

// ========== T03: many typed locals, wide forms, uniform frames ==========

// static void locals(): 300 locals (int, long, double, reference, float, cycling) so longs and
// doubles sit beyond slot 255; a loop with branches makes frames listing all of them.
void buildLocals(ClassWriter &cw, const char *name, FrameEncoding enc, std::string &expected) {
    CodeBuilder cb(cw, PublicStatic, name, "()V", enc);
    Printer p{cb, ""};
    std::vector<Local> ls;
    for (int i = 0; i < 300; i++) {
        static const JType cycle[] = {JType::Int, JType::Long, JType::Double, JType::Ref, JType::Float};
        JType t = cycle[i % 5];
        ls.push_back(cb.newLocal(t, t == JType::Ref && i % 2 ? "java/lang/String" : "java/lang/Object"));
    }
    Local hi_int, hi_long, hi_double, hi_ref, hi_float;
    for (const Local &l : ls) {
        if (l.slot > 300) {
            if (!hi_int.valid() && l.type == JType::Int) hi_int = l;
            if (!hi_long.valid() && l.type == JType::Long) hi_long = l;
            if (!hi_double.valid() && l.type == JType::Double) hi_double = l;
            if (!hi_ref.valid() && l.type == JType::Ref) hi_ref = l;
            if (!hi_float.valid() && l.type == JType::Float) hi_float = l;
        }
    }
    Local lo_int = ls[0];   // slot 0
    Local lo_long = ls[1];  // slots 1-2
    Local mid_int = ls[5];  // a slot in 4..255
    // Default values from the prologue.
    p.print(JType::Long, [&] { cb.load(hi_long); }, "0");
    p.print(JType::Double, [&] { cb.load(hi_double); }, "0.0");
    p.print(JType::Ref, [&] { cb.load(hi_ref); }, "null");
    p.print(JType::Float, [&] { cb.load(hi_float); }, "0.0");
    // Stores and loads in every form.
    cb.lconst(1234567890123LL);
    cb.store(hi_long);
    p.print(JType::Long, [&] { cb.load(hi_long); }, "1234567890123");
    cb.dconst(-2.5);
    cb.store(hi_double);
    p.print(JType::Double, [&] { cb.load(hi_double); }, "-2.5");
    cb.ldcString("far ref");
    cb.store(hi_ref);
    p.print(JType::Ref, [&] { cb.load(hi_ref); }, "far ref");
    cb.fconst(0.5f);
    cb.store(hi_float);
    p.print(JType::Float, [&] { cb.load(hi_float); }, "0.5");
    cb.iconst(10);
    cb.store(hi_int);
    cb.iinc(hi_int, 5);          // wide iinc (slot)
    cb.iinc(hi_int, 1000);       // wide iinc (slot and delta)
    p.print(JType::Int, [&] { cb.load(hi_int); }, "1015");
    cb.iconst(1);
    cb.store(lo_int);
    cb.iinc(lo_int, 1000);       // wide iinc (delta)
    cb.iinc(lo_int, 100000);     // load/add/store fallback
    cb.iinc(lo_int, -1);         // plain iinc
    p.print(JType::Int, [&] { cb.load(lo_int); }, "101000");
    cb.lconst(7);
    cb.store(lo_long);
    cb.iconst(3);
    cb.store(mid_int);
    // Loop: for (mid = 3; mid != 0; mid--) { hi_long += lo_long; hi_double += 1.0 } with an
    // if/else inside, so frames at several labels (each listing all 300 locals).
    Label top = cb.newLabel(), done = cb.newLabel(), odd = cb.newLabel(), join = cb.newLabel();
    cb.bind(top);
    cb.load(mid_int);
    cb.ifZero(Cond::Eq, done);
    cb.load(hi_long);
    cb.load(lo_long);
    cb.op(Op::LAdd);
    cb.store(hi_long);
    cb.load(mid_int);
    cb.iconst(1);
    cb.op(Op::IAnd);
    cb.ifZero(Cond::Ne, odd);
    cb.load(hi_double);
    cb.dconst(1.0);
    cb.op(Op::DAdd);
    cb.store(hi_double);
    cb.goTo(join);
    cb.bind(odd);
    cb.load(hi_double);
    cb.dconst(10.0);
    cb.op(Op::DAdd);
    cb.store(hi_double);
    cb.bind(join);
    cb.iinc(mid_int, -1);
    cb.goTo(top);
    cb.bind(done);
    p.print(JType::Long, [&] { cb.load(hi_long); }, "1234567890144");
    p.print(JType::Double, [&] { cb.load(hi_double); }, "18.5");
    cb.returnValue();
    expected += p.expected;
    addTo(cw, cb);
}

void testLocals() {
    ClassWriter cw("T03Locals");
    std::string expected;
    buildLocals(cw, "compact", FrameEncoding::Compact, expected);
    buildLocals(cw, "full", FrameEncoding::Full, expected);
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    cb.invokeStatic("T03Locals", "compact", "()V");
    cb.invokeStatic("T03Locals", "full", "()V");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T03Locals", expected);
        // javap spells wide-prefixed instructions <op>_w.
        javap("T03Locals", {"lload_w", "dload_w", "astore_w", "fload_w", "iinc_w", "lload_1",
                            "frame_type = 255 /* full_frame */", "/* same */", "StackMapTable"});
    }
}

// ========== T04: branches, short and relaxed beyond 32 KB ==========

// static int conds(int x, int y, Object o, Object q): bit k set iff condition k holds. Every
// condition branches forward to a block after `filler` bytes of nops, which sets the bit and
// jumps back; with filler > 32 KB every branch is relaxed (inverted conditional + goto_w, and
// goto_w backwards), and a goto_w skips the (unreachable) filler.
void buildConds(ClassWriter &cw, const char *name, u32 filler) {
    CodeBuilder cb(cw, PublicStatic, name, "(IILjava/lang/Object;Ljava/lang/Object;)I");
    Local x = cb.param(0), y = cb.param(1), o = cb.param(2), q = cb.param(3);
    Local r = cb.newLocal(JType::Int);
    struct Test {
        std::function<void(Label)> branch;
        Label target, back;
    };
    std::vector<Test> tests;
    for (int c = 0; c < 6; c++) {
        tests.push_back({[&cb, x, c](Label l) {
                             cb.load(x);
                             cb.ifZero(static_cast<Cond>(c), l);
                         },
                         {}, {}});
    }
    for (int c = 0; c < 6; c++) {
        tests.push_back({[&cb, x, y, c](Label l) {
                             cb.load(x);
                             cb.load(y);
                             cb.ifICmp(static_cast<Cond>(c), l);
                         },
                         {}, {}});
    }
    tests.push_back({[&cb, o, q](Label l) { cb.load(o); cb.load(q); cb.ifACmp(Cond::Eq, l); }, {}, {}});
    tests.push_back({[&cb, o, q](Label l) { cb.load(o); cb.load(q); cb.ifACmp(Cond::Ne, l); }, {}, {}});
    tests.push_back({[&cb, o](Label l) { cb.load(o); cb.ifNull(l); }, {}, {}});
    tests.push_back({[&cb, o](Label l) { cb.load(o); cb.ifNonNull(l); }, {}, {}});
    for (Test &t : tests) {
        t.target = cb.newLabel();
        t.back = cb.newLabel();
        t.branch(t.target);
        cb.bind(t.back);
    }
    Label exit = cb.newLabel();
    cb.goTo(exit);
    for (u32 i = 0; i < filler; i++) {
        cb.op(Op::Nop); // Unreachable: the builder gives it a frame.
    }
    cb.iconst(0);
    cb.returnValue();
    cb.bind(exit);
    cb.load(r);
    cb.returnValue();
    for (size_t k = 0; k < tests.size(); k++) {
        cb.bind(tests[k].target);
        cb.load(r);
        cb.iconst(1 << k);
        cb.op(Op::IOr);
        cb.store(r);
        cb.goTo(tests[k].back);
    }
    addTo(cw, cb);
}

int condsExpected(int x, int y, bool same, bool o_null) {
    bool c[16] = {x == 0, x != 0, x < 0,  x >= 0, x > 0,  x <= 0, x == y,   x != y,
                  x < y,  x >= y, x > y,  x <= y, same,   !same,  o_null,   !o_null};
    int r = 0;
    for (int k = 0; k < 16; k++) {
        r |= c[k] ? 1 << k : 0;
    }
    return r;
}

void testBranches() {
    ClassWriter cw("T04Branch");
    buildConds(cw, "near", 0);
    buildConds(cw, "far", 33000);
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    struct In {
        int x, y;
        int o; // 0: null, 1: "a", 2: "b"
        int q;
    };
    for (In in : {In{0, 0, 0, 0}, In{-3, 5, 1, 1}, In{7, 7, 1, 2}, In{9, -2, 2, 0}}) {
        auto pushObj = [&](int k) {
            if (k == 0) {
                cb.aconstNull();
            } else {
                cb.ldcString(k == 1 ? "a" : "b");
            }
        };
        int want = condsExpected(in.x, in.y, in.o == in.q, in.o == 0);
        for (const char *m : {"near", "far"}) {
            p.print(JType::Int, [&] {
                cb.iconst(in.x);
                cb.iconst(in.y);
                pushObj(in.o);
                pushObj(in.q);
                cb.invokeStatic("T04Branch", m, "(IILjava/lang/Object;Ljava/lang/Object;)I");
            }, std::to_string(want));
        }
    }
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T04Branch", p.expected);
        javap("T04Branch", {"goto_w", "ifnonnull", "ifnull", "if_acmpne", "if_icmple",
                            "/* same_frame_extended */"});
    }
}

// ========== T05: tableswitch / lookupswitch padding ==========

// static int <name>(int): `nops` nops, then a switch over `keys` returning 100 + index, default -1.
void buildSwitch(ClassWriter &cw, const std::string &name, int nops, bool table, const std::vector<i32> &keys,
                 u32 gap = 0) {
    CodeBuilder cb(cw, PublicStatic, name, "(I)I");
    for (int i = 0; i < nops; i++) {
        cb.op(Op::Nop);
    }
    cb.load(cb.param(0));
    Label dflt = cb.newLabel();
    std::vector<Label> targets;
    for (size_t i = 0; i < keys.size(); i++) {
        targets.push_back(cb.newLabel());
    }
    if (table) {
        cb.tableSwitch(keys.front(), targets, dflt);
    } else {
        std::vector<std::pair<i32, Label>> cases;
        for (size_t i = keys.size(); i-- > 0;) { // Unsorted on purpose.
            cases.emplace_back(keys[i], targets[i]);
        }
        cb.lookupSwitch(cases, dflt);
    }
    for (u32 i = 0; i < gap; i++) {
        cb.op(Op::Nop);
    }
    if (gap) {
        cb.iconst(-2);
        cb.returnValue();
    }
    for (size_t i = 0; i < keys.size(); i++) {
        cb.bind(targets[i]);
        cb.iconst(100 + static_cast<i32>(i));
        cb.returnValue();
    }
    cb.bind(dflt);
    cb.iconst(-1);
    cb.returnValue();
    addTo(cw, cb);
}

// static int auto(int): intSwitch with the given keys.
void buildAutoSwitch(ClassWriter &cw, const std::string &name, const std::vector<i32> &keys) {
    CodeBuilder cb(cw, PublicStatic, name, "(I)I");
    Local r = cb.newLocal(JType::Int);
    Label join = cb.newLabel(), dflt = cb.newLabel();
    std::vector<std::pair<i32, Label>> cases;
    for (i32 k : keys) {
        cases.emplace_back(k, cb.newLabel());
    }
    cb.load(cb.param(0));
    cb.intSwitch(cases, dflt);
    for (size_t i = 0; i < cases.size(); i++) {
        cb.bind(cases[i].second);
        cb.iconst(100 + static_cast<i32>(i));
        cb.store(r);
        cb.goTo(join);
    }
    cb.bind(dflt);
    cb.iconst(-1);
    cb.store(r);
    cb.bind(join);
    cb.load(r);
    cb.returnValue();
    addTo(cw, cb);
}

void testSwitches() {
    ClassWriter cw("T05Switch");
    std::vector<i32> dense = {10, 11, 12, 13, 14};
    std::vector<i32> sparse = {-1000000, 3, 77, 1 << 30};
    std::vector<std::string> methods;
    for (int nops = 0; nops < 4; nops++) {
        buildSwitch(cw, "table" + std::to_string(nops), nops, true, dense);
        buildSwitch(cw, "lookup" + std::to_string(nops), nops, false, sparse);
    }
    buildSwitch(cw, "tableFar", 1, true, dense, 33000);
    buildSwitch(cw, "lookupFar", 2, false, sparse, 33000);
    buildAutoSwitch(cw, "autoDense", {1, 2, 3, 5});
    buildAutoSwitch(cw, "autoSparse", {1, 1000, 100000});
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    auto call = [&](const std::string &m, i32 arg, i32 want) {
        p.print(JType::Int, [&] {
            cb.iconst(arg);
            cb.invokeStatic("T05Switch", m, "(I)I");
        }, std::to_string(want));
    };
    for (int nops = 0; nops < 4; nops++) {
        for (i32 a : {9, 10, 12, 14, 15}) {
            call("table" + std::to_string(nops), a, a >= 10 && a <= 14 ? 100 + (a - 10) : -1);
        }
        call("lookup" + std::to_string(nops), -1000000, 100);
        call("lookup" + std::to_string(nops), 3, 101);
        call("lookup" + std::to_string(nops), 77, 102);
        call("lookup" + std::to_string(nops), 1 << 30, 103);
        call("lookup" + std::to_string(nops), 4, -1);
    }
    call("tableFar", 13, 103);
    call("tableFar", 99, -1);
    call("lookupFar", 77, 102);
    call("lookupFar", 78, -1);
    for (i32 a : {0, 1, 2, 3, 4, 5}) {
        call("autoDense", a, a == 1 ? 100 : a == 2 ? 101 : a == 3 ? 102 : a == 5 ? 103 : -1);
    }
    for (i32 a : {1, 1000, 100000, 7}) {
        call("autoSparse", a, a == 1 ? 100 : a == 1000 ? 101 : a == 100000 ? 102 : -1);
    }
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T05Switch", p.expected);
        javap("T05Switch", {"tableswitch   { // 10 to 14", "lookupswitch  { // 4", "tableswitch   { // 1 to 5",
                            "lookupswitch  { // 3"});
    }
}

// ========== T06: MethodHandle constant + invokeExact ==========

void testMethodHandle() {
    ClassWriter cw("T06Handle");
    {
        // static Object pick(Object[] a) { return a[1]; }
        CodeBuilder cb(cw, Acc::Private | Acc::Static, "pick", "([Ljava/lang/Object;)Ljava/lang/Object;");
        cb.load(cb.param(0));
        cb.iconst(1);
        cb.op(Op::AALoad);
        cb.returnValue();
        addTo(cw, cb);
    }
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    Local mh = cb.newLocal(JType::Ref, "java/lang/invoke/MethodHandle");
    cb.ldcMethodHandle(RefKind::InvokeStatic, "T06Handle", "pick", "([Ljava/lang/Object;)Ljava/lang/Object;");
    cb.store(mh);
    p.print(JType::Ref, [&] {
        cb.load(mh);
        cb.iconst(2);
        cb.anewarray("java/lang/Object");
        cb.dup();
        cb.iconst(0);
        cb.ldcString("x");
        cb.op(Op::AAStore);
        cb.dup();
        cb.iconst(1);
        cb.ldcString("y");
        cb.op(Op::AAStore);
        cb.invokeVirtual("java/lang/invoke/MethodHandle", "invokeExact", "([Ljava/lang/Object;)Ljava/lang/Object;");
    }, "y");
    p.print(JType::Ref, [&] {
        cb.load(mh);
        cb.invokeVirtual("java/lang/invoke/MethodHandle", "type", "()Ljava/lang/invoke/MethodType;");
    }, "(Object[])Object");
    // A virtual handle to String.length, through invoke (adapting the receiver type).
    p.print(JType::Int, [&] {
        cb.ldcMethodHandle(RefKind::InvokeVirtual, "java/lang/String", "length", "()I");
        cb.ldcString("four");
        cb.invokeVirtual("java/lang/invoke/MethodHandle", "invokeExact", "(Ljava/lang/String;)I");
    }, "4");
    // A static-field getter handle.
    p.print(JType::Ref, [&] {
        cb.ldcMethodHandle(RefKind::GetStatic, "java/lang/Boolean", "TRUE", "Ljava/lang/Boolean;");
        cb.invokeVirtual("java/lang/invoke/MethodHandle", "invokeExact", "()Ljava/lang/Boolean;");
    }, "true");
    // An interface method handle: CharSequence.length.
    p.print(JType::Int, [&] {
        cb.ldcMethodHandle(RefKind::InvokeInterface, "java/lang/CharSequence", "length", "()I");
        cb.ldcString("seven!!");
        cb.invokeVirtual("java/lang/invoke/MethodHandle", "invoke", "(Ljava/lang/String;)I");
    }, "7");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T06Handle", p.expected);
        javap("T06Handle", {"REF_invokeStatic T06Handle.pick:([Ljava/lang/Object;)Ljava/lang/Object;",
                            "invokevirtual", "MethodHandle.invokeExact:([Ljava/lang/Object;)Ljava/lang/Object;",
                            "REF_invokeInterface", "REF_getStatic"});
    }
}

// ========== T07: static fields and <clinit> ==========

void testStatics() {
    ClassWriter cw("T07Static");
    check(cw.addField(Acc::Private | Acc::Static, "counter", "J").ok(), "addField counter");
    check(cw.addField(Acc::Public | Acc::Static, "cache", "Ljava/lang/Object;").ok(), "addField cache");
    check(cw.addField(Acc::Static | Acc::Volatile, "ratio", "D").ok(), "addField ratio");
    check(cw.addField(Acc::Static, "flag", "Z").ok(), "addField flag");
    Status dup = cw.addField(Acc::Static, "flag", "Z");
    check(!dup.ok() && dup.error().message.find("duplicate field flag Z") != std::string::npos,
          "duplicate field is an error", dup.ok() ? "" : dup.error().message);
    {
        CodeBuilder cb(cw, Acc::Static, "<clinit>", "()V");
        cb.lconst(40);
        cb.putStatic("T07Static", "counter", "J");
        cb.ldcString("init");
        cb.putStatic("T07Static", "cache", "Ljava/lang/Object;");
        cb.returnValue();
        addTo(cw, cb);
    }
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    cb.getStatic("T07Static", "counter", "J");
    cb.lconst(2);
    cb.op(Op::LAdd);
    cb.putStatic("T07Static", "counter", "J");
    p.print(JType::Long, [&] { cb.getStatic("T07Static", "counter", "J"); }, "42");
    p.print(JType::Ref, [&] { cb.getStatic("T07Static", "cache", "Ljava/lang/Object;"); }, "init");
    cb.dconst(0.5);
    cb.putStatic("T07Static", "ratio", "D");
    p.print(JType::Double, [&] { cb.getStatic("T07Static", "ratio", "D"); }, "0.5");
    cb.iconst(1);
    cb.putStatic("T07Static", "flag", "Z");
    p.print(JType::Int, [&] { cb.getStatic("T07Static", "flag", "Z"); }, "1");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T07Static", p.expected);
        javap("T07Static", {"putstatic", "getstatic", "static {}", "private static long counter"});
    }
}

// ========== T08: objects, constructors, invokespecial, stack shuffles ==========

void testObjects() {
    ClassWriter cw("T08Objects", "java/lang/Object", Acc::Public | Acc::Super);
    cw.addInterface("java/lang/Runnable");
    check(cw.addField(Acc::Private | Acc::Final, "value", "J").ok(), "addField value");
    {
        // T08Objects(long v) { super(); value = v < 0 ? 0 : v; }  -- frames with `this` initialised.
        CodeBuilder cb(cw, Acc::Public, "<init>", "(J)V");
        Local v = cb.param(0);
        Local t = cb.newLocal(JType::Long);
        cb.load(cb.thisLocal());
        cb.invokeSpecial("java/lang/Object", "<init>", "()V");
        Label neg = cb.newLabel(), join = cb.newLabel();
        cb.load(v);
        cb.lconst(0);
        cb.op(Op::LCmp);
        cb.ifZero(Cond::Lt, neg);
        cb.load(v);
        cb.store(t);
        cb.goTo(join);
        cb.bind(neg);
        cb.lconst(0);
        cb.store(t);
        cb.bind(join);
        cb.load(cb.thisLocal());
        cb.load(t);
        cb.putField("T08Objects", "value", "J");
        cb.returnValue();
        addTo(cw, cb);
    }
    {
        // T08Objects(int k): a branch *before* super(): the frame has uninitializedThis.
        CodeBuilder cb(cw, Acc::Public, "<init>", "(I)V");
        Local w = cb.newLocal(JType::Long);
        Label skip = cb.newLabel();
        cb.load(cb.param(0));
        cb.ifZero(Cond::Eq, skip);
        cb.lconst(5);
        cb.store(w);
        cb.bind(skip);
        cb.load(cb.thisLocal());
        cb.load(w);
        cb.putField("T08Objects", "value", "J"); // Own field before super(): allowed.
        cb.load(cb.thisLocal());
        cb.invokeSpecial("java/lang/Object", "<init>", "()V");
        cb.returnValue();
        addTo(cw, cb);
    }
    {
        CodeBuilder cb(cw, Acc::Public, "get", "()J");
        cb.load(cb.thisLocal());
        cb.getField("T08Objects", "value", "J");
        cb.returnValue();
        addTo(cw, cb);
    }
    {
        CodeBuilder cb(cw, Acc::Public, "twice", "()J");
        cb.load(cb.thisLocal());
        cb.invokeVirtual("T08Objects", "get", "()J");
        cb.dup2();
        cb.op(Op::LAdd);
        cb.returnValue();
        addTo(cw, cb);
    }
    {
        CodeBuilder cb(cw, Acc::Public, "run", "()V");
        cb.getStatic("java/lang/System", "out", "Ljava/io/PrintStream;");
        cb.ldcString("run");
        cb.invokeVirtual("java/io/PrintStream", "println", "(Ljava/lang/String;)V");
        cb.returnValue();
        addTo(cw, cb);
    }
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    auto make = [&](std::function<void()> args, const char *desc) {
        cb.newObject("T08Objects");
        cb.dup();
        args();
        cb.invokeSpecial("T08Objects", "<init>", desc);
    };
    p.print(JType::Long, [&] {
        make([&] { cb.lconst(21); }, "(J)V");
        cb.invokeVirtual("T08Objects", "twice", "()J");
    }, "42");
    p.print(JType::Long, [&] {
        make([&] { cb.lconst(-9); }, "(J)V");
        cb.invokeVirtual("T08Objects", "get", "()J");
    }, "0");
    p.print(JType::Long, [&] {
        make([&] { cb.iconst(1); }, "(I)V");
        cb.invokeVirtual("T08Objects", "get", "()J");
    }, "5");
    p.print(JType::Long, [&] {
        make([&] { cb.iconst(0); }, "(I)V");
        cb.invokeVirtual("T08Objects", "get", "()J");
    }, "0");
    make([&] { cb.lconst(1); }, "(J)V");
    cb.invokeInterface("java/lang/Runnable", "run", "()V");
    p.expected += "run\n";
    p.print(JType::Ref, [&] {
        cb.newObject("java/lang/StringBuilder");
        cb.dup();
        cb.invokeSpecial("java/lang/StringBuilder", "<init>", "()V");
        cb.ldcString("a");
        cb.invokeVirtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
        cb.iconst(7);
        cb.invokeVirtual("java/lang/StringBuilder", "append", "(I)Ljava/lang/StringBuilder;");
        cb.invokeVirtual("java/lang/StringBuilder", "toString", "()Ljava/lang/String;");
    }, "a7");
    p.print(JType::Int, [&] { cb.ldcString("s"); cb.instanceOf("java/lang/String"); }, "1");
    p.print(JType::Int, [&] { cb.ldcString("s"); cb.instanceOf("java/lang/Integer"); }, "0");
    p.print(JType::Int, [&] {
        cb.ldcString("four");
        cb.checkcast("java/lang/CharSequence");
        cb.invokeInterface("java/lang/CharSequence", "length", "()I");
    }, "4");
    p.print(JType::Int, [&] { cb.iconst(3); cb.iconst(4); cb.swap(); cb.op(Op::ISub); }, "1");
    p.print(JType::Long, [&] { cb.lconst(5); cb.dup2(); cb.op(Op::LAdd); }, "10");
    p.print(JType::Int, [&] {
        cb.iconst(3); cb.iconst(4); cb.dup2();  // 3 4 3 4
        cb.op(Op::IAdd); cb.op(Op::IAdd); cb.op(Op::IAdd);
    }, "14");
    p.print(JType::Int, [&] {
        cb.iconst(2); cb.iconst(10); cb.dupX1(); // 10 2 10
        cb.op(Op::ISub); cb.op(Op::IAdd);        // 10 + (2 - 10)
    }, "2");
    p.print(JType::Int, [&] {
        cb.iconst(1); cb.iconst(2); cb.pop2(); cb.lconst(7); cb.pop2(); cb.iconst(5); cb.pop(); cb.iconst(9);
    }, "9");
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T08Objects", p.expected);
        javap("T08Objects", {"invokespecial", "invokeinterface", "putfield", "getfield", "new           #",
                             "locals = [ this, int, long ]" /* uninitializedThis */, "dup2", "dup_x1", "swap", "instanceof", "checkcast",
                             "implements java.lang.Runnable"});
    }
}

// ========== T09: arrays ==========

void testArrays() {
    ClassWriter cw("T09Arrays");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    Local objs = cb.newLocal(JType::Ref, "[Ljava/lang/Object;");
    Local longs = cb.newLocal(JType::Ref, "[J");
    Local arr = cb.newLocal(JType::Ref);
    cb.iconst(3);
    cb.anewarray("java/lang/Object");
    cb.store(objs);
    cb.load(objs);
    cb.iconst(2);
    cb.ldcString("third");
    cb.op(Op::AAStore);
    p.print(JType::Ref, [&] { cb.load(objs); cb.iconst(2); cb.op(Op::AALoad); }, "third");
    p.print(JType::Ref, [&] { cb.load(objs); cb.iconst(0); cb.op(Op::AALoad); }, "null");
    p.print(JType::Int, [&] { cb.load(objs); cb.op(Op::ArrayLength); }, "3");
    cb.iconst(4);
    cb.newArray(ArrayElem::Long);
    cb.store(longs);
    cb.load(longs);
    cb.iconst(3);
    cb.lconst(99);
    cb.op(Op::LAStore);
    p.print(JType::Long, [&] { cb.load(longs); cb.iconst(3); cb.op(Op::LALoad); }, "99");
    p.print(JType::Long, [&] { cb.load(longs); cb.iconst(0); cb.op(Op::LALoad); }, "0");
    p.print(JType::Int, [&] { cb.load(longs); cb.op(Op::ArrayLength); }, "4");
    struct Prim {
        ArrayElem elem;
        Op store, load;
        JType t;
        std::function<void()> value;
        std::string want;
    };
    std::vector<Prim> prims = {
        {ArrayElem::Int, Op::IAStore, Op::IALoad, JType::Int, [&] { cb.iconst(-77); }, "-77"},
        {ArrayElem::Double, Op::DAStore, Op::DALoad, JType::Double, [&] { cb.dconst(0.125); }, "0.125"},
        {ArrayElem::Float, Op::FAStore, Op::FALoad, JType::Float, [&] { cb.fconst(2.0f); }, "2.0"},
        {ArrayElem::Byte, Op::BAStore, Op::BALoad, JType::Int, [&] { cb.iconst(300); }, "44"},
        {ArrayElem::Boolean, Op::BAStore, Op::BALoad, JType::Int, [&] { cb.iconst(1); }, "1"},
        {ArrayElem::Char, Op::CAStore, Op::CALoad, JType::Int, [&] { cb.iconst(-1); }, "65535"},
        {ArrayElem::Short, Op::SAStore, Op::SALoad, JType::Int, [&] { cb.iconst(70000); }, "4464"},
    };
    for (Prim &pr : prims) {
        cb.iconst(2);
        cb.newArray(pr.elem);
        cb.store(arr);
        cb.load(arr);
        cb.checkcast(pr.elem == ArrayElem::Int ? "[I" : pr.elem == ArrayElem::Double ? "[D" :
                     pr.elem == ArrayElem::Float ? "[F" : pr.elem == ArrayElem::Byte ? "[B" :
                     pr.elem == ArrayElem::Boolean ? "[Z" : pr.elem == ArrayElem::Char ? "[C" : "[S");
        cb.iconst(1);
        pr.value();
        cb.op(pr.store);
        p.print(pr.t, [&] {
            cb.load(arr);
            cb.iconst(1);
            cb.op(pr.load);
        }, pr.want);
    }
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T09Arrays", p.expected);
        javap("T09Arrays", {"anewarray", "newarray       long", "aastore", "aaload", "lastore", "laload",
                            "arraylength", "castore", "sastore", "bastore"});
    }
}

// ========== T10: athrow ==========

void testThrow() {
    ClassWriter cw("T10Throw");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    p.text("before");
    Label ok = cb.newLabel();
    cb.load(cb.param(0));
    cb.op(Op::ArrayLength);
    cb.ifZero(Cond::Ne, ok);
    cb.newObject("java/lang/RuntimeException");
    cb.dup();
    cb.ldcString("boom");
    cb.invokeSpecial("java/lang/RuntimeException", "<init>", "(Ljava/lang/String;)V");
    cb.athrow();
    cb.bind(ok);
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T10Throw", p.expected, 1, "java.lang.RuntimeException: boom");
        javap("T10Throw", {"athrow"});
    }
}

// ========== T11: loops ==========

void testLoops() {
    ClassWriter cw("T11Loops");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Printer p{cb, ""};
    // sum = 0; for (i = 1; i <= 100; i++) sum += i;   (int)
    Local i = cb.newLocal(JType::Int), sum = cb.newLocal(JType::Int);
    Label top = cb.newLabel(), done = cb.newLabel();
    cb.iconst(1);
    cb.store(i);
    cb.bind(top);
    cb.load(i);
    cb.iconst(100);
    cb.ifICmp(Cond::Gt, done);
    cb.load(sum);
    cb.load(i);
    cb.op(Op::IAdd);
    cb.store(sum);
    cb.iinc(i, 1);
    cb.goTo(top);
    cb.bind(done);
    p.print(JType::Int, [&] { cb.load(sum); }, "5050");
    // fact = 1; n = 20; while (n > 0) { fact *= n; n--; }   (long)
    Local n = cb.newLocal(JType::Long), fact = cb.newLocal(JType::Long);
    Label top2 = cb.newLabel(), done2 = cb.newLabel();
    cb.lconst(1);
    cb.store(fact);
    cb.lconst(20);
    cb.store(n);
    cb.bind(top2);
    cb.load(n);
    cb.lconst(0);
    cb.op(Op::LCmp);
    cb.ifZero(Cond::Le, done2);
    cb.load(fact);
    cb.load(n);
    cb.op(Op::LMul);
    cb.store(fact);
    cb.load(n);
    cb.lconst(1);
    cb.op(Op::LSub);
    cb.store(n);
    cb.goTo(top2);
    cb.bind(done2);
    p.print(JType::Long, [&] { cb.load(fact); }, "2432902008176640000");
    // A loop whose head is the first instruction of a method with no declared locals: the frame
    // there needs the leading nop.
    cb.invokeStatic("T11Loops", "countdown", "()V");
    p.expected += "3\n2\n1\n";
    p.print(JType::Int, [&] { cb.iconst(3); cb.invokeStatic("T11Loops", "back", "(I)I"); }, "30");
    cb.returnValue();
    addTo(cw, cb);
    {
        // static void countdown() { top: k = K--; print k; if (k > 1) goto top; } with K a static.
        check(cw.addField(Acc::Static, "K", "I").ok(), "addField K");
        CodeBuilder c2(cw, Acc::Static, "<clinit>", "()V");
        c2.iconst(3);
        c2.putStatic("T11Loops", "K", "I");
        c2.returnValue();
        addTo(cw, c2);
        CodeBuilder c3(cw, Acc::Static, "countdown", "()V");
        Label head = c3.newLabel();
        c3.bind(head);
        c3.getStatic("java/lang/System", "out", "Ljava/io/PrintStream;");
        c3.getStatic("T11Loops", "K", "I");
        c3.invokeVirtual("java/io/PrintStream", "println", "(I)V");
        c3.getStatic("T11Loops", "K", "I");
        c3.iconst(1);
        c3.op(Op::ISub);
        c3.dup();
        c3.putStatic("T11Loops", "K", "I");
        c3.ifZero(Cond::Gt, head);
        c3.returnValue();
        addTo(cw, c3);
    }
    {
        // static int back(int k): label B is bound in unreachable code before anything refers
        // to it; a later backward branch targets it. r = 10 * k.
        CodeBuilder c4(cw, Acc::Static, "back", "(I)I");
        Local k = c4.param(0), r = c4.newLocal(JType::Int);
        Label a = c4.newLabel(), b = c4.newLabel();
        c4.goTo(a);
        c4.bind(b);
        c4.iinc(r, 10);
        c4.iinc(k, -1);
        c4.bind(a);
        c4.load(k);
        c4.ifZero(Cond::Ne, b);
        c4.load(r);
        c4.returnValue();
        addTo(cw, c4);
    }
    if (save(cw)) {
        runClass("T11Loops", p.expected);
        javap("T11Loops", {"if_icmpgt", "ifle", "0: nop"});
    }
}

// ========== The harness detects verifier failures ==========

// A Ref local declared java/lang/String holding an Integer is well-formed but ill-typed at the
// frame; -Xverify:all must reject it, which shows the runs above really are verified.
void testVerifierRejects() {
    ClassWriter cw("T12BadFrame");
    CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
    Local s = cb.newLocal(JType::Ref, "java/lang/String");
    Label l = cb.newLabel();
    cb.iconst(1);
    cb.invokeStatic("java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;");
    cb.store(s);
    cb.goTo(l);
    cb.bind(l);
    cb.returnValue();
    if (addTo(cw, cb) && save(cw)) {
        runClass("T12BadFrame", "", 1, "java.lang.VerifyError");
    }
}

// ========== Jars ==========

const std::string LongPkg = "eco/test/jar/a_rather_long_package_name_that_forces_manifest_line_wrapping";

void buildJarClasses(JarWriter &jar) {
    {
        ClassWriter cw("eco/test/jar/util/Helper");
        CodeBuilder cb(cw, PublicStatic, "greet", "()Ljava/lang/String;");
        cb.ldcString("hello from a jar");
        cb.returnValue();
        addTo(cw, cb);
        auto bytes = cw.finish();
        check(bytes.ok() && jar.addClass(cw.thisClass(), *bytes).ok(), "jar: add Helper");
    }
    {
        ClassWriter cw(LongPkg + "/Main");
        CodeBuilder cb(cw, PublicStatic, "main", MainDesc);
        cb.getStatic("java/lang/System", "out", "Ljava/io/PrintStream;");
        cb.invokeStatic("eco/test/jar/util/Helper", "greet", "()Ljava/lang/String;");
        cb.invokeVirtual("java/io/PrintStream", "println", "(Ljava/lang/String;)V");
        cb.returnValue();
        addTo(cw, cb);
        auto bytes = cw.finish();
        check(bytes.ok() && jar.addClass(cw.thisClass(), *bytes).ok(), "jar: add Main");
    }
    check(jar.addEntry("eco/test/jar/data.txt", {'d', 'a', 't', 'a', '\n'}).ok(), "jar: add resource");
    check(jar.addEntry("eco/test/jar/empty", {}).ok(), "jar: add empty resource");
    jar.setMainClass(LongPkg + "/Main");
}

void testJars() {
    // CRC known answer.
    const char *kat = "123456789";
    check(crc32(reinterpret_cast<const u8 *>(kat), 9) == 0xCBF43926u, "crc32 known answer");
    u32 part = crc32(reinterpret_cast<const u8 *>(kat), 4);
    check(crc32(reinterpret_cast<const u8 *>(kat) + 4, 5, part) == 0xCBF43926u, "crc32 incremental");

    JarWriter a, b;
    buildJarClasses(a);
    buildJarClasses(b);
    auto ja = a.build();
    auto jb = b.build();
    check(ja.ok() && jb.ok() && *ja == *jb, "jar: identical inputs give identical bytes");
    std::string man = a.manifest();
    bool wrapped = man.find("\r\n ") != std::string::npos;
    bool short_lines = true;
    for (size_t s = 0, e; (e = man.find("\r\n", s)) != std::string::npos; s = e + 2) {
        short_lines = short_lines && e - s <= 72;
    }
    check(man.rfind("Manifest-Version: 1.0\r\n", 0) == 0 && wrapped && short_lines &&
              man.size() >= 4 && man.substr(man.size() - 4) == "\r\n\r\n",
          "jar: manifest format (first line, 72-byte wrapping, CRLF, blank last line)", man);

    std::string jar_path = cfg.out + "/test.jar";
    Status ws = a.writeFile(jar_path);
    check(ws.ok(), "jar: writeFile", ws.ok() ? "" : ws.error().message);
    std::string main_dotted = LongPkg + "/Main";
    for (char &c : main_dotted) {
        if (c == '/') {
            c = '.';
        }
    }
    runJava("jar-cp", "-cp " + quote(jar_path) + " " + main_dotted, "hello from a jar\n");
    runJava("jar-jar", "-jar " + quote(jar_path), "hello from a jar\n");

    std::string dir = cfg.out + "/jar-dir";
    Status ds = a.writeToDirectory(dir);
    check(ds.ok(), "jar: writeToDirectory", ds.ok() ? "" : ds.error().message);
    runJava("dir-cp", "-cp " + quote(dir) + " " + main_dotted, "hello from a jar\n");

    // JarInputStream checks each STORED entry's CRC and size.
    std::string zc = cfg.out + "/zipcheck";
    RunResult jc = run(quote(cfg.javac) + " -d " + quote(zc) + " " + quote(cfg.src + "/ZipCheck.java") + " 2>&1");
    check(jc.exit_code == 0, "javac ZipCheck", jc.out);
    if (jc.exit_code == 0) {
        auto crcOf = [](const std::string &s) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%x", crc32(reinterpret_cast<const u8 *>(s.data()), s.size()));
            return std::string(buf);
        };
        std::string want = "Main-Class: " + main_dotted + "\n";
        // Entries in name order (ASCII): data.txt, empty, Main.class (long package), util/Helper.
        std::vector<std::pair<std::string, std::string>> listed;
        RunResult lr = run("cd " + quote(dir) + " && find . -type f ! -path ./META-INF/MANIFEST.MF | LC_ALL=C sort");
        std::istringstream ls(lr.out);
        for (std::string line; std::getline(ls, line);) {
            std::string name = line.substr(2);
            std::string data = readFile(dir + "/" + name);
            want += name + " " + std::to_string(data.size()) + " " + crcOf(data) + "\n";
        }
        runJava("zipcheck", "-cp " + quote(zc) + " ZipCheck " + quote(jar_path), want);
    }

    // Errors.
    JarWriter e;
    check(!e.addEntry("/abs", {}).ok(), "jar: absolute path rejected");
    check(!e.addEntry("a/../b", {}).ok(), "jar: '..' rejected");
    check(!e.addEntry("a//b", {}).ok(), "jar: empty segment rejected");
    check(!e.addEntry("META-INF/MANIFEST.MF", {}).ok(), "jar: explicit manifest rejected");
    check(e.addEntry("x", {}).ok() && !e.addEntry("x", {}).ok(), "jar: duplicate rejected");
    // No ZIP64: the entry limit is an error naming it (a program of many closure classes; the
    // compiler's jar has about 20,000 entries).
    JarWriter many;
    bool all_ok = true;
    for (int i = 0; i < 65534; ++i) { // With the manifest: 65,535 entries.
        all_ok = all_ok && many.addEntry("e" + std::to_string(i), {}).ok();
    }
    Status over = many.addEntry("one-more", {});
    check(all_ok && !over.ok() && over.error().message.find("ZIP64") != std::string::npos,
          "jar: more than 65535 entries rejected, naming ZIP64");
}

// ========== Negative tests (no JVM) ==========

bool contains(const std::string &s, const std::string &needle) { return s.find(needle) != std::string::npos; }

void expectError(const std::string &name, const std::optional<Error> &err, const std::vector<std::string> &needles) {
    bool ok = err.has_value();
    for (const auto &n : needles) {
        ok = ok && contains(err->message, n);
    }
    check(ok, name, err ? "message: " + err->message : "no error");
}

template <typename T>
std::optional<Error> errorOf(const Result<T> &r) {
    return r.ok() ? std::nullopt : std::optional<Error>(r.error());
}

void testNegative() {
    {
        // Constant-pool overflow: sticky, reported by finish, and by a builder that needs a constant.
        ClassWriter cw("NegPool");
        u16 last = 0;
        for (int i = 0; i < 70000; i++) {
            u16 idx = cw.pool().utf8("u" + std::to_string(i));
            if (idx != 0) {
                last = idx;
            }
        }
        check(last == 65534 && cw.pool().hasError(), "pool fills exactly indices 1..65534",
              "last index " + std::to_string(last));
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        cb.ldcString("one more");
        cb.returnValue();
        expectError("ldc after pool overflow is a builder error", errorOf(cb.finish()),
                    {"NegPool.f()V", "constant pool overflow"});
        expectError("pool overflow reported by ClassWriter::finish", errorOf(cw.finish()),
                    {"class NegPool", "constant pool overflow", "65534"});
    }
    {
        // A Long needs two slots: at 65533 used it does not fit.
        ClassWriter cw("NegPool2");
        while (cw.pool().slotsUsed() < 65533) {
            (void)cw.pool().integer(static_cast<i32>(cw.pool().slotsUsed()) + 1000000);
        }
        check(cw.pool().longConst(5) == 0 && cw.pool().hasError(), "two-slot constant does not fit the last index");
    }
    {
        ClassWriter cw("NegBig");
        CodeBuilder cb(cw, PublicStatic, "big", "()V");
        for (int i = 0; i < 70000; i++) {
            cb.op(Op::Nop);
        }
        cb.returnValue();
        expectError("method over 65535 bytes", errorOf(cb.finish()), {"NegBig.big()V", "code is 70001 bytes", "65535"});
    }
    {
        // Relaxation pushes a method just under the limit over it.
        ClassWriter cw("NegRelax");
        CodeBuilder cb(cw, PublicStatic, "edge", "(I)V");
        Label end = cb.newLabel();
        for (int i = 0; i < 4; i++) {
            cb.load(cb.param(0));
            cb.ifZero(Cond::Eq, end);
        }
        for (int i = 0; i < 65535 - 4 * 4 - 1 - 2; i++) {
            cb.op(Op::Nop);
        }
        cb.bind(end);
        cb.returnValue();
        expectError("relaxed branches over the limit", errorOf(cb.finish()), {"NegRelax.edge(I)V", "65535"});
    }
    {
        ClassWriter cw("NegStack");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        Label l = cb.newLabel();
        cb.iconst(1);
        cb.bind(l);
        expectError("non-empty stack at a label", cb.error(), {"NegStack.f()V", "operand stack not empty", "label"});
    }
    {
        ClassWriter cw("NegBranch");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        Label l = cb.newLabel();
        cb.iconst(1);
        cb.iconst(2);
        cb.ifZero(Cond::Eq, l);
        expectError("non-empty stack at a branch", cb.error(), {"operand stack not empty", "branch"});
    }
    {
        ClassWriter cw("NegType");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        cb.iconst(1);
        cb.op(Op::LNeg);
        expectError("type mismatch", cb.error(), {"NegType.f()V", "(lneg)", "expected long", "found int"});
    }
    {
        ClassWriter cw("NegStore");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        Local d = cb.newLocal(JType::Double);
        cb.lconst(1);
        cb.store(d);
        expectError("store of the wrong type", cb.error(), {"dstore", "expected double", "found long"});
    }
    {
        ClassWriter cw("NegLabel");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        Label l = cb.newLabel();
        cb.goTo(l);
        expectError("unbound label", errorOf(cb.finish()), {"never bound"});
    }
    {
        ClassWriter cw("NegFall");
        CodeBuilder cb(cw, PublicStatic, "f", "()V");
        cb.op(Op::Nop);
        expectError("falling off the end", errorOf(cb.finish()), {"falls off the end"});
    }
    {
        ClassWriter cw("NegSwitch");
        CodeBuilder cb(cw, PublicStatic, "f", "(I)V");
        Label a = cb.newLabel();
        cb.load(cb.param(0));
        cb.lookupSwitch({{1, a}, {1, a}}, a);
        expectError("duplicate lookupswitch key", cb.error(), {"duplicate key 1"});
    }
    {
        ClassWriter cw("NegInit");
        CodeBuilder cb(cw, Acc::Public, "<init>", "()V");
        cb.returnValue();
        expectError("<init> returning before super()", cb.error(), {"before calling a super"});
        CodeBuilder c2(cw, PublicStatic, "g", "()V");
        c2.ldcString("x");
        c2.invokeSpecial("java/lang/Object", "<init>", "()V");
        expectError("<init> on an initialised object", c2.error(), {"not an uninitialised object"});
    }
    {
        ClassWriter cw("NegUtf8");
        (void)cw.pool().utf8(std::string(70000, 'a'));
        expectError("Utf8 constant over 65535 bytes", cw.pool().error(), {"65535"});
        ClassWriter c2("NegUtf8b");
        (void)c2.pool().utf8("\xC3\x28");
        expectError("invalid UTF-8", c2.pool().error(), {"not valid UTF-8"});
    }
    {
        ClassWriter cw("NegDesc");
        CodeBuilder cb(cw, PublicStatic, "f", "(Q)V");
        expectError("malformed descriptor", cb.error(), {"malformed method descriptor '(Q)V'"});
        Status s = cw.addAbstractMethod(Acc::Public | Acc::Abstract, "g", "()V");
        Status s2 = cw.addAbstractMethod(Acc::Public | Acc::Abstract, "g", "()V");
        check(s.ok() && !s2.ok() && contains(s2.error().message, "duplicate method g()V"), "duplicate method");
    }
    {
        // Modified UTF-8 encodings.
        auto m0 = toModifiedUtf8(std::string("\0", 1));
        check(m0.ok() && *m0 == "\xC0\x80", "modified UTF-8 of U+0000 is C0 80");
        auto m1 = toModifiedUtf8("\xF0\x9F\x98\x80");
        check(m1.ok() && *m1 == "\xED\xA0\xBD\xED\xB8\x80", "modified UTF-8 of U+1F600 is a surrogate pair");
        auto m2 = toModifiedUtf8("\xED\xA0\x80"); // A lone surrogate (WTF-8) is kept.
        check(m2.ok() && *m2 == "\xED\xA0\x80", "lone surrogate kept");
        check(modifiedUtf8Length("a\xF0\x9F\x98\x80") == std::optional<size_t>(7), "modifiedUtf8Length");
        check(!toModifiedUtf8("\xE0\x80\x80").ok(), "overlong UTF-8 rejected");
    }
    {
        auto s = parseMethodDescriptor("(IJ[[Ljava/lang/String;DZ)Ljava/lang/Object;");
        check(s.ok() && s->params.size() == 5 && s->param_slots == 7 && s->params[2].ref_class == "[[Ljava/lang/String;" &&
                  s->result.ref_class == "java/lang/Object",
              "parseMethodDescriptor");
        check(!parseMethodDescriptor("(I").ok() && !parseMethodDescriptor("()").ok() &&
                  !parseMethodDescriptor("(Ljava/lang/String)V").ok() && !parseFieldDescriptor("V").ok(),
              "malformed descriptors rejected");
    }
}

// The same class written twice is byte-identical.
void testDeterminism() {
    auto build = [] {
        ClassWriter cw("Det");
        CodeBuilder cb(cw, PublicStatic, "f", "(I)I");
        Label a = cb.newLabel(), b = cb.newLabel();
        cb.load(cb.param(0));
        cb.intSwitch({{1, a}, {5, b}}, a);
        cb.bind(a);
        cb.iconst(1);
        cb.returnValue();
        cb.bind(b);
        cb.ldcString("s");
        cb.pop();
        cb.iconst(2);
        cb.returnValue();
        auto m = cb.finish();
        if (m) {
            (void)cw.addMethod(std::move(*m));
        }
        return cw.finish();
    };
    auto x = build(), y = build();
    check(x.ok() && y.ok() && *x == *y, "class bytes are deterministic");
}

} // namespace

int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--java") cfg.java = v;
        else if (k == "--javac") cfg.javac = v;
        else if (k == "--javap") cfg.javap = v;
        else if (k == "--src") cfg.src = v;
        else if (k == "--out") cfg.out = v;
    }
    if (cfg.java.empty() || cfg.javac.empty() || cfg.javap.empty() || cfg.src.empty() || cfg.out.empty()) {
        std::fprintf(stderr, "usage: %s --java J --javac C --javap P --src DIR --out DIR\n", argv[0]);
        return 2;
    }
    std::filesystem::create_directories(classesDir());

    testNegative();
    testDeterminism();
    testArith();
    testConstants();
    testLocals();
    testBranches();
    testSwitches();
    testMethodHandle();
    testStatics();
    testObjects();
    testArrays();
    testThrow();
    testLoops();
    testVerifierRejects();
    testJars();

    std::printf("\njvm-classfile-test: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
