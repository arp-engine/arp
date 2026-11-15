// Build-only construction recorder. A Geometry has no vertex or pixel storage.
// Custom hulls remain named, parameterized C++ generators in the runtime.
const fs = require('node:fs'), path = require('node:path'), vm = require('node:vm');
const acorn = require('acorn');
const { root, identity, declarations, yaml } = require('./authoring_source.cjs');
class V {
  constructor(x=0,y=0,z=0) { this.set(x,y,z);this.isVector3=true; }
  set(x,y,z){this.x=x;this.y=y;this.z=z;return this;}
  clone(){return new V(this.x,this.y,this.z);}
  copy(v){return this.set(v.x,v.y,v.z);}
  add(v){return this.set(this.x+v.x,this.y+v.y,this.z+v.z);}
  sub(v){return this.set(this.x-v.x,this.y-v.y,this.z-v.z);}
  addVectors(a,b){return this.copy(a).add(b);}
  subVectors(a,b){return this.copy(a).sub(b);}
  multiplyScalar(s){return this.set(this.x*s,this.y*s,this.z*s);}
  addScaledVector(v,s){return this.set(this.x+v.x*s,this.y+v.y*s,this.z+v.z*s);}
  dot(v){return this.x*v.x+this.y*v.y+this.z*v.z;}
  cross(v){const a=this.clone();return this.set(a.y*v.z-a.z*v.y,a.z*v.x-a.x*v.z,a.x*v.y-a.y*v.x);}
  crossVectors(a,b){return this.copy(a).cross(b);}
  lengthSq(){return this.dot(this);}
  length(){return Math.sqrt(this.lengthSq());}
  normalize(){const l=this.length();return this.multiplyScalar(l===0?1:1/l);}
  distanceTo(v){return this.clone().sub(v).length();}
  negate(){return this.multiplyScalar(-1);}
  lerp(v,t){return this.set(this.x+(v.x-this.x)*t,this.y+(v.y-this.y)*t,this.z+(v.z-this.z)*t);}
  lerpVectors(a,b,t){return this.copy(a).lerp(b,t);}
  toArray(){return [this.x,this.y,this.z];}
}
class Q {
  constructor(){this.q=[0,0,0,1];}
  setFromUnitVectors(a,b){let w=a.dot(b)+1;const v=new V();
    if(w<Number.EPSILON){w=0;Math.abs(a.x)>Math.abs(a.z)?v.set(-a.y,a.x,0):v.set(0,-a.z,a.y);}
    else v.crossVectors(a,b);
    const l=Math.hypot(v.x,v.y,v.z,w);this.q=[v.x/l,v.y/l,v.z/l,w/l];return this;}
}
class Matrix {
  compose(p,q,s){this.op=['trq',p.toArray(),q.q.slice(),s.toArray()];return this;}
  makeBasis(a,b,c){this.op=['basis',a.toArray(),b.toArray(),c.toArray(),[0,0,0]];return this;}
  setPosition(x,y,z){if(this.op[0]!=='basis')throw Error('JIMAO-BACKDROP-MATRIX');this.op[4]=[x,y,z];return this;}
}
class Geometry {
  constructor(kind,args=[]){this.kind=kind;this.args=args;this.transforms=[];}
  rotateX(v){this.transforms.push(['rx',v]);return this;}
  rotateY(v){this.transforms.push(['ry',v]);return this;}
  rotateZ(v){this.transforms.push(['rz',v]);return this;}
  translate(x,y,z){this.transforms.push(['t',x,y,z]);return this;}
  scale(x,y,z){this.transforms.push(['s',x,y,z]);return this;}
  applyMatrix4(m){this.transforms.push(structuredClone(m.op));return this;}
  applyQuaternion(q){this.transforms.push(['trq',[0,0,0],q.q.slice(),[1,1,1]]);return this;}
}
class Node {
  constructor(){this.position=new V();this.rotation=new V();this.scale=new V(1,1,1);this.children=[];this.userData={};this.name='';}
  add(n){this.children.push(n);return this;}
}
const plain=(v)=>v instanceof V?v.toArray():Array.isArray(v)?v.map(plain):v&&typeof v==='object'?
  Object.fromEntries(Object.entries(v).map(([k,x])=>[k,plain(x)])):v;
class Batch {
  constructor(){this.parts=[];this.tris=0;}
  add(material,geometry,tint=null){if(!geometry)return;if(Array.isArray(geometry)){geometry.forEach(g=>this.add(material,g,tint));return;}
    if(!(geometry instanceof Geometry))throw Error('JIMAO-BACKDROP-NON-SYMBOLIC-GEOMETRY');
    if(this.remap){const remapped=this.remap(material,tint);if(!remapped)return;[material,tint]=remapped;
      if(this.dz)geometry.translate(0,0,this.dz);}
    const {palette,...recipe}=geometry;
    this.parts.push({material,geometry:plain(recipe),tint,...(palette?{tintMode:palette}:{}),
      ...(this.remap&&this.minSize?{minimumDimension:this.minSize}:{})});}
  build({cast=true,recv=true}={}){const n=new Node();n.parts=this.parts.map(p=>({...p,cast,receive:recv}));this.parts=[];return n;}
}
let hull=0;
class Hull {
  constructor(){this.band=hull++;}
  quad(){} // The hull's loops execute in SourceBackdropGeometry, never exported.
  geo(){if(this.band>1)throw Error('JIMAO-BACKDROP-HULL-COUNT');return new Geometry('shipHull',[this.band]);}
}
class Lamps {
  constructor(){this.parts=[];this.uTime={value:0};}
  add(geometry,color,period=0,phase=0,duty=.5){if(geometry)this.parts.push({geometry:plain(geometry),color,period,phase,duty});}
  build(){if(!this.parts.length)return null;const n=new Node();n.lamps=this.parts.splice(0);return n;}
}
let materialId=0;const materials=new Map();
const material=(name,options={})=>{const key=JSON.stringify([name,options]);if(!materials.has(key)){
  const m={name,...options};Object.defineProperty(m,'uuid',{value:++materialId});materials.set(key,m);}return materials.get(key);};
const mats={get:material,emissive:(color,gain)=>({emission:{color,gain}}),
  decal:(name)=>({material:{decal:name},aspect:1}),
  label:(text,options)=>({material:{label:text,options},aspect:6})};
const primitive=kind=>(...args)=>new Geometry(kind,args);
class Capsule extends Geometry {constructor(...args){super('capsule',args);}}
class Color {constructor(value){const linear=x=>x<.04045?x*.0773993808:Math.pow(x*.9478672986+.0521327014,2.4);this.r=linear((value>>16&255)/255);this.g=linear((value>>8&255)/255);this.b=linear((value&255)/255);}}
class EmptyAttribute {constructor(values){if(values.length)throw Error('JIMAO-BACKDROP-VERTEX-EXPORT-FORBIDDEN');}}
class SkylineGeometry extends Geometry {constructor(){super('skylineContainers',[]);}setAttribute(){return this;}}
const context={Math,W:V,Lt:Q,Ye:Matrix,wt:Node,io:Batch,D1:Hull,so:(i,n,o={})=>i.mats.get(n,{vertexColors:true,...o}),
  Wi:primitive('roundedBox'),$e:primitive('box'),ot:primitive('cylinder'),rn:class extends Geometry{constructor(...a){super('plane',a);}},
  Na:class extends Geometry{constructor(...a){super('octahedron',a);}},U0:Capsule,
  Ve:Color,nt:SkylineGeometry,He:EmptyAttribute,
  ul:(...args)=>new Geometry('shipPatch',args),
  i:{mats},lamps:new Lamps()};
const symbols=['_t','al','hb','gR','ub','I1','t0','rl','uv','P1','fb','hv','Ee','xt','Ke','jt','kr','ua','ll','ns',
  'Bn','Bt','is','Di','fv','ai','On','wo','Xi','ks','wn','Ms','En','cl',
  'rt','vR','Eo','qn','xR','Fs','Vc','gb','yR','hs','Tf','Bo','bR','fn','ha','hl','z1','vb','dv','k1','yb','L1','_b','bb','mb'];
// Replace only the geometry-attribute writer and the skyline paint callback;
// source loops still consume their original RNG sequence. The runtime owns
// those two procedural algorithms, identified by stable recipe operators.
let skyline=declarations(['Mb']);const skyAst=acorn.parse(skyline,{ecmaVersion:'latest'});const edits=[];
function rewrite(n){if(!n||typeof n!=='object')return;
  if(n.type==='FunctionDeclaration'&&n.id.name==='d')edits.push([n.body.start,n.body.end,'{}']);
  if(n.type==='VariableDeclarator'&&n.id.name==='c'&&n.init.type==='ArrowFunctionExpression')edits.push([n.init.start,n.init.end,
    '(D,C)=>{if(!D)return;if(Array.isArray(D)){D.forEach(g=>c(g,C));return;}D.palette="Skyline";t.add(n,D,C);}']);
  for(const [k,v]of Object.entries(n))if(k!=='start'&&k!=='end'){if(Array.isArray(v))v.forEach(rewrite);else rewrite(v);}}
rewrite(skyAst);if(edits.length!==2)throw Error('JIMAO-BACKDROP-AUTHORING-AST-CONTRACT');
for(const [a,b,replacement]of edits.sort((a,b)=>b[0]-a[0]))skyline=skyline.slice(0,a)+replacement+skyline.slice(b);
vm.runInNewContext(declarations(symbols)+'\n'+skyline+'\nglobalThis.crane=z1(i,lamps);globalThis.ship=vb(i,lamps);globalThis.skyline=Mb(i,lamps);globalThis.beacons=lamps.build();',context,{timeout:10000});
const records=[];
function record(node,parent=-1){const id=records.length;records.push({parent,name:node.name,position:node.position.toArray(),rotation:node.rotation.toArray(),scale:node.scale.toArray(),
  parts:node.parts||[],lamps:node.lamps||[]});for(const c of node.children)record(c,id);return id;}
record(context.crane.root);record(context.ship.root);if(context.beacons)record(context.beacons);record(context.skyline.root);
// Aspect-dependent dimensions are explicit runtime rules, evaluated against
// the same native Canvas label/decal metadata that creates their material.
let craneLabels=0;
for(const node of records)for(const p of node.parts){
  if(p.material.label==='几猫04号')p.dimensionRule=craneLabels++<2?'CraneBoom':'CraneLeg';
  else if(p.material.label==='几猫撤离艇')p.dimensionRule='ShipName';
  else if(p.material.decal==='logo_a')p.dimensionRule='CraneLogo';
  else if(p.material.decal==='logo_b')p.dimensionRule='ShipLogo';
}
const data={type:'JimaoBackdropRecipes',contractVersion:1,sourceSha256:identity,runtimeGeneration:'C++/Slang',
  containsGeneratedVertices:false,containsGeneratedPixels:false,nodes:records,
  colliders:[...context.crane.colliders,...context.ship.colliders].map(c=>({...c,surface:'metal'}))};
fs.writeFileSync(path.join(root,'assets/backdrop-recipes.yaml'),yaml(data)+'\n');
console.log(`Authored ${records.length} backdrop groups, ${records.reduce((n,r)=>n+r.parts.length,0)} construction recipes; no vertex/pixel payloads.`);
