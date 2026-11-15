// Build-only authoring compiler. Records construction parameters, never pixels,
// mesh attributes, source-game execution bytecode or native rendering objects.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm'),crypto=require('node:crypto');
const acorn=require('acorn');
const root=path.resolve(__dirname,'..');
const source=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
const identity='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
if(!source.startsWith('// Source SHA256: '+identity))throw Error('JIMAO-LEVEL-SOURCE-IDENTITY');
const ast=acorn.parse(source,{ecmaVersion:'latest'}),functions=new Map(),declarations=new Map();
function walk(n){if(!n||typeof n!=='object')return;
 if(n.type==='FunctionDeclaration')functions.set(n.id.name,source.slice(n.start,n.end));
 if(n.type==='VariableDeclaration')for(const d of n.declarations)if(d.id.type==='Identifier')declarations.set(d.id.name,source.slice(n.start,n.end));
 for(const [k,v]of Object.entries(n))if(k!=='start'&&k!=='end'){if(Array.isArray(v))v.forEach(walk);else walk(v);}}
walk(ast);
class Triple{
 constructor(x=0,y=0,z=0){this.set(x,y,z);}
 set(x,y,z){this.x=x;this.y=y;this.z=z;return this;}
 toArray(){return [this.x,this.y,this.z];}
 clone(){return new Triple(this.x,this.y,this.z);}
 copy(v){return this.set(v.x,v.y,v.z);}
 add(v){this.x+=v.x;this.y+=v.y;this.z+=v.z;return this;}
 sub(v){this.x-=v.x;this.y-=v.y;this.z-=v.z;return this;}
 multiplyScalar(v){this.x*=v;this.y*=v;this.z*=v;return this;}
 distanceTo(v){return Math.hypot(this.x-v.x,this.y-v.y,this.z-v.z);}
 normalize(){return this.multiplyScalar(1/Math.hypot(this.x,this.y,this.z));}
}
const nodes=[],colliders=[],metal=[],stacks=[],lights=[];
class Node{
 constructor(geometry=null,material=null){this.geometry=geometry;this.material=material;this.position=new Triple();this.rotation=new Triple();this.scale=new Triple(1,1,1);this.children=[];this.parent=null;this.userData={};this.castShadow=false;this.receiveShadow=false;this.direction=null;nodes.push(this);}
 add(n){if(n.parent)throw Error('JIMAO-LEVEL-AUTHORING-REPARENT');n.parent=this;this.children.push(n);return this;}
}
class Geometry{
 constructor(kind,args){this.kind=kind;this.args=args;this.transforms=[];}
 rotateX(v){this.transforms.push(['rx',v]);return this;}
 rotateY(v){this.transforms.push(['ry',v]);return this;}
 rotateZ(v){this.transforms.push(['rz',v]);return this;}
 translate(...v){this.transforms.push(['t',...v]);return this;}
 clone(){const g=new Geometry(this.kind,this.args);g.transforms=this.transforms.slice();return g;}
}
class Shape{
 constructor(){this.points=[];this.holes=[];}
 moveTo(x,y){this.points.push([x,y]);}
 lineTo(x,y){this.points.push([x,y]);}
 closePath(){}
 absarc(x,y,r,start,end,clockwise){this.arc={x,y,r,start,end,clockwise};}
}
const geometry=(kind)=>(...args)=>new Geometry(kind,args);
class Extrusion extends Geometry{constructor(shape,options){super('extrusion',[shape,options]);}}
class Torus extends Geometry{constructor(...args){super('torus',args);}}
class PointLight extends Node{constructor(color,intensity,distance,decay){super();this.light={color,intensity,distance,decay};lights.push(this);}}
const staticRoot=new Node(),dynRoot=new Node();
function material(name,options={}){return {name,...options};}
const facade={staticRoot,dynRoot,metalRects:metal,updaters:[],G:{mats:{emissive:(color,gain)=>({name:'',emission:{color,gain}})}},M:material,MI:(name,opts={})=>material(name,{...opts,interior:true})};
facade.add=(g,m,o={})=>{const n=new Node(g,typeof m==='string'?material(m):m);n.castShadow=o.cast!==false;n.receiveShadow=o.recv!==false;
 if(o.p)n.position.set(...o.p);if(o.r)n.rotation.set(...o.r);(o.parent||staticRoot).add(n);return n;};
facade.box=(m,w,h,d,x,y,z,o={})=>facade.add(new Geometry(o.bevel?'roundedBox':'box',o.bevel?[w,h,d,o.bevel]:[w,h,d]),m,{...o,p:[x,y,z]});
facade.slab=(m,x,y,z,X,Y,Z,o={})=>facade.box(m,Math.abs(X-x),Math.abs(Y-y),Math.abs(Z-z),(x+X)/2,(y+Y)/2,(z+Z)/2,o);
facade.cyl=(m,r,h,x,y,z,o={})=>facade.add(new Geometry('cylinder',[o.rTop??r,r,h,o.seg||12,!!o.open]),m,
 {...o,p:[x,y,z],r:o.axis==='x'?[0,0,Math.PI/2]:o.axis==='z'?[Math.PI/2,0,0]:o.r||[0,0,0]});
facade.tube=(m,p,r=.03,o={})=>facade.add(new Geometry('tube',[p,r,o.radial||6,false,o.tension??.5]),m,o);
facade.rod=(m,a,b,r=.015,o={})=>{const A=new Triple(...a),B=new Triple(...b);const n=facade.add(new Geometry('cylinder',[r,r,A.distanceTo(B),o.seg||6,false]),m,o);
 n.position.copy(A).add(B).multiplyScalar(.5);n.direction=B.sub(A).normalize().toArray();return n;};
facade.ibeam=(m,axis,length,x,y,z,o={})=>{const g=new Node();g.position.set(x,y,z);if(o.r)g.rotation.set(...o.r);staticRoot.add(g);
 const depthAxis=o.depthAxis||(axis==='y'?'z':'y'),other=['x','y','z'].find(v=>v!==axis&&v!==depthAxis);
 const dims=(a,b,c)=>{const v={[axis]:a,[depthAxis]:b,[other]:c};return [v.x,v.y,v.z];};
 const depth=o.depth??.4,width=o.width??.2,tf=o.tf??.02,tw=o.tw??.012;
 for(const sign of [-1,1]){const p={x:0,y:0,z:0};p[depthAxis]=sign*(depth/2-tf/2);facade.add(new Geometry('box',dims(length,tf,width)),m,{parent:g,p:[p.x,p.y,p.z]});}
 facade.add(new Geometry('box',dims(length,depth-2*tf,tw)),m,{parent:g});return g;};
facade.col=(x,y,z,X,Y,Z,surface='concrete',options={})=>colliders.push({minimum:[x,y,z],maximum:[X,Y,Z],surface,...options});
facade.place=(name,x,z,yaw=0,options={},y=0,flags={})=>{const n=new Node();n.prop={name,options,flags};n.position.set(x,y,z);n.rotation.y=yaw;(flags.dynamic?dynRoot:staticRoot).add(n);return n;};
facade.stairs=(x,z,yaw=0,y=0,o={})=>{metal.push(Math.abs(Math.cos(yaw))>.5?[x-1.5,z-.5,x+1.5,z+.5]:[x-.5,z-1.5,x+.5,z+1.5]);return facade.place('stairs_metal',x,z,yaw,o,y);};
facade.catwalk=(x,z,yaw=0,y=0,o={},rails=[true,true])=>{const a=Math.abs(Math.cos(yaw))>.5?1.5:.6,b=a===1.5?.6:1.5;metal.push([x-a,z-b,x+a,z+b]);
 return facade.place('catwalk',x,z,yaw,{...o,rails:rails[0]?(rails[1]?'both':'left'):(rails[1]?'right':'none')},y);};
// Stacks retain the source loop and random consumption in the C++ runtime.
facade.stack=(x,z,layers,yaw=0,jitter=1)=>{stacks.push({x,z,layers,yaw,jitter});};
const face=(normal,spin=0)=>normal==='z+'?[0,0,0]:normal==='z-'?[0,Math.PI,0]:normal==='x+'?[0,Math.PI/2,0]:normal==='x-'?[0,-Math.PI/2,0]:normal==='y+'?[-Math.PI/2,0,spin]:(()=>{throw Error('JIMAO-LEVEL-LABEL-FACE')})();
facade.decal=(name,width,x,y,z,normal='z+',spin=0)=>{const n=new Node();n.label={decal:name,width};n.position.set(x,y,z);n.rotation.set(...face(normal,spin));staticRoot.add(n);return n;};
facade.label=(text,height,x,y,z,normal='z+',options={})=>{const n=new Node();n.label={text,height,options};n.position.set(x,y,z);n.rotation.set(...face(normal));staticRoot.add(n);return n;};
const context={W:Triple,wt:Node,Qe:Node,ji:Shape,or:Shape,rr:Extrusion,Ci:Torus,Qr:PointLight,
 Qi:(g,m,o={})=>{const n=new Node(g,m);n.castShadow=o.cast!==false;n.receiveShadow=o.recv!==false;return n;},
 $e:geometry('box'),Wi:geometry('roundedBox'),ot:geometry('cylinder'),ts:Math.PI/2,R1:.535,Math,
 level:facade};
const names=['Hc','Rn','ov','rv','Ka','Qa','Ef','e0','Sf','av','Lr','lv','hR','fR','ab','cb'];
const code=declarations.get('no')+'\n'+declarations.get('lb')+'\n'+names.map(n=>{if(!functions.has(n))throw Error(n);return functions.get(n);}).join('\n')+
 '\nhR(level);fR(level);globalThis.shed=ab(level);globalThis.quay=cb(level);';
vm.runInNewContext(code,context,{timeout:5000});
for(let i=0;i<3;++i)facade.place('relay_node',[1.5,-2,23][i],[7.5,-19.5,0][i],[.35,Math.PI/2*.9,-.2][i],{seed:i+1},i===1?.03:0);
// Tail of C1 before merge: explicit construction recipes, with no source merges.
context.lv(facade,20.4,-7.3,.2);
context.Lr(facade,[[-2,-27.5,1.2],[-2,-27.55,.08],[-1.4,-25.6],[-2.4,-23],[-1.9,-20.3]],.03,facade.MI('rubber'),.058);
context.Lr(facade,[[20.5,-7],[21.4,-4.9],[22.4,-2.6],[22.9,-.7]],.03);
const ids=new Map(nodes.map((n,i)=>[n,i]));
const records=nodes.map(n=>({parent:n.parent?ids.get(n.parent):-1,position:n.position.toArray(),rotation:n.rotation.toArray(),scale:n.scale.toArray(),articulated:n.userData.noMerge===true,
 ...(n.direction?{direction:n.direction}:{}),...(n.geometry?{geometry:n.geometry}:{}),...(n.material?{material:n.material}:{}),
 ...(n.prop?{prop:n.prop}:{}),...(n.label?{label:n.label}:{}),cast:n.castShadow,receive:n.receiveShadow}));
const c1=acorn.parse(functions.get('C1'),{ecmaVersion:'latest'}).body[0];
const metadataDeclaration=c1.body.body.find(n=>n.type==='VariableDeclaration'&&n.declarations[0].id.name==='d');
if(!metadataDeclaration)throw Error('JIMAO-LEVEL-METADATA-AST');
context.i={physics:{nav:null}};context.n=context.shed;context.s=context.quay;context.o=context.r=context.a=null;context.mt=(x,y,z)=>new Triple(x,y,z);
vm.runInNewContext(functions.get('C1').slice(metadataDeclaration.start,metadataDeclaration.end)+
 '\nglobalThis.metadata={start:d,objectives:v,spawns:y,zones:b,interiors:m,cinematic:A,cover:_,extraction:{position:s.extraction,radius:2.5}};',context);
function plain(v){if(v instanceof Triple)return v.toArray();if(Array.isArray(v))return v.map(plain);if(v&&typeof v==='object')return Object.fromEntries(Object.entries(v).filter(([k])=>k!=='object').map(([k,x])=>[k,plain(x)]));return v;}
const data={type:'JimaoLevelRecipes',contractVersion:1,sourceSha256:identity,sourceProgramSha256:crypto.createHash('sha256').update(source).digest('hex'),
 runtimeGeneration:'C++/Slang',containsGeneratedVertices:false,containsGeneratedPixels:false,nodes:records,colliders,metalRects:metal,stacks,
 physicsPolicy:{type:'BoundedEngineApron',contractVersion:1,status:'Prototype',sourceSemantics:'x<=30,y=0',
 minimum:[-40,-3.8,-30],maximum:[30,0,30],diagnostic:'JIMAO-PHYSICS-BOUNDED-APRON-PROTOTYPE'},
 lights:lights.map(n=>({position:n.position.toArray(),...n.light})),skylights:context.shed.skylights,metadata:plain(context.metadata)};
const {yaml}=require('./authoring_source.cjs');
fs.writeFileSync(path.join(root,'assets/level-recipes.yaml'),yaml(data)+'\n');
console.log(`Authored ${records.length} nodes, ${colliders.length} colliders and ${stacks.length} runtime stacks; no mesh or pixel payloads.`);
