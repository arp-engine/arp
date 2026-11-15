// The original factories execute only in this test process. Production uses C++.
const fs = require('node:fs'), path = require('node:path'), vm = require('node:vm');
const assert = require('node:assert/strict'), cp = require('node:child_process');
const root = path.resolve(__dirname, '..');
const binary = path.resolve(process.argv[2] || 'build/win-vulkan-debug/arp_jimao_native_geometry_tests.exe');
const sha = '9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code = fs.readFileSync(path.join(root, 'web/source/original.cpu.js'), 'utf8');
assert(code.startsWith('// Source SHA256: ' + sha));
const marker = 'window.JimaoSource={';
assert.equal(code.split(marker).length, 2);
code = code.replace(marker, marker + 'geometry:{$e,Wi,p3,ot,cn,Nc,mr,g1,pr,la,Uc,Fn,us,Ge,eo,ev,gr,vr,kb,Ib},');
const sandbox = {console, performance, setTimeout, clearTimeout, URLSearchParams, AbortController,
  document: {getElementById() {return null;}}, window: {addEventListener() {}}, navigator: {}, location: {search: ''}};
vm.runInNewContext(code, sandbox);
const source = sandbox.window.JimaoSource, g = source.geometry, random = source.rng(74193);
const commands = [], expected = [], categories = {}, profiles = [];
function add(category, args, mesh) {
  commands.push(args.join(' ')); categories[category] = (categories[category] || 0) + 1;
  const p = mesh.attributes.position.array, n = mesh.attributes.normal.array, uv = mesh.attributes.uv?.array;
  const result = [p.length / 3, mesh.index ? mesh.index.count : 0];
  for (let i = 0; i < p.length / 3; i++) result.push(...p.slice(i * 3, i * 3 + 3), ...n.slice(i * 3, i * 3 + 3), ...(uv?uv.slice(i * 2, i * 2 + 2):[0,0]));
  if (mesh.index) result.push(...mesh.index.array);
  expected.push(result); profiles.push('mesh'); mesh.dispose();
}
for (const [w,h,d] of [[2,3,4],[.01,.012,.02],[.00015,.0002,.0003],[7.37,2.19,1.87]])
  for (const bottom of [0,1]) for (const bevel of [0,.0001,.02,.7]) {
    const anchor = bottom ? 'bottom' : 'center';
    add('box', ['box',w,h,d,bevel,bottom], g.$e(w,h,d,anchor));
    add('rounded', ['rounded',w,h,d,bevel,bottom], g.Wi(w,h,d,bevel,anchor));
    add('chamfer', ['chamfer',w,h,d,bevel,bottom], g.p3(w,h,d,bevel,anchor));
    add('cargochamfer',['cargochamfer',w,h,d,bevel,bottom],g.Ge(w,h,d,bevel,anchor));
  }
for (let i = 0; i < 60; i++) {
  const w = random.range(.01,9), h = random.range(.01,9), d = random.range(.01,9), r = random.range(.001,1), bottom = i % 2;
  const anchor = bottom ? 'bottom' : 'center';
  add('rounded', ['rounded',w,h,d,r,bottom], g.Wi(w,h,d,r,anchor));
  add('chamfer', ['chamfer',w,h,d,r,bottom], g.p3(w,h,d,r,anchor));
}
for(const [w,h,d] of [[.655,.19,.3],[2,3,4],[.00015,.0002,.0003],[7.37,2.19,1.87]])
  for(const [sx,sy,sz] of [[1,2,3],[3,3,3],[4,5,4],[7,3,5]])
    for(const radius of [0,.03,.7])for(const bottom of [0,1])for(const face of [-1,0,1,2,3,4,5]) {
      const weld=face===3?1:0,deform=weld,mesh=g.eo(w,h,d,radius,sx,sy,sz,bottom?'bottom':'center');
      if(face>=0)g.ev(mesh,face);
      if(deform){const p=mesh.attributes.position;for(let i=0;i<p.count;i++)p.setZ(i,p.getZ(i)+.02*Math.sin(p.getX(i)*1.3)*Math.cos(p.getY(i)*.7));}
      if(weld)g.gr(mesh);
      add('segmented',['segmented',w,h,d,radius,sx,sy,sz,bottom,face,weld,deform],mesh);
    }
for(const points of [[[0,0,0],[1,0,0]],[[.3,.2,-.1],[-.25,.4,1],[.6,-.7,.2]],[[0,0,0],[0,0,0],[1,1,1]]])
  for(const width of [[.009,.001,0],[0,.03,0],[.02,.01,-.01]])for(const doubleSurface of [0,1])
    add('ribbon',['ribbon',points.length,...width,doubleSurface,...points.flat()],g.vr(points,width,!!doubleSurface));
add('sea',['sea'],g.kb({}, {detail:null,detailN:null}).mesh.geometry);
add('apron',['apron'],g.Ib({}, {marks:{image:{width:1024}},mask:{image:{width:512}}}).mesh.geometry);
add('quay',['quay'],g.kb({}, {detail:null,detailN:null}).skirt.geometry);
for (const top of [0,.02,.4,2]) for (const bottom of [0,.03,.7]) {
  if (top + bottom === 0) continue;
  for (const height of [.01,1.93]) for (const segments of [3,7,16]) for (const open of [0,1]) for (const anchor of [0,1])
    add('cylinder', ['cylinder',top,bottom,height,segments,open,anchor], g.ot(top,bottom,height,segments,!!open,anchor?'bottom':'center'));
}
for (let i=0;i<24;i++) {
  const w=random.range(.001,10), h=random.range(.001,7);
  for (const world of [0,1]) add('plane',['plane',w,h,world],world?g.Nc(w,h):g.cn(w,h));
  const segments=1+i%8;add('panel',['panel',w,h,segments],g.pr(w,h,segments));
}
for(const sx of [1,3,6,13])for(const sy of [1,3,5])for(const deform of [0,1]){
  const w=3.17,h=2.63,mesh=new source.THREE.PlaneGeometry(w,h,sx,sy);
  if(deform){const p=mesh.attributes.position;for(let i=0;i<p.count;i++)p.setZ(i,.02*Math.sin(p.getX(i)*1.3)*Math.cos(p.getY(i)*.7));mesh.computeVertexNormals();}
  add('planegrid',['planegrid',w,h,sx,sy,deform],mesh);
}
for (const width of [1,3,10,17]) for (const height of [1,2,6])
  for (const [phi,theta,length] of [[2*Math.PI,0,Math.PI],[Math.PI,0,Math.PI/2],[5.1,.21,1.7],[2*Math.PI,.3,Math.PI]]) {
    const r=random.range(.01,3);add('sphere',['sphere',r,width,height,phi,theta,length],g.mr(r,width,height,phi,theta,length));
  }
for (let i=0;i<40;i++) {
  const count=2+i%10, points=Array.from({length:count},(_,j)=>[random.range(0,.8),j*.231]);
  if (i%3===0) points[0][0]=0;
  const segments=3+i%18;add('lathe',['lathe',count,segments,...points.flat()],g.g1(points,segments));
}
for(const points of [[[0,0],[.1,0],[.1,.2],[.2,.3],[0,.3]],
    [[.2,0],[.3,.1],[.3,.1],[.3,.4],[.2,.5]],[[0,0],[0,0],[.0000001,.1],[.2,.2],[0,.3]]])
  for(const segments of [3,8,16,22])
    add('revolved',['revolved',points.length,segments,...points.flat()],g.us(points,segments));
const map = (mode) => (u,v,t,i) => mode===0 ? [u,v,t] : mode===1 ? [t,u*(1+t*.02),v+i*.03] : [u*Math.cos(t),v+.2*t,u*Math.sin(t)];
for (let mode=0;mode<3;mode++) for (const closed of [0,1]) for (const inward of [0,1]) for (const caps of [0,1]) for (const hasCenter of [0,1]) {
  const points=[[-.5,0],[-.4,.06],[-.2,.06],[-.1,0],[.2,0],[.3,.06],[.5,.06]], stations=[-.7,.2,.9,1.7];
  const center=[.03,.02,.11];
  add('loft',['loft',points.length,stations.length,mode,closed,inward,caps,hasCenter,...center,...points.flat(),...stations],
    g.la(points,stations,map(mode),{closed:!!closed,inward:!!inward,caps:!!caps,center:hasCenter?center:null}));
}
for(const points of [[[0,0,0],[1,0,0]],[[0,0,0],[0,1,0]],[[0,0,0],[.4,.1,.2],[.8,.3,.5],[1.3,.1,.7]],
    [[0,0,0],[3,2,1],[1,3,2],[-1,2,3]],[[0,0,0],[30,20,10],[10,30,20],[-10,20,30]]])
  for(const closed of [0,1])for(const tension of [0,.5,.17]) {
    const radius=.03,radial=7;
    add('tube',['tube',points.length,radius,radial,closed,tension,...points.flat()],g.Fn(points,radius,radial,!!closed,tension));
  }
for(let i=0;i<32;i++) {
  const points=Array.from({length:3+i%7},(_,j)=>[j*.7,random.range(-.5,.5),random.range(-.6,.6)]);
  const radius=random.range(.01,.13),radial=3+i%10,closed=i%2,tension=i%3===0?0:.5;
  add('tube',['tube',points.length,radius,radial,closed,tension,...points.flat()],g.Fn(points,radius,radial,!!closed,tension));
}
for (let i=0;i<80;i++) {
  const start=random.range(-5,0), end=random.range(.01,5), pitch=random.range(.1,.4), depth=random.range(.01,.08), flat=pitch*.22,ramp=pitch*.13,origin=i%2?start:random.range(-3,3);
  const profile=g.Uc(start,end,pitch,depth,flat,ramp,origin);
  commands.push(['corrugation',start,end,pitch,depth,flat,ramp,origin].join(' '));
  expected.push([profile.length,...Array.from(profile).flat()]); profiles.push('profile');
  categories.corrugation=(categories.corrugation||0)+1;
}
const wasm=binary.endsWith('.js');
const run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{input:commands.join('\n')+'\n',encoding:'utf8',maxBuffer:128*1024*1024});
assert.equal(run.status,0,run.stderr);
const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,expected.length);
let maximumError=0,maximumRelativeError=0,values=0,indices=0;
for(let i=0;i<lines.length;i++) {
  const actual=lines[i].trim().split(/\s+/).map(Number), want=expected[i];
  assert.equal(actual.length,want.length,`shape ${commands[i]}: ${actual.length} vs ${want.length}`);
  const indexStart=profiles[i]==='mesh'?2+want[0]*8:want.length;
  for(let j=0;j<want.length;j++) {
    const error=Math.abs(actual[j]-want[j]),relative=error/Math.max(1,Math.abs(want[j]));
    if(j<2 && profiles[i]==='mesh' || j>=indexStart) {assert.equal(actual[j],want[j],`topology ${commands[i]} field ${j}`);indices++;}
    else {
      const tolerance=profiles[i]==='profile'?2e-12:2e-6;
      assert(Number.isFinite(actual[j])&&relative<=tolerance,`${commands[i]} field ${j}: ${actual[j]} vs ${want[j]} (error ${error})`);
      maximumError=Math.max(maximumError,error);maximumRelativeError=Math.max(maximumRelativeError,relative);values++;
    }
  }
}
const report={type:'JimaoNativeGeometryDifferential',contractVersion:1,sourceSha256:sha,success:true,binary,
  factories:categories,cases:commands.length,attributeValues:values,exactTopologyValues:indices,maximumError,maximumRelativeError,
  platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false,renderDocValidated:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');
console.log(JSON.stringify(report,null,2));
