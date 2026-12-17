#!/usr/bin/env node
// marked-reference.js: prints what elm-explorations/markdown's JavaScript kernel renders for a markdown
// text, to write and check the markdown kernel's tests (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md,
// M7). A development tool: no gate runs it.
//
// Usage:
//   node test/scripts/marked-reference.js <file.md | -e TEXT> [--options JSON] [--compare HTML | --compare-file FILE]
//                                         [--package-dir DIR]
//
//   <file.md>        the markdown, read as UTF-8 (or -e TEXT: the text itself; `\n` in it is a newline)
//   --options JSON   {"githubFlavored": null | {"tables": b, "breaks": b}, "sanitize": b, "smartypants": b}
//                    (a missing key takes Markdown.defaultOptions' value: githubFlavored {tables: false,
//                    breaks: false}, sanitize true, smartypants false). "defaultHighlighting" is accepted
//                    and has no effect, as in the kernel without highlight.js.
//   --compare HTML   compare marked's output with HTML (eco's `Html.Dom.htmlToString` of the node's children,
//                    or of the whole `<div>...</div>`: an outer `<div>`/`</div>` on HTML is removed first) after
//                    one normalisation, `&#39;` -> `&#039;` (the two escapes of `'`), and print `same` or the two
//                    texts with the first difference; exit 1 when they differ
//   --package-dir D  the elm-explorations/markdown package (default: the newest ~/.eco/<ver>/packages/
//                    elm-explorations/markdown/<version>)
//
// How: the `_Markdown_marked` IIFE of src/Elm/Kernel/Markdown.js (from `var _Markdown_marked = function() {`
// to the matching `}();`) is evaluated with `vm`, giving the bundled `marked` (0.3, commit cd2f6f5); its
// options are mapped as `_Markdown_formatOptions` maps them, with a `highlight` of two parameters that
// returns the code unchanged (the kernel's `toHighlight` when no global `hljs` exists: node, every eco target).

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const vm = require('vm');

function usage(msg) {
  if (msg) process.stderr.write(`marked-reference: ${msg}\n`);
  process.stderr.write('usage: node test/scripts/marked-reference.js <file.md | -e TEXT> [--options JSON] ' +
    '[--compare HTML | --compare-file FILE] [--package-dir DIR]\n');
  process.exit(2);
}

function versionKey(v) {
  return v.split('.').map((x) => parseInt(x, 10) || 0);
}
function newest(dirs) {
  return dirs.sort((a, b) => {
    const ka = versionKey(a), kb = versionKey(b);
    for (let i = 0; i < Math.max(ka.length, kb.length); i++) {
      if ((ka[i] || 0) !== (kb[i] || 0)) return (ka[i] || 0) - (kb[i] || 0);
    }
    return 0;
  }).pop();
}

function defaultPackageDir() {
  const root = path.join(os.homedir(), '.eco');
  if (!fs.existsSync(root)) return null;
  const vers = fs.readdirSync(root).filter((d) =>
    fs.existsSync(path.join(root, d, 'packages', 'elm-explorations', 'markdown')));
  if (vers.length === 0) return null;
  const base = path.join(root, newest(vers), 'packages', 'elm-explorations', 'markdown');
  const pv = fs.readdirSync(base).filter((d) => fs.existsSync(path.join(base, d, 'src')));
  return pv.length ? path.join(base, newest(pv)) : null;
}

function loadMarked(pkgDir) {
  const file = path.join(pkgDir, 'src', 'Elm', 'Kernel', 'Markdown.js');
  const js = fs.readFileSync(file, 'utf8');
  const start = js.indexOf('var _Markdown_marked = function() {');
  if (start < 0) throw new Error(`${file}: no _Markdown_marked`);
  // The IIFE ends at the first line that is exactly `}();` after the start.
  const endRe = /\n\}\(\);/g;
  endRe.lastIndex = start;
  const m = endRe.exec(js);
  if (!m) throw new Error(`${file}: no end of _Markdown_marked`);
  const code = js.slice(start, m.index + m[0].length) + '\n_Markdown_marked;';
  return vm.runInNewContext(code, {}, { filename: 'Markdown.js(marked)' });
}

function formatOptions(o) {
  const gfm = o.githubFlavored === undefined ? { tables: false, breaks: false } : o.githubFlavored;
  const g = gfm === null ? undefined : gfm;
  return {
    highlight: function (code, lang) { return code; },
    gfm: g,
    tables: g && g.tables,
    breaks: g && g.breaks,
    sanitize: o.sanitize === undefined ? true : o.sanitize,
    smartypants: o.smartypants === undefined ? false : o.smartypants,
  };
}

function main(argv) {
  let src = null, opts = {}, compare = null, pkgDir = null;
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const next = () => { if (i + 1 >= argv.length) usage(`${a} needs a value`); return argv[++i]; };
    if (a === '-e') src = next().replace(/\\n/g, '\n');
    else if (a === '--options') opts = JSON.parse(next());
    else if (a === '--compare') compare = next();
    else if (a === '--compare-file') compare = fs.readFileSync(next(), 'utf8');
    else if (a === '--package-dir') pkgDir = next();
    else if (a === '-h' || a === '--help') usage();
    else if (a.startsWith('-')) usage(`unknown option ${a}`);
    else if (src === null) src = fs.readFileSync(a, 'utf8');
    else usage(`unexpected argument ${a}`);
  }
  if (src === null) usage('no markdown given');
  pkgDir = pkgDir || defaultPackageDir();
  if (!pkgDir) usage('elm-explorations/markdown is not in ~/.eco; give --package-dir');
  const marked = loadMarked(pkgDir);
  const out = marked(src, formatOptions(opts));
  if (compare === null) {
    process.stdout.write(out);
    return 0;
  }
  let eco = compare;
  const wrapped = /^<div(?:\s[^>]*)?>([\s\S]*)<\/div>$/.exec(eco);
  if (wrapped) eco = wrapped[1];
  const norm = (s) => s.replace(/&#39;/g, '&#039;');
  const a = norm(out), b = norm(eco);
  if (a === b) {
    process.stdout.write('same\n');
    return 0;
  }
  let k = 0;
  while (k < a.length && k < b.length && a[k] === b[k]) k++;
  process.stdout.write(`differ at offset ${k}\nmarked: ${JSON.stringify(a)}\neco:    ${JSON.stringify(b)}\n`);
  return 1;
}

process.exit(main(process.argv.slice(2)));
