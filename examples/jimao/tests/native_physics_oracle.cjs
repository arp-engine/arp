// Test-only oracle. Production targets must not load the original JS or Three.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm'),assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]||'build/jimao-native/arp_jimao_native_physics_tests.exe');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
const code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
assert(code.startsWith('// Source SHA256: '+sha));
const math=Object.create(Math),sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''},Math:math};
vm.runInNewContext(code,sandbox);
const source=sandbox.window.JimaoSource,T=source.THREE,world=source.physics({}),random=source.rng(74193);
const V=(p)=>new T.Vector3(...p),commands=[],expected=[],categories={};
function add(category,args,result){commands.push(args.join(' '));expected.push(result.flat(Infinity));categories[category]=(categories[category]||0)+1;}
function coord(v){return [v.x,v.y,v.z];}
const boxes=[];
function box(a,b,flags=[false,false,false],surface='metal'){
 const reference=world.addBox(a,b,{surface,noNav:flags[0],bulletOnly:flags[1],playerOnly:flags[2]});boxes.push(reference);
 add('boxes',['box',...a,...b,surface,...flags.map(Number)],[boxes.length-1]);
}
// Reversed endpoints, stacked floors/ceilings, step threshold, all semantic flags.
box([1,2,1],[2,0,-1]);box([-4,0,-2],[-2,.42,2],[],'wood');
box([-8,2,-2],[-6,2.5,2]);box([3,0,-5],[4,3,5],[false,true,false]);
box([6,0,-5],[7,3,5],[false,false,true]);box([10,0,-5],[11,3,5],[true,false,false]);
for(let i=0;i<70;i++){
 const a=[random.range(-37,26),random.range(-.2,2),random.range(-29,27)];
 box(a,[a[0]+random.range(.1,6),a[1]+random.range(.1,4),a[2]+random.range(.1,5)],
 [i%17===0,i%19===0,i%23===0],i%2?'metal':'wood');
}
function ray(o,d,max=500){
 const hit=world.raycast(V(o),V(d),max);
 add('rays',['ray',...o,...d,max],hit?['hit',hit.dist,...coord(hit.point),...coord(hit.normal),hit.surface,hit.box?boxes.indexOf(hit.box):-1]:['miss']);
}
for(const o of [[0,1,0],[1.5,1,0],[1,1,0],[31,1,0],[30,1,0],[-3,.42,0],[0,0,0]])
 for(const d of [[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,0],[.6,-.8,0]])ray(o,d);
for(let i=0;i<1500;i++){
 const o=[random.range(-42,42),random.range(-2,10),random.range(-35,35)],d=[random.range(-1,1),random.range(-1,1),random.range(-1,1)];
 if(i%4===0)d[i%3]=0;
 ray(o,d,random.range(0,150));
}
function move(p,v,dt,radius=.32,height=1.8,step=true){
 const position=V(p),velocity=V(v),contact=world.moveCapsule(position,velocity,dt,radius,height,step);
 add('capsules',['move',...p,...v,dt,radius,height,Number(step)],
 [...coord(position),...coord(velocity),+contact.onGround,+contact.hitWall,+contact.hitCeil,contact.surface]);
 return [coord(position),coord(velocity)];
}
for(const p of [[.8,0,0],[1.5,0,0],[-4.4,0,0],[-3,.42,0],[-7,0,0],[30.1,0,0],[31,0,0]])
 for(const v of [[2,-1,0],[0,10,0],[-3,-5,2],[0,0,0]])for(const step of [true,false])move(p,v,.1,.32,1.8,step);
for(let i=0;i<1000;i++)move([random.range(-40,34),random.range(-2,6),random.range(-31,29)],
 [random.range(-12,12),random.range(-15,10),random.range(-12,12)],random.range(0,.15),random.range(.2,.65),random.range(1,2.3),i%2===0);
// Accumulated trajectory catches changes in substep or contact iteration ordering.
let p=[-32,0,6],v=[0,0,0];
for(let frame=0;frame<1200;frame++)[p,v]=move(p,[Math.sin(frame*.03)*6.4,v[1]-21/60,Math.cos(frame*.03)*6.4],1/60);
for(let i=0;i<250;i++){
 const x=random.range(-45,45),z=random.range(-35,35),ceiling=random.range(-1,8);
 add('heights',['height',x,z,ceiling],[world.groundHeight(x,z,ceiling)]);
 const a=[x,random.range(.2,3),z],b=[random.range(-40,35),random.range(.2,3),random.range(-32,30)];
 add('visibility',['los',...a,...b],[+world.lineOfSight(V(a),V(b))]);
}
function grid(){add('grid',['grid'],[Array.from(world.nav._grid().blocked).join('')]);}
grid();
for(let i=0;i<500;i++){
 const a=[random.range(-45,40),0,random.range(-40,38)],b=[random.range(-42,38),0,random.range(-36,34)];
 add('walkability',['walk',a[0],a[2]],[+world.nav.isWalkable(a[0],a[2])]);
 add('navigation-lines',['clear',...a,...b],[+world.nav.clearLine(V(a),V(b))]);
 const result=world.nav.findPath(V(a),V(b));
 add('paths',['path',...a,...b],result?[result.length,...result.map(coord)]:['none']);
}
// Grid rebuild after removing a live box and after removing it again.
world.removeBox(boxes[0]);add('removals',['remove',0],['removed']);grid();
world.removeBox(boxes[0]);add('removals',['remove',0],['removed']);grid();
for(const seed of [0,1,1337,4294967295,2147483648]){
 const rng=source.rng(seed),values=Array.from({length:1000},()=>rng()),fork=rng.fork();
 add('random-streams',['random',seed,1000],[...values,fork(),rng.int(-7,11),rng.sign()]);
}
for(let i=0;i<100;i++){
 const center=[random.range(-45,40),0,random.range(-35,33)],radius=random.range(0,20),seed=Math.floor(random()*4294967296);
 math.random=source.rng(seed);
 add('random-points',['randomPoint',...center,radius,seed],coord(world.nav.randomPoint(V(center),radius)));
}
const run=cp.spawnSync(binary,['--oracle'],{input:commands.join('\n')+'\n',encoding:'utf8',maxBuffer:32*1024*1024});
assert.equal(run.status,0,run.stderr);
const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,expected.length);
let maximumError=0,numericValues=0;
for(let i=0;i<lines.length;i++){
 const actual=lines[i].trim().split(/\s+/),want=expected[i];
 assert.equal(actual.length,want.length,`shape: ${commands[i]}\n${lines[i]}\n${want}`);
 for(let j=0;j<want.length;j++){
  if(typeof want[j]==='string')assert.equal(actual[j],want[j],`${commands[i]} field ${j}`);
  else{
   const value=Number(actual[j]),error=Math.abs(value-want[j]);numericValues++;maximumError=Math.max(maximumError,error);
   assert(Number.isFinite(value)&&error<=2e-11*Math.max(1,Math.abs(want[j])),`${commands[i]} field ${j}: ${value} vs ${want[j]}`);
  }
 }
}
const report={type:'JimaoNativePhysicsDifferential',contractVersion:1,sourceSha256:sha,success:true,
 binary,cases:commands.length,numericValues,maximumError,categories,productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');
console.log(JSON.stringify(report,null,2));
