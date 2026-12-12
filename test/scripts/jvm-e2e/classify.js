// classify.js — failure classes of the JVM E2E runner's lower and run stages
// (test/scripts/run-jvm-e2e.js prints the table; plans/jvm-backend-07-e2e-runner.md).
'use strict';

// JVM linkage / verification errors (the program's jar disagrees with the runtime jar or the JVM).
const VERIFY_RE = /\bjava\.lang\.(VerifyError|ClassFormatError|UnsupportedClassVersionError)\b[^\n]*/;
const LINK_RE = /\bjava\.lang\.(NoSuchMethodError|NoSuchFieldError|NoClassDefFoundError|ClassNotFoundException|AbstractMethodError|IncompatibleClassChangeError|IllegalAccessError|UnsatisfiedLinkError|BootstrapMethodError|ExceptionInInitializerError)\b[^\n]*/;
const STACK_RE = /\bjava\.lang\.StackOverflowError\b[^\n]*/;
const OOM_RE = /\bjava\.lang\.OutOfMemoryError\b[^\n]*/;
// The JVM's own launcher errors (no class, bad jar).
const LAUNCH_RE = /^(Error: Could not find or load main class[^\n]*|Error: Unable to access jarfile[^\n]*|Error: Invalid or corrupt jarfile[^\n]*|Error occurred during initialization of VM[^\n]*)/m;

// First non-blank line of `text` (for one-line diagnostics), at most 300 characters.
function firstLine(text) {
    for (const l of String(text || '').split('\n')) {
        const t = l.replace(/\r$/, '').trim();
        if (t) return t.length > 300 ? t.slice(0, 297) + '...' : t;
    }
    return '';
}

// A one-line message without tabs or newlines (report.tsv cells).
function cell(s) {
    return String(s === undefined || s === null ? '' : s).replace(/[\t\r\n]+/g, ' ').slice(0, 1000);
}

// eco-jvmc's outcome -> null (ok) or {cls, message}.
//   lower-timeout   eco-jvmc ran past its time limit
//   lower-crash     eco-jvmc died on a signal (assertion, segfault)
//   lower-no-jar    eco-jvmc exited 0 but wrote no jar
//   lower-unsupported  eco-jvmc rejected an op it does not support (D3: names the op)
//   lower-error     any other non-zero exit
function classifyLower(r, jarExists) {
    if (r.timedOut) return { cls: 'lower-timeout', message: 'eco-jvmc timed out after ' + r.timeoutSec + ' s' };
    if (r.signal) return { cls: 'lower-crash', message: 'eco-jvmc killed by ' + r.signal + ': ' + firstLine(r.output) };
    if (r.code !== 0) {
        const unsupported = /unsupported|not supported/i.test(r.output);
        return { cls: unsupported ? 'lower-unsupported' : 'lower-error',
                 message: 'eco-jvmc exit ' + r.code + ': ' + firstLine(r.output) };
    }
    if (!jarExists) return { cls: 'lower-no-jar', message: 'eco-jvmc exited 0 but wrote no jar' };
    return null;
}

// The program run's outcome against its expected exit status -> null (the run ended as expected;
// the match stage decides) or {cls, message}. Runtime exit codes (jvm-backend-03): 0 or the
// program's recorded code after a normal end, 1 after an Elm crash / Debug.todo, 2 on stack
// overflow, 3 on an uncaught internal exception. `failedMatch` is set when the exit status was as
// expected but the directives failed: a VerifyError / link error in the output is still the cause.
//   timeout            ran past the time limit (killed)
//   output-limit       printed more than the runner keeps (killed)
//   signal             killed by a signal (the JVM itself crashed)
//   launch-error       the java launcher could not start the program (main class, jar)
//   verify-error       VerifyError / ClassFormatError / UnsupportedClassVersionError
//   link-error         NoSuchMethodError, NoClassDefFoundError, ... (kernel / runtime mismatch, D7)
//   stack-overflow     exit 2, or StackOverflowError in the output
//   out-of-memory      OutOfMemoryError in the output
//   internal-exception exit 3 (an uncaught Java exception in the runtime or generated code)
//   elm-crash          exit 1 not expected (Elm runtime error, Debug.todo)
//   exit-code          any other unexpected exit status
function classifyRun(r, expectedExit, failedMatch) {
    const out = r.output || '';
    if (r.timedOut) return { cls: 'timeout', message: 'timed out after ' + r.timeoutSec + ' s' };
    if (r.outputLimit) return { cls: 'output-limit', message: 'output exceeded ' + r.outputLimit + ' bytes' };
    if (r.signal) return { cls: 'signal', message: 'killed by ' + r.signal + ': ' + firstLine(out) };
    const exitOk = r.code === expectedExit;
    if (exitOk && !failedMatch) return null;
    let m;
    if ((m = LAUNCH_RE.exec(out))) return { cls: 'launch-error', message: m[0] };
    if ((m = VERIFY_RE.exec(out))) return { cls: 'verify-error', message: m[0] };
    if ((m = LINK_RE.exec(out))) return { cls: 'link-error', message: m[0] };
    if (exitOk) return null;   // ran as expected; a plain directive mismatch
    const exitMsg = 'exit code ' + r.code + ', expected ' + expectedExit;
    if ((m = STACK_RE.exec(out)) || r.code === 2) {
        return { cls: 'stack-overflow', message: exitMsg + ': ' + (m ? m[0] : firstLine(out)) };
    }
    if ((m = OOM_RE.exec(out))) return { cls: 'out-of-memory', message: exitMsg + ': ' + m[0] };
    if (r.code === 3) return { cls: 'internal-exception', message: exitMsg + ': ' + firstExceptionLine(out) };
    if (r.code === 1) return { cls: 'elm-crash', message: exitMsg + ': ' + firstLine(lastLines(out)) };
    return { cls: 'exit-code', message: exitMsg + ': ' + firstLine(lastLines(out)) };
}

// The first line that looks like a Java exception, else the first line.
function firstExceptionLine(out) {
    const m = /^[^\n]*(Exception|Error)\b[^\n]*/m.exec(out);
    return m ? firstLine(m[0]) : firstLine(out);
}

// The output's last 5 lines (a crash message is at the end, after the program's Debug.log lines).
function lastLines(out) {
    const lines = String(out).split('\n').filter((l) => l.trim());
    return lines.slice(-5).reverse().find((l) => /error|todo|crash|exception/i.test(l)) || lines.slice(-1)[0] || '';
}

// The most telling line of an Elm compiler log: an Elm error report's title line ("-- TYPE
// MISMATCH ---- src/X.elm"), a compiler crash ("... Error: ..."), else the first line.
function compileErrorLine(log) {
    const text = String(log || '');
    let m = /^-- [A-Z][A-Z ]*[A-Z] -+[^\n]*/m.exec(text);
    if (m) return firstLine(m[0].replace(/ -{3,} /, ' -- '));
    m = /^[^\n]*\b(Error|error):[^\n]*/m.exec(text);
    if (m) return firstLine(m[0]);
    return firstLine(text);
}

// The match stage's class for a verifyPatterns diagnostic.
function classifyMatch(diag) {
    return diag.startsWith('Unexpected pattern') ? 'unexpected-pattern' : 'missing-pattern';
}

module.exports = { classifyLower, classifyRun, classifyMatch, compileErrorLine, firstLine, cell };
