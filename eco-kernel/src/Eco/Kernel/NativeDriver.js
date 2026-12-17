/*
import Eco.Kernel.Scheduler exposing (binding, succeed, fail)
import Elm.Kernel.Utils exposing (Tuple0)
*/

// NativeDriver kernel: only meaningful when running inside the unified `eco`
// native binary (where EcoNativeDriverStatic provides the strong
// `eco_native_lower_and_link` symbol). The JS bootstrap stages (1–5) never
// reach `handleElfOutput`, so these stubs only exist so the kernel module
// compiles into eco-boot.js / eco-boot-2.js. Calling them is a programming
// error and surfaces as a Task failure.
//
// `eco run` (plans/eco-run-jit-09-cli.md) reaches three entries here under the
// JavaScript `eco`: `runJit` is a failing stub that names the MLIR file it was
// given, so a Stage 1 `eco run` builds the program and stops with CANNOT RUN;
// `processId` succeeds with Node's process id, so the hand-off file is named
// as the native `eco` names it; `runSupported` succeeds on every platform.

var _NativeDriver_lowerAndLink = F6(function (optLevel, splitCodegen, parallelOpt, mlirPath, outputPath, rootModule) {
    return __Scheduler_binding(function (callback) {
        callback(__Scheduler_fail(
            'Eco.NativeDriver.lowerAndLink is not available in the JS bootstrap'));
    });
});

var _NativeDriver_lowerAndLinkBytes = F2(function (bytes, outputPath) {
    return __Scheduler_binding(function (callback) {
        callback(__Scheduler_fail(
            'Eco.NativeDriver.lowerAndLinkBytes is not available in the JS bootstrap'));
    });
});

var _NativeDriver_runJit = F5(function (optLevel, mlirPath, programName, cacheDir, guestArgs) {
    return __Scheduler_binding(function (callback) {
        callback(__Scheduler_fail(
            'Eco.NativeDriver.runJit is not available in the JS bootstrap; the program\'s MLIR is at ' + mlirPath));
    });
});

var _NativeDriver_processId = __Scheduler_binding(function (callback) {
    callback(__Scheduler_succeed(process.pid));
});

// Succeeds on every platform: eco run is enabled on Windows by default (M31 U2), and the
// runJit above is a stub everywhere, so there is nothing to refuse here.
var _NativeDriver_runSupported = __Scheduler_binding(function (callback) {
    callback(__Scheduler_succeed(__Utils_Tuple0));
});

// lowerToJar (plans/jvm-phase2-08-driver.md): the JavaScript host lowers by running the eco-jvmc
// tool, as the JVM host's eco.kernel.eco.NativeDriver does; the unified `eco` does it in process
// (eco_jvm_lower_to_jar). Lookup, the same on every host:
//   eco-jvmc     ECO_JVMC; the build tree's <guida.js or eco-boot*.js dir>/../../../runtime/src/
//                codegen/jvm/eco-jvmc; <that dir>/eco-jvmc; eco-jvmc on PATH.
//   runtime jar  ECO_JVM_RUNTIME_JAR; ECO_RUNTIME_DIR/jvm/eco-runtime.jar; beside eco-jvmc in an
//                installation (<bin>/../lib/eco-runtime/jvm/eco-runtime.jar); the build tree's
//                <eco-jvmc dir>/../../../../jvm/eco-runtime.jar.
// The jar is written with --bundle-runtime, so `java -jar` runs it alone. eco-jvmc runs
// asynchronously; its stderr becomes the failure text. rootModule is not passed (the main class
// is always eco.program.Main).

function _NativeDriver_isFile(p)
{
	try { return require('fs').statSync(p).isFile(); } catch (e) { return false; }
}

function _NativeDriver_selfDir()
{
	var p = (typeof module !== 'undefined' && module && module.filename) ? module.filename : null;
	if (!p) { return null; }
	try { p = require('fs').realpathSync(p); } catch (e) {}
	return require('path').dirname(p);
}

function _NativeDriver_findJvmc()
{
	var path = require('path');
	var env = process.env.ECO_JVMC;
	if (env) { return env; }
	var dir = _NativeDriver_selfDir();
	if (dir)
	{
		var rels = ['../../../runtime/src/codegen/jvm/eco-jvmc', 'eco-jvmc'];
		for (var i = 0; i < rels.length; i++)
		{
			var c = path.resolve(dir, rels[i]);
			if (_NativeDriver_isFile(c)) { return c; }
		}
	}
	var dirs = (process.env.PATH || '').split(path.delimiter);
	for (var j = 0; j < dirs.length; j++)
	{
		if (!dirs[j]) { continue; }
		var p = path.join(dirs[j], 'eco-jvmc');
		if (_NativeDriver_isFile(p)) { return p; }
	}
	return null;
}

function _NativeDriver_findRuntimeJar(jvmc)
{
	var path = require('path');
	if (process.env.ECO_JVM_RUNTIME_JAR) { return process.env.ECO_JVM_RUNTIME_JAR; }
	if (process.env.ECO_RUNTIME_DIR) { return path.join(process.env.ECO_RUNTIME_DIR, 'jvm', 'eco-runtime.jar'); }
	var dir = path.dirname(path.resolve(jvmc));
	var rels = ['../lib/eco-runtime/jvm/eco-runtime.jar', '../../../../jvm/eco-runtime.jar'];
	for (var i = 0; i < rels.length; i++)
	{
		var c = path.resolve(dir, rels[i]);
		if (_NativeDriver_isFile(c)) { return c; }
	}
	return null;
}

var _NativeDriver_lowerToJar = F3(function (mlirPath, jarPath, rootModule) {
	return __Scheduler_binding(function (callback) {
		var prefix = 'Eco.NativeDriver.lowerToJar: ';
		var jvmc = _NativeDriver_findJvmc();
		if (!jvmc)
		{
			callback(__Scheduler_fail(prefix + 'eco-jvmc not found (set ECO_JVMC)'));
			return;
		}
		var runtime = _NativeDriver_findRuntimeJar(jvmc);
		if (!runtime || !_NativeDriver_isFile(runtime))
		{
			callback(__Scheduler_fail(prefix + 'eco-jvmc: eco-runtime.jar not found'
				+ (runtime ? ' at ' + runtime : '') + ' (set ECO_JVM_RUNTIME_JAR)'));
			return;
		}
		var child;
		try
		{
			child = require('child_process').spawn(jvmc,
				[mlirPath, '-o', jarPath, '--bundle-runtime', runtime],
				{ stdio: ['ignore', 'ignore', 'pipe'] });
		}
		catch (e)
		{
			callback(__Scheduler_fail(prefix + 'cannot run ' + jvmc + ': ' + e.message));
			return;
		}
		var err = [];
		var done = false;
		child.stderr.on('data', function (d) { err.push(d); });
		child.on('error', function (e) {
			if (done) { return; }
			done = true;
			callback(__Scheduler_fail(prefix + 'cannot run ' + jvmc + ': ' + e.message));
		});
		child.on('close', function (code, signal) {
			if (done) { return; }
			done = true;
			var text = Buffer.concat(err).toString('utf8');
			if (code === 0)
			{
				if (text) { process.stderr.write(text); }
				callback(__Scheduler_succeed(__Utils_Tuple0));
				return;
			}
			text = text.trim();
			callback(__Scheduler_fail(prefix + (text || ('eco-jvmc failed ('
				+ (signal ? 'signal ' + signal : 'rc=' + code) + ')'))));
		});
	});
});
