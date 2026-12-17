/*

import Elm.Kernel.Scheduler exposing (binding, succeed)
import Elm.Kernel.Utils exposing (Tuple0, Tuple2, Tuple3)

*/

// TestRunner: the JS side of the eco-test worker's kernel (eco/test, plans/eco-0.3.0-elm-explorations-10-
// eco-test-package-and-worker.md, Design 4-7). The C++ twin, eco-test/package/cpp/TestRunner/
// TestRunnerExports.cpp, documents each function; the protocol, the frames and the slot are laid out in
// eco-test/src/ResultFrames.hpp and eco-test/src/Slot.hpp, which this file follows byte for byte.
//
// JS specifics:
//   * stdout (fd 1) is the protocol channel, written with fs.writeSync. console.log, which elm/core's
//     Debug.log calls, is replaced when this file loads: while a test runs it appends to the capture,
//     otherwise it writes to fd 2.
//   * `next` and `start` are asynchronous bindings fed by a process.stdin 'data' listener (a synchronous
//     read of fd 0 can fail with EAGAIN on a pipe, and does not work on Windows).
//   * node has no mmap: the slot's 64 bytes are kept in a Buffer and written with three positioned writes
//     per update (seq odd, the fields, seq even), which the supervisor's shared mapping sees in that order.
//   * process.on('exit') flushes the pending results and the partial capture, as the native atexit does.
//   * A worker stuck in an endless test is not killed when its supervisor dies (the only thread is busy);
//     only the supervisor's --timeout ends it.

var _TestRunner_fs = require('fs');

var _TestRunner_MARK = '\x1eET1 ';
var _TestRunner_FRAME_HEADER = 48;
var _TestRunner_MAGIC = 0xE7;
var _TestRunner_KIND_PASS_RUN = 1;
var _TestRunner_KIND_RECORD = 2;
var _TestRunner_KIND_LABELS = 3;
var _TestRunner_KIND_RANGE_DONE = 4;
var _TestRunner_KIND_PASS = 5;
var _TestRunner_HISTOGRAM = 40;

var _TestRunner_PHASE_IDLE = 0;
var _TestRunner_PHASE_BUILDING = 1;
var _TestRunner_PHASE_RUNNING = 2;
var _TestRunner_PHASE_REPORTING = 3;

var _TestRunner_state = {
	started: false,
	resultsFd: -1,
	logFd: -1,
	slotFd: -1,
	slot: null,
	resultsBytes: 0,
	logBytes: 0,
	chunks: [],
	// The pending pass run: ids first .. first + count - 1, sub 0 each.
	runFirst: -1,
	runCount: 0,
	runDurNs: 0,
	// The current command and its range statistics.
	cmdKind: -1,
	cmdA: 0,
	cmdB: 0,
	filtered: 0,
	results: 0,
	histogram: null,
	// The test in flight.
	capturing: false,
	captured: '',
	beginTime: BigInt(0),
	lastDurNs: 0,
	lastLogOffset: 0,
	lastLogBytes: 0,
	// stdin.
	lines: [],
	partial: '',
	eof: false,
	waiter: null
};

// --- console.log diversion --------------------------------------------------------------------------

console.log = function()
{
	var text = require('util').format.apply(null, arguments) + '\n';
	if (_TestRunner_state.capturing)
	{
		_TestRunner_state.captured += text;
	}
	else
	{
		_TestRunner_writeAll(2, Buffer.from(text, 'utf8'));
	}
};

// --- low-level IO -----------------------------------------------------------------------------------

function _TestRunner_writeAll(fd, buf, position)
{
	var off = 0;
	while (off < buf.length)
	{
		try
		{
			off += position === undefined
				? _TestRunner_fs.writeSync(fd, buf, off, buf.length - off)
				: _TestRunner_fs.writeSync(fd, buf, off, buf.length - off, position + off);
		}
		catch (e)
		{
			if (e.code !== 'EAGAIN') throw e;
		}
	}
}

function _TestRunner_protocol(text)
{
	_TestRunner_writeAll(1, Buffer.from(_TestRunner_MARK + text + '\n', 'utf8'));
}

function _TestRunner_fatal(message)
{
	_TestRunner_writeAll(2, Buffer.from('eco-test worker: ' + message + '\n', 'utf8'));
	process.exit(1);
}

// --- the slot (Slot.hpp) ----------------------------------------------------------------------------

function _TestRunner_slotWrite(id, sub, phase, enter, logStart)
{
	var st = _TestRunner_state;
	var b = st.slot;
	if (!b) return;
	var seq = b.readBigUInt64LE(8);
	b.writeBigUInt64LE(seq + BigInt(1), 8);
	_TestRunner_writeAll(st.slotFd, b.subarray(8, 16), 8);
	b.writeBigInt64LE(BigInt(id), 16);
	b.writeInt32LE(sub, 24);
	b.writeUInt32LE(phase, 28);
	if (enter) b.writeBigUInt64LE(b.readBigUInt64LE(32) + BigInt(1), 32);
	if (logStart !== undefined) b.writeBigUInt64LE(BigInt(logStart), 40);
	_TestRunner_writeAll(st.slotFd, b.subarray(16, 48), 16);
	b.writeBigUInt64LE(seq + BigInt(2), 8);
	_TestRunner_writeAll(st.slotFd, b.subarray(8, 16), 8);
}

function _TestRunner_slotPhase(phase)
{
	var b = _TestRunner_state.slot;
	if (!b) return;
	var id = phase === _TestRunner_PHASE_IDLE ? -1 : Number(b.readBigInt64LE(16));
	var sub = phase === _TestRunner_PHASE_IDLE ? -1 : b.readInt32LE(24);
	_TestRunner_slotWrite(id, sub, phase, false);
}

// --- frames (ResultFrames.hpp) ----------------------------------------------------------------------

function _TestRunner_frame(kind, id, sub, durNs, logOffset, logBytes, payload)
{
	var h = Buffer.alloc(_TestRunner_FRAME_HEADER);
	h.writeUInt8(_TestRunner_MAGIC, 0);
	h.writeUInt8(kind, 1);
	h.writeUInt32LE(payload.length, 4);
	h.writeBigInt64LE(BigInt(id), 8);
	h.writeUInt32LE(sub >>> 0, 16);
	h.writeBigUInt64LE(BigInt(Math.max(0, Math.round(durNs))), 24);
	h.writeBigUInt64LE(BigInt(logOffset), 32);
	h.writeBigUInt64LE(BigInt(logBytes), 40);
	_TestRunner_state.chunks.push(h, payload);
}

function _TestRunner_u64s(values)
{
	var b = Buffer.alloc(8 * values.length);
	for (var i = 0; i < values.length; i++) b.writeBigUInt64LE(BigInt(Math.max(0, Math.round(values[i]))), 8 * i);
	return b;
}

function _TestRunner_endPassRun()
{
	var st = _TestRunner_state;
	if (st.runCount > 0)
	{
		_TestRunner_frame(_TestRunner_KIND_PASS_RUN, st.runFirst, 0, 0, 0, 0, _TestRunner_u64s([st.runCount, st.runDurNs]));
	}
	st.runFirst = -1;
	st.runCount = 0;
	st.runDurNs = 0;
}

function _TestRunner_flush()
{
	var st = _TestRunner_state;
	_TestRunner_endPassRun();
	if (st.chunks.length === 0 || st.resultsFd < 0) return;
	var buf = Buffer.concat(st.chunks);
	st.chunks = [];
	_TestRunner_writeAll(st.resultsFd, buf);
	st.resultsBytes += buf.length;
}

function _TestRunner_appendLog(text)
{
	var st = _TestRunner_state;
	if (text.length === 0 || st.logFd < 0) return 0;
	var buf = Buffer.from(text, 'utf8');
	_TestRunner_writeAll(st.logFd, buf);
	st.logBytes += buf.length;
	return buf.length;
}

function _TestRunner_bucket(durNs)
{
	var us = Math.floor(durNs / 1000);
	var k = 0;
	while (us >= 2 && k < _TestRunner_HISTOGRAM - 1)
	{
		us = Math.floor(us / 2);
		k++;
	}
	return k;
}

function _TestRunner_countResult(durNs)
{
	var st = _TestRunner_state;
	st.results++;
	if (st.histogram) st.histogram[_TestRunner_bucket(durNs)]++;
}

function _TestRunner_resetRange()
{
	var st = _TestRunner_state;
	st.filtered = 0;
	st.results = 0;
	st.histogram = new Array(_TestRunner_HISTOGRAM).fill(0);
}

// Ends the current command: RangeDone for `run` and `resume`, the flush, then `done`.
function _TestRunner_completeCommand()
{
	var st = _TestRunner_state;
	if (st.cmdKind < 0) return;
	_TestRunner_endPassRun();
	var end;
	if (st.cmdKind === 0 || st.cmdKind === 1)
	{
		end = st.cmdKind === 0 ? st.cmdB : st.cmdA + 1;
		_TestRunner_frame(_TestRunner_KIND_RANGE_DONE, end, 0, 0, 0, 0,
			_TestRunner_u64s([st.filtered, st.results].concat(st.histogram)));
	}
	else
	{
		end = st.cmdA;
	}
	_TestRunner_flush();
	_TestRunner_protocol('done ' + end + ' ' + st.resultsBytes + ' ' + st.logBytes);
	st.cmdKind = -1;
}

// At process exit: the pending results, and the capture of a test that did not finish.
function _TestRunner_exitFlush()
{
	var st = _TestRunner_state;
	try
	{
		if (st.capturing)
		{
			st.capturing = false;
			_TestRunner_appendLog(st.captured);
			st.captured = '';
		}
		_TestRunner_flush();
	}
	catch (e)
	{
	}
}

// --- stdin ------------------------------------------------------------------------------------------

function _TestRunner_listen()
{
	var st = _TestRunner_state;
	process.stdin.setEncoding('utf8');
	process.stdin.on('data', function(chunk)
	{
		var text = st.partial + chunk;
		var parts = text.split('\n');
		st.partial = parts.pop();
		for (var i = 0; i < parts.length; i++) st.lines.push(parts[i].replace(/\r$/, ''));
		_TestRunner_wake();
	});
	process.stdin.on('end', function()
	{
		if (st.partial.length > 0) st.lines.push(st.partial);
		st.partial = '';
		st.eof = true;
		_TestRunner_wake();
	});
	process.stdin.on('error', function()
	{
		st.eof = true;
		_TestRunner_wake();
	});
}

function _TestRunner_wake()
{
	var st = _TestRunner_state;
	if (!st.waiter) return;
	if (st.lines.length > 0)
	{
		var w = st.waiter;
		st.waiter = null;
		w(st.lines.shift());
	}
	else if (st.eof)
	{
		var w2 = st.waiter;
		st.waiter = null;
		w2(null);
	}
}

function _TestRunner_readLine(k)
{
	var st = _TestRunner_state;
	st.waiter = k;
	_TestRunner_wake();
}

// Ends the worker with code 0: on `stop` or at the end of standard input.
function _TestRunner_stop()
{
	_TestRunner_exitFlush();
	process.exit(0);
}

// --- the kernels ------------------------------------------------------------------------------------

// start : () -> Task Never String
var _TestRunner_start = function(unit)
{
	return __Scheduler_binding(function(callback)
	{
		var st = _TestRunner_state;
		if (!st.started)
		{
			st.started = true;
			_TestRunner_listen();
		}
		_TestRunner_readLine(function(line)
		{
			if (line === null) _TestRunner_stop();
			var config;
			try
			{
				config = JSON.parse(line);
			}
			catch (e)
			{
				_TestRunner_fatal('the config line is not JSON: ' + e.message);
			}
			if (config.version !== 1) _TestRunner_fatal('unsupported protocol version ' + config.version);
			try
			{
				st.resultsFd = _TestRunner_fs.openSync(config.results, 'w');
				st.logFd = _TestRunner_fs.openSync(config.log, 'w');
				if (typeof config.slot === 'string' && config.slot.length > 0)
				{
					st.slotFd = _TestRunner_fs.openSync(config.slot, 'r+');
					st.slot = Buffer.alloc(64);
					_TestRunner_fs.readSync(st.slotFd, st.slot, 0, 64, 0);
				}
			}
			catch (e)
			{
				_TestRunner_fatal('cannot open ' + (e.path || 'a file') + ': ' + e.message);
			}
			process.on('exit', _TestRunner_exitFlush);
			callback(__Scheduler_succeed(line));
		});
	});
};

// announce : Int -> String -> Task Never ()
var _TestRunner_announce = F2(function(count, json)
{
	return __Scheduler_binding(function(callback)
	{
		_TestRunner_protocol('ready ' + count + ' ' + json);
		callback(__Scheduler_succeed(__Utils_Tuple0));
	});
});

// next : () -> Task Never ( Int, Int, Int )
var _TestRunner_next = function(unit)
{
	return __Scheduler_binding(function(callback)
	{
		_TestRunner_completeCommand();
		var readCommand = function(line)
		{
			if (line === null) _TestRunner_stop();
			var words = line.trim().split(/\s+/);
			var st = _TestRunner_state;
			var a = words.length > 1 ? parseInt(words[1], 10) : 0;
			var b = words.length > 2 ? parseInt(words[2], 10) : 0;
			if (words[0] === 'stop') _TestRunner_stop();
			if (words[0] === '')
			{
				_TestRunner_readLine(readCommand);
				return;
			}
			var kind = words[0] === 'run' ? 0 : words[0] === 'resume' ? 1 : words[0] === 'labels' ? 2 : -1;
			if (kind < 0 || isNaN(a) || (kind !== 2 && isNaN(b)))
			{
				_TestRunner_fatal('bad command: ' + line);
			}
			st.cmdKind = kind;
			st.cmdA = a;
			st.cmdB = kind === 2 ? 0 : b;
			_TestRunner_resetRange();
			callback(__Scheduler_succeed(__Utils_Tuple3(kind, a, st.cmdB)));
		};
		_TestRunner_readLine(readCommand);
	});
};

// enter : Int -> Task Never Int
var _TestRunner_enter = function(id)
{
	return __Scheduler_binding(function(callback)
	{
		_TestRunner_slotWrite(id, -1, _TestRunner_PHASE_BUILDING, true);
		callback(__Scheduler_succeed(id));
	});
};

// begin : Int -> Int -> Task Never Int
var _TestRunner_begin = F2(function(id, sub)
{
	return __Scheduler_binding(function(callback)
	{
		var st = _TestRunner_state;
		_TestRunner_slotWrite(id, sub, _TestRunner_PHASE_RUNNING, false, st.logBytes);
		st.captured = '';
		st.capturing = true;
		st.beginTime = process.hrtime.bigint();
		callback(__Scheduler_succeed(id));
	});
});

// finish : () -> Task Never ( Float, String )
var _TestRunner_finish = function(unit)
{
	return __Scheduler_binding(function(callback)
	{
		var st = _TestRunner_state;
		var durNs = Number(process.hrtime.bigint() - st.beginTime);
		st.capturing = false;
		var text = st.captured;
		st.captured = '';
		st.lastDurNs = durNs;
		st.lastLogOffset = st.logBytes;
		st.lastLogBytes = _TestRunner_appendLog(text);
		_TestRunner_slotPhase(_TestRunner_PHASE_REPORTING);
		callback(__Scheduler_succeed(__Utils_Tuple2(durNs / 1e6, text)));
	});
};

// pass : Int -> Int -> Task Never ()
var _TestRunner_pass = F2(function(id, sub)
{
	return __Scheduler_binding(function(callback)
	{
		var st = _TestRunner_state;
		if (sub === 0 && st.runCount > 0 && st.runFirst + st.runCount === id)
		{
			st.runCount++;
			st.runDurNs += st.lastDurNs;
		}
		else if (sub === 0)
		{
			_TestRunner_endPassRun();
			st.runFirst = id;
			st.runCount = 1;
			st.runDurNs = st.lastDurNs;
		}
		else
		{
			_TestRunner_endPassRun();
			_TestRunner_frame(_TestRunner_KIND_PASS, id, sub, st.lastDurNs, st.lastLogOffset, st.lastLogBytes, Buffer.alloc(0));
		}
		_TestRunner_countResult(st.lastDurNs);
		_TestRunner_slotPhase(_TestRunner_PHASE_IDLE);
		callback(__Scheduler_succeed(__Utils_Tuple0));
	});
});

// record : Int -> Int -> String -> Task Never ()
var _TestRunner_record = F3(function(id, sub, json)
{
	return __Scheduler_binding(function(callback)
	{
		var st = _TestRunner_state;
		_TestRunner_endPassRun();
		_TestRunner_frame(_TestRunner_KIND_RECORD, id, sub, st.lastDurNs, st.lastLogOffset, st.lastLogBytes, Buffer.from(json, 'utf8'));
		_TestRunner_countResult(st.lastDurNs);
		_TestRunner_slotPhase(_TestRunner_PHASE_IDLE);
		callback(__Scheduler_succeed(__Utils_Tuple0));
	});
});

// skipFiltered : Int -> Task Never ()
var _TestRunner_skipFiltered = function(id)
{
	return __Scheduler_binding(function(callback)
	{
		_TestRunner_endPassRun();
		_TestRunner_state.filtered++;
		_TestRunner_slotPhase(_TestRunner_PHASE_IDLE);
		callback(__Scheduler_succeed(__Utils_Tuple0));
	});
};

// labels : Int -> String -> Task Never ()
var _TestRunner_labels = F2(function(id, json)
{
	return __Scheduler_binding(function(callback)
	{
		_TestRunner_endPassRun();
		_TestRunner_frame(_TestRunner_KIND_LABELS, id, 0, 0, 0, 0, Buffer.from(json, 'utf8'));
		_TestRunner_slotPhase(_TestRunner_PHASE_IDLE);
		callback(__Scheduler_succeed(__Utils_Tuple0));
	});
});
