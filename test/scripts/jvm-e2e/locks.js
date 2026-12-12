// locks.js — cross-process locks for the JVM E2E runner (test/scripts/run-jvm-e2e.js), so that
// several runner invocations (kernel agents running different suites at once) never write the
// same corpus file, jar or port at the same time (plans/jvm-phase2-03-runner.md).
//
// A lock is a directory made with mkdir (atomic on every local file system) holding a file
// `owner` with "<pid> <hostname> <ms>". A lock whose owner process is gone (same host, kill(pid, 0)
// fails with ESRCH) is stale and is broken. Locks are re-entrant for nothing: hold them briefly.
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');

const HOST = os.hostname();
const held = new Set();

function ownerAlive(dir) {
    let text;
    try { text = fs.readFileSync(path.join(dir, 'owner'), 'utf8'); } catch (e) {
        // Being created right now (mkdir done, owner not yet written), or left half-made by a
        // crash: young directories count as alive.
        try { return Date.now() - fs.statSync(dir).mtimeMs < 10000; } catch (e2) { return false; }
    }
    const [pid, host] = text.trim().split(' ');
    if (host !== HOST) return true;
    try { process.kill(Number(pid), 0); return true; } catch (e) { return e.code === 'EPERM'; }
}

// Tries once: true when this process now holds the lock.
function tryLock(dir) {
    fs.mkdirSync(path.dirname(dir), { recursive: true });
    try {
        fs.mkdirSync(dir);
    } catch (e) {
        if (e.code !== 'EEXIST') throw e;
        if (ownerAlive(dir)) return false;
        // Stale: break it by renaming it away (atomic), then retry once.
        const grave = dir + '.stale.' + process.pid + '.' + Date.now();
        try { fs.renameSync(dir, grave); fs.rmSync(grave, { recursive: true, force: true }); } catch (e2) { return false; }
        try { fs.mkdirSync(dir); } catch (e3) { return false; }
    }
    fs.writeFileSync(path.join(dir, 'owner'), process.pid + ' ' + HOST + ' ' + Date.now() + '\n');
    held.add(dir);
    return true;
}

function unlock(dir) {
    held.delete(dir);
    fs.rmSync(dir, { recursive: true, force: true });
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// Waits for the lock (polling), runs fn, releases it. onWait(msWaited) is called once after 20 s.
async function withLock(dir, fn, onWait) {
    const start = Date.now();
    let told = false;
    while (!tryLock(dir)) {
        if (!told && onWait && Date.now() - start > 20000) { told = true; onWait(Date.now() - start); }
        await sleep(150 + Math.floor(Math.random() * 100));
    }
    try { return await fn(); } finally { unlock(dir); }
}

// Every lock this process still holds (on exit after a signal).
function releaseAll() {
    for (const d of [...held]) { try { unlock(d); } catch (e) { /* gone */ } }
}

module.exports = { tryLock, unlock, withLock, releaseAll };
