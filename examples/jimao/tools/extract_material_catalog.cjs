// Build-only AST inspection. This does not execute the game or generate pixels/meshes.
const fs = require('node:fs');
const acorn = require('acorn');
const assert = require('node:assert/strict');
const input = process.argv[2];
const text = fs.readFileSync(input, 'utf8');
const sha = '9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
assert(text.startsWith('// Source SHA256: ' + sha), 'Unexpected source provenance');
const ast = acorn.parse(text, { ecmaVersion: 2022 });
const names = ['c3','cA','kc','aa','uA','i1','u3','s1','o1','hA','r1','a1','Nt','Xa','l1'];
const declarations = new Map();
// Locate the single declaration statement with the catalog, then use only that lexical statement.
let statement;
function locate(node) {
  if (!node || typeof node !== 'object') return;
  if (node.type === 'VariableDeclaration' && node.declarations.some(d => d.id.name === 'c3' && d.init?.type === 'ObjectExpression' && d.init.properties[0]?.key?.name === 'asphalt')) {
    assert(!statement, 'Ambiguous catalog declaration'); statement = node;
  }
  for (const value of Object.values(node)) {
    if (Array.isArray(value)) value.forEach(locate);
    else if (value && typeof value === 'object') locate(value);
  }
}
locate(ast); assert(statement, 'Catalog not found');
declarations.clear();
for (const d of statement.declarations) if (names.includes(d.id.name)) declarations.set(d.id.name, d);
const scope = Object.create(null);
function evaluate(n, env) {
  switch (n.type) {
    case 'Literal':
      assert(['number','string','boolean'].includes(typeof n.value)); return n.value;
    case 'Identifier':
      assert(Object.hasOwn(env,n.name), 'Unknown catalog identifier '+n.name); return env[n.name];
    case 'UnaryExpression': {
      const value=evaluate(n.argument,env);
      if(n.operator==='!')return !value;
      if(n.operator==='-' && typeof value==='number')return -value;
      throw Error('Unsupported catalog unary operator');
    }
    case 'ArrayExpression': return n.elements.map(e=>evaluate(e,env));
    case 'ObjectExpression': {
      const result=Object.create(null);
      for(const p of n.properties) {
        if(p.type==='SpreadElement') { const v=evaluate(p.argument,env); assert(v && !Array.isArray(v) && typeof v==='object'); Object.assign(result,v); }
        else { assert(p.type==='Property' && !p.computed && !p.method && p.kind==='init');
          const key=p.key.type==='Identifier'?p.key.name:p.key.value;
          assert(typeof key==='string' && key!=='__proto__'); result[key]=evaluate(p.value,env); }
      }
      return result;
    }
    case 'CallExpression': {
      assert(n.callee.type==='Identifier' && ['Nt','Xa'].includes(n.callee.name));
      const fn=env[n.callee.name]; assert(fn?.type==='ArrowFunctionExpression' && fn.expression);
      assert(n.arguments.length<=fn.params.length);
      const local=Object.assign(Object.create(null),env);
      fn.params.forEach((p,i)=>{
        if(p.type==='Identifier')local[p.name]=evaluate(n.arguments[i],env);
        else { assert(p.type==='AssignmentPattern' && p.left.type==='Identifier');
          local[p.left.name]=evaluate(n.arguments[i]||p.right,env); }
      });
      return evaluate(fn.body,local);
    }
    default: throw Error('Non-declarative catalog expression: '+n.type);
  }
}
for(const name of names) {
  const d=declarations.get(name); assert(d,'Missing declaration '+name);
  if(['Nt','Xa'].includes(name)) { assert(d.init.type==='ArrowFunctionExpression'); scope[name]=d.init; }
  else scope[name]=evaluate(d.init,scope);
}
const kinds=['asphalt','concrete','brick','epoxy','paint','hazard','hull','galv','metal','brushed','rust','diamond','corrugated','chainlink','gunmetal','polymer','carbon','fabric','armor','wood','plastic','tarp','cardboard','rope','tire','glass','water'];
// Emit actual YAML, not JSON authoring. Only identifier keys and simple scalar/array values admitted.
const scalar=v=>Array.isArray(v)?'['+v.map(scalar).join(', ')+']':typeof v==='string'?(assert(/^[A-Za-z_][A-Za-z_0-9]*$/.test(v)),v):String(v);
let out='type: JimaoSourceMaterialCatalog\ncontractVersion: 1\nsourceSha256: '+sha+'\ngeneratorKinds: '+scalar(kinds)+'\n';
for(const [key,value] of [['textureSets',scope.c3],['materials',scope.l1]]) {
  out+=key+':\n';
  for(const [name,record] of Object.entries(value)) {
    out+='  '+name+':\n';
    for(const [field,v] of Object.entries(record))out+='    '+field+': '+scalar(v)+'\n';
  }
}
if(process.argv[3])fs.writeFileSync(process.argv[3],out);else process.stdout.write(out);
