/* The Node workload of the port benchmark (plans/native-port-values.md, step 0 and step 7).
 *
 *   node bench_node.js <shim.js> <workload> <rounds>      workload: rows doc ascii unicode dag
 *
 * Echoes every payload the program sends straight back (the addon converts both ways) and prints
 * one result line, as host_json.cpp does. */
'use strict';
const [shim, workload, roundsArg] = process.argv.slice(2);
const rounds = Number(roundsArg);
const app = (m => m.Elm.PortBench || m.Elm.Main)(require(require('path').resolve(shim))).init({ flags: null });
const pairs = { rowsOut: 'rowsIn', docOut: 'docIn', textOut: 'textIn', dagOut: 'dagIn' };
for (const [out, inn] of Object.entries(pairs)) {
    app.ports[out].subscribe((v) => app.ports[inn].send(v));
}
const t0 = process.hrtime.bigint();
app.ports.done.subscribe((d) => {
    const ms = Number(process.hrtime.bigint() - t0) / 1e6;
    console.log(`${workload} node-echo rounds=${rounds} total_ms=${ms.toFixed(1)} per_round_us=${(ms * 1000 / rounds).toFixed(1)} ok=${d.ok}`);
    app.stop().then(() => process.exit(d.ok ? 0 : 1));
});
app.ports.start.send({ workload, rounds });
setInterval(() => {}, 1000);
