// Offline, identity-pinned translation of the original pure synthesis recipes.
// Emits C++ expressions, never bytecode, a JS evaluator, or precomputed PCM.
const fs = require('node:fs'), path = require('node:path'), acorn = require('acorn');
const { root, identity, declarations } = require('./authoring_source.cjs');
const parse = s => acorn.parse(s, {ecmaVersion:'latest'});
const catalog = parse(declarations(['Go'])).body[0].declarations[0].init;
const entries = catalog.properties.map(p => [p.key.name, Object.fromEntries(p.value.properties.map(q => [q.key.name,q.value]))]);
const helpers = ['e_','t_','Jb','n_','$c','Pf'];
const names = [...new Set([...entries.map(([,v]) => v.gen.name), ...helpers])];
const stereo = new Set(['QR','e8','O8','H8','G8','Q8','eC']);
const source = parse(declarations(names));
const rename = n => n.replaceAll('$','dollar_');
let serial = 0, current = '';
function fail(n) {throw Error('JIMAO-AUDIO-TRANSLATION:'+current+':'+n.type+':'+JSON.stringify(n).slice(0,160));}
function literal(v) {if(typeof v==='number')return Number.isInteger(v)?v+'.0':String(v);if(typeof v==='boolean')return String(v);if(typeof v==='string')return JSON.stringify(v);throw Error('JIMAO-AUDIO-LITERAL');}
function sequenceCall(fn,args) {
  const ids=args.map(()=> '_argument'+serial++);
  return '([&]() { '+args.map((a,i)=>'auto&& '+ids[i]+' = '+a+'; ').join('')+'return '+fn+'('+ids.join(', ')+'); }())';
}
function expr(n,context='') {
  if(!n)return '';
  switch(n.type) {
  case 'Literal': if(n.value===null)return 'Coefficients{}'; return literal(n.value);
  case 'Identifier': return rename(n.name);
  case 'ArrayExpression': {
    if(!n.elements.length)return 'core::pmr::Vector<std::array<double, 3>>{&core::defaultCpuMemoryResource()}';
    const values=n.elements.map(x=>expr(x));
    if(context==='mix')return 'Mix{'+values.join(', ')+'}';
    return 'std::array{'+values.join(', ')+'}';
  }
  case 'ObjectExpression': return 'options({'+n.properties.map(p=>'{'+JSON.stringify(p.key.name)+', '+expr(p.value)+'}').join(', ')+'})';
  case 'MemberExpression':
    if(n.object.name==='Math'&&n.property.name==='PI')return 'pi';
    if(n.computed)return '('+expr(n.object)+')['+expr(n.property)+']';
    if(n.property.name==='length')return 'double(('+expr(n.object)+').size())';
    return expr(n.object)+'.'+rename(n.property.name);
  case 'NewExpression':
    if(n.callee.name!=='Float32Array'||n.arguments.length!==1)fail(n);
    return sequenceCall('buffer',n.arguments.map(x=>expr(x)));
  case 'CallExpression': {
    let fn=expr(n.callee), args=n.arguments.map((x,i)=>expr(x,n.callee.name==='Q1'&&i>0?'mix':''));
    if(n.callee.type==='MemberExpression'&&!n.callee.computed){
      const o=n.callee.object,p=n.callee.property.name;
      if(o.name==='Math'){if(p==='PI')fail(n);fn=({round:'jsRound',sign:'sign',min:'minimum',max:'maximum'}[p]||'std::'+p);}
      else if(o.name==='Float32Array'&&p==='from')fn='clone';
      else if(p==='forEach'){fn='forEach';args.unshift(expr(o));}
      else if(p==='map'){fn='map';args.unshift(expr(o));}
      else if(p==='push'){fn='append';args.unshift(expr(o));}
      else fail(n);
    }
    return sequenceCall(fn,args);
  }
  case 'BinaryExpression': {
    const id=serial++,a='_left'+id,b='_right'+id;
    const op=({'===':'==','!==':'!='})[n.operator]||n.operator;
    const value=['&','|','^'].includes(op)?'(toInt32('+a+') '+op+' toInt32('+b+'))':op==='>>'?'shiftRight('+a+', '+b+')':op==='%'?'std::fmod(double('+a+'), double('+b+'))':['+','-','*','/'].includes(op)?'double('+a+') '+op+' double('+b+')':a+' '+op+' '+b;
    return '([&]() { auto '+a+' = '+expr(n.left)+'; auto '+b+' = '+expr(n.right)+'; return '+value+'; }())';
  }
  case 'LogicalExpression': {
    if(context!=='discard')return '('+expr(n.left)+' '+n.operator+' '+expr(n.right)+')';
    if(n.operator!=='&&')fail(n);
    return '([&]() { if (bool('+expr(n.left)+')) { '+expr(n.right,'discard')+'; } return true; }())';
  }
  case 'ConditionalExpression': return '('+expr(n.test)+' ? '+expr(n.consequent)+' : '+expr(n.alternate)+')';
  case 'UnaryExpression': return '('+n.operator+expr(n.argument)+')';
  case 'UpdateExpression': return n.prefix?'('+n.operator+expr(n.argument)+')':'('+expr(n.argument)+n.operator+')';
  case 'AssignmentExpression': {
    const id=serial++,ref='_target'+id,v='_value'+id;
    const calculation=n.operator==='='?v:'double('+ref+') '+n.operator.slice(0,-1)+' '+v;
    return '([&]() { auto&& '+ref+' = '+expr(n.left)+'; auto '+v+' = '+expr(n.right)+'; '+ref+' = '+calculation+'; return '+ref+'; }())';
  }
  case 'SequenceExpression': return '('+n.expressions.map((x,i)=>expr(x,i+1<n.expressions.length?'discard':context)).join(', ')+')';
  case 'YieldExpression': return n.argument?expr(n.argument):'true';
  case 'ArrowFunctionExpression': case 'FunctionExpression': {
    const params=n.params.map(p=>'auto '+rename(p.name)).join(', ');
    return '[&]('+params+') '+(n.body.type==='BlockStatement'?stmt(n.body):'{ return '+expr(n.body)+'; }');
  }
  default: fail(n);
  }
}
function declaration(n) {
  return n.declarations.map(d=>{
    if(d.id.type!=='Identifier')fail(d);
    return 'auto '+rename(d.id.name)+' = '+expr(d.init)+';';
  }).join('\n');
}
function stmt(n) {
  switch(n.type) {
  case 'BlockStatement': return '{\n'+n.body.map(stmt).join('\n')+'\n}';
  case 'VariableDeclaration':return declaration(n);
  case 'ExpressionStatement':return expr(n.expression,'discard')+';';
  case 'ReturnStatement':return 'return '+expr(n.argument)+';';
  case 'ForStatement':return 'for ('+(n.init?declaration(n.init).replace(/;$/,''):'')+'; '+expr(n.test)+'; '+expr(n.update)+') '+stmt(n.body);
  case 'ForOfStatement': {
    const p=n.left.declarations[0].id;
    const binding=p.type==='ArrayPattern'?'['+p.elements.map(x=>rename(x.name)).join(', ')+']':rename(p.name);
    return 'for (auto '+binding+' : '+expr(n.right)+') '+stmt(n.body);
  }
  case 'IfStatement':return 'if ('+expr(n.test)+') '+stmt(n.consequent)+(n.alternate?' else '+stmt(n.alternate):'');
  case 'ContinueStatement':return 'continue;';
  case 'EmptyStatement':return ';';
  default:fail(n);
  }
}
// Function signatures are the reviewed boundary of this translator, not inferred
// from C++ implicit conversions or arbitrary source constructs.
const special={e_:['double','Rng','double','double','double','double'],t_:['double','Rng','double','double'],Jb:['double','double','double','double','double','double','Rng'],n_:['double','double','double'],dollar_c:['double','double','double'],Pf:['double','double','double']};
let output='// Generated from source '+identity+'. Do not edit.\n';
for(const n of source.body){
  if(n.type!=='FunctionDeclaration')fail(n);current=n.id.name;
  const name=rename(current),types=special[name];
  const params=n.params.map((p,i)=>(types?types[i]:i===0?'double':i===1?'Rng':'double')+' '+rename(p.name));
  if(!types)for(let i=n.params.length;i<3;++i)params.push(i===1?'Rng = {}':'double = 0');
  output+=(stereo.has(current)?'std::array<Samples, 2>':'Samples')+' '+name+'('+params.join(', ')+') '+stmt(n.body)+'\n';
}
const rates={ki:44100,Xn:32000,pl:22050};
function number(n){if(!n)return 0;if(n.type==='Literal')return n.value;if(n.type==='Identifier'&&rates[n.name])return rates[n.name];if(n.type==='MemberExpression'&&n.object.name==='Fr'&&n.property.name==='sr')return 32000;throw Error('JIMAO-AUDIO-CATALOG-VALUE');}
output+='static constexpr std::array<SourceSoundDefinition, '+entries.length+'> catalog_{{\n';
for(const [name,v] of entries){output+='{'+JSON.stringify(name)+', '+['n','sr','peak'].map(k=>number(v[k])).join(', ')+', SourceSoundBus::'+(v.bus?{near:'Near',world:'World',dry:'Dry',music:'Music'}[v.bus.value]:v.music?'Music':'Ambient')+', '+['max','pri','ref','roll'].map(k=>v[k]?number(v[k]):{max:4,pri:0,ref:3,roll:.6}[k]).join(', ')+', '+['loop','music','ir','boot'].map(k=>!!number(v[k])).join(', ')+'},\n';}
output+='}};\nSourceSynthesizedSound generate(unsigned index, unsigned variant, unsigned sampleRate) {\nswitch (index) {\n';
entries.forEach(([name,v],i)=>{output+='case '+i+': return finish('+rename(v.gen.name)+'(double(sampleRate), Rng(hash('+JSON.stringify(name)+') + variant * 7919u), double(variant)), catalog_['+i+'], sampleRate);\n';});
output+='default: throw core::DiagnosticError("JIMAO-AUDIO-UNKNOWN-RECIPE");\n}\n}\n';
fs.writeFileSync(path.join(root,'native/source_audio_recipes.generated.inc'),output);
console.log('Wrote '+entries.length+' native sound recipes and '+helpers.length+' synthesis helpers; validation deferred.');
