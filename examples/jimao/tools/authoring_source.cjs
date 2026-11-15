// Build-time source inspection shared by the parameter-only authoring tools.
const fs = require('node:fs'), path = require('node:path'), acorn = require('acorn');
const identity = '9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
const root = path.resolve(__dirname, '..');
const source = fs.readFileSync(path.join(root, 'web/source/original.cpu.js'), 'utf8');
if (!source.startsWith('// Source SHA256: ' + identity)) throw Error('JIMAO-AUTHORING-SOURCE-IDENTITY');
const functions = new Map(), values = new Map();
function walk(n) {
  if (!n || typeof n !== 'object') return;
  if (n.type === 'FunctionDeclaration') functions.set(n.id.name, source.slice(n.start, n.end));
  if (n.type === 'VariableDeclarator' && n.id.type === 'Identifier' && n.init)
    values.set(n.id.name, source.slice(n.init.start, n.init.end));
  for (const [k, v] of Object.entries(n)) if (k !== 'start' && k !== 'end') {
    if (Array.isArray(v)) v.forEach(walk); else walk(v);
  }
}
walk(acorn.parse(source, { ecmaVersion: 'latest' }));
function declarations(names) {
  return names.map(n => {
    if (functions.has(n)) return functions.get(n);
    if (values.has(n)) return 'var ' + n + '=' + values.get(n) + ';';
    throw Error('JIMAO-AUTHORING-SYMBOL:' + n);
  }).join('\n');
}
function scalar(v) {
  if (typeof v === 'string') return JSON.stringify(v);
  if (typeof v === 'number' && !Number.isFinite(v)) throw Error('JIMAO-AUTHORING-NONFINITE');
  if (v === null || ['number', 'boolean'].includes(typeof v)) return String(v);
  throw Error('JIMAO-AUTHORING-SCALAR');
}
function yaml(v, indent = 0) {
  const p = ' '.repeat(indent);
  if (Array.isArray(v)) return v.length ? v.map(x => typeof x === 'object' && x !== null
    ? p + '-\n' + yaml(x, indent + 2) : p + '- ' + scalar(x)).join('\n') : p + '[]';
  if (v && typeof v === 'object') {
    const entries = Object.entries(v).filter(([, x]) => x !== undefined);
    return entries.length ? entries.map(([k, x]) => typeof x === 'object' && x !== null
      ? p + k + ':\n' + yaml(x, indent + 2) : p + k + ': ' + scalar(x)).join('\n') : p + '{}';
  }
  return p + scalar(v);
}
module.exports = { root, source, identity, declarations, yaml };
