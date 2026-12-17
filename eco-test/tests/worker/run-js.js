#!/usr/bin/env node
// Starts a JS-built eco-test worker (`eco make --output=runner.js src/Runner.elm`):
//     node run-js.js <runner.js> [Module]
// The compiled file exports `Elm`; the worker's main module is `Runner` (eco-test/templates/Runner.elm), or the
// one module the file holds, or the one named. Plan 11's supervisor starts JS workers the same way.
const path = require('path');
const { Elm } = require(path.resolve(process.argv[2]));
const names = Object.keys(Elm);
const name = process.argv[3] || (names.includes('Runner') ? 'Runner' : names.length === 1 ? names[0] : null);
if (!name || !Elm[name]) {
    process.stderr.write('run-js.js: name the worker module, one of: ' + names.join(', ') + '\n');
    process.exit(2);
}
Elm[name].init();
