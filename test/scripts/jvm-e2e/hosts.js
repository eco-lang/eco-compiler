// hosts.js — the Java port hosts of the JVM E2E runner (test/scripts/run-jvm-e2e.js;
// plans/jvm-phase2-03-runner.md step 5). The sources are test/jvm/hosts/**/*.java (the twins of
// ElmE2ETestBase.hpp installPortEchoBounce and test/aot_port_host.cpp); every file under
// test/jvm/hosts/resources/ is copied into the class directory as is (META-INF/services entries
// that attach the hosts at start-up). They are compiled once per change of their sources or of the
// classpath they compile against (--classpath-prepend dirs + the runtime jar), into
// <build>/test-jvm/hosts/<key>/ (built under a temporary name and renamed, so concurrent runners
// share it), and put on every program's classpath, after the runtime jar: installed for every test,
// as native installs its hosts in every child (harmless for a program without those ports).
'use strict';

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

// The host class (test/jvm/hosts/TestHosts.java), attached through the platform's system property
// (eco.runtime.platform.Ports.HOST_PROPERTY, design_docs/jvm-backend/kernels-and-platform.md §2.6).
const HOST_CLASS = 'hosts.TestHosts';
const hostOpts = () => ['-Deco.port.host=' + HOST_CLASS];

function listFiles(dir, accept) {
    const out = [];
    const walk = (d) => {
        let entries = [];
        try { entries = fs.readdirSync(d, { withFileTypes: true }); } catch (e) { return; }
        for (const e of entries.sort((a, b) => a.name.localeCompare(b.name))) {
            const p = path.join(d, e.name);
            if (e.isDirectory()) walk(p);
            else if (accept(p)) out.push(p);
        }
    };
    walk(dir);
    return out;
}

function cpStamp(p) {
    try {
        const st = fs.statSync(p);
        if (!st.isDirectory()) return p + ':' + st.size + ':' + Math.floor(st.mtimeMs);
        // A class directory: its newest .class file.
        let newest = 0;
        for (const f of listFiles(p, (x) => x.endsWith('.class'))) newest = Math.max(newest, fs.statSync(f).mtimeMs);
        return p + ':dir:' + Math.floor(newest);
    } catch (e) { return p + ':missing'; }
}

// -> {cp, opts, describe} or null (no host sources). Throws on a compile error.
async function prepare(opts, h) {
    const root = path.join(opts.repoRoot, 'test', 'jvm', 'hosts');
    const resources = path.join(root, 'resources');
    const sources = listFiles(root, (p) => p.endsWith('.java') && !p.startsWith(resources + path.sep));
    if (!sources.length) return null;
    const resFiles = listFiles(resources, () => true);
    const hash = crypto.createHash('sha256');
    for (const f of [...sources, ...resFiles]) hash.update(f + '\0').update(fs.readFileSync(f)).update('\0');
    const compileCp = [...opts.cpPrepend, opts.runtimeJar];
    for (const p of compileCp) hash.update(cpStamp(p) + '\0');
    const key = hash.digest('hex').slice(0, 16);
    const dir = path.join(opts.out, 'hosts', key);
    const describe = sources.length + ' sources from ' + root + ' -> ' + dir;
    if (fs.existsSync(path.join(dir, '.complete'))) return { cp: dir, opts: hostOpts(), describe: HOST_CLASS + ', ' + describe };
    const tmp = dir + '.tmp.' + process.pid;
    h.rmQuiet(tmp);
    fs.mkdirSync(tmp, { recursive: true });
    const javac = path.join(path.dirname(opts.java), 'javac');
    const r = await h.run(javac, ['--release', String(javaFeature(opts)), '-Xlint:all', '-Werror', '-encoding', 'UTF-8',
        '-cp', compileCp.join(':'), '-d', tmp, ...sources], {});
    if (r.code !== 0) {
        h.rmQuiet(tmp);
        throw new Error('the port hosts (' + root + ') do not compile against ' + compileCp.join(':') + ':\n' + r.output.slice(0, 4000));
    }
    for (const f of resFiles) {
        const to = path.join(tmp, path.relative(resources, f));
        fs.mkdirSync(path.dirname(to), { recursive: true });
        fs.copyFileSync(f, to);
    }
    fs.writeFileSync(path.join(tmp, '.complete'), key + '\n');
    try { fs.renameSync(tmp, dir); } catch (e) {
        h.rmQuiet(tmp);   // another runner made it first
        if (!fs.existsSync(path.join(dir, '.complete'))) throw e;
    }
    return { cp: dir, opts: hostOpts(), describe: HOST_CLASS + ', ' + describe + ' (compiled)' };
}

// The JDK feature release of the java in use (its `release` file), for javac --release.
function javaFeature(opts) {
    try {
        const rel = fs.readFileSync(path.join(path.dirname(path.dirname(opts.java)), 'release'), 'utf8');
        const m = /JAVA_VERSION="(\d+)/.exec(rel);
        if (m) return Number(m[1]);
    } catch (e) { /* default below */ }
    return 27;
}

module.exports = { prepare };
