// Test-only source oracle. Never linked, preloaded or fetched by a native entry.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const source=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
assert(source.startsWith('// Source SHA256: '+sha));
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(source,sandbox);const S=sandbox.window.JimaoSource,T=S.THREE,F=Math.fround;
const noise=S.noise().image.data;let hash=2166136261;
for(const b of noise)hash=Math.imul(hash^b,16777619)>>>0;
const wasm=binary.endsWith('.js');
const output=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{encoding:'utf8',maxBuffer:8*1024*1024});
assert.equal(output.status,0,output.stderr);const lines=output.stdout.trim().split(/\r?\n/);
assert.equal(+lines.shift(),hash,'full source noise bytes FNV1a');assert.equal(lines.length,24);
const sun=new T.DirectionalLight(S.sun.color,S.sun.intensity);
const fit=S.fitShadow(sun,new T.Vector3(-41,F(-.2),-33),new T.Vector3(37,32,31),new T.Vector3(-41,-3,-64),new T.Vector3(72,36,34));
const shadow=sun.shadow.camera;shadow.position.copy(sun.position);shadow.lookAt(sun.target.position);shadow.updateMatrixWorld(true);
const transpose=m=>[...Array(16)].map((_,i)=>m.elements[(i%4)*4+Math.floor(i/4)]);
let previous,numericValues=0,maximumNormalizedError=0,maximumAbsoluteError=0;
for(let i=0;i<24;i++){
 const eye=new T.Vector3(F((i-12)*.25),F(1.5+i%4),i%7);
 const focus=eye.clone().add(new T.Vector3(F((i%5-2)*.25),-.25,-1));
 const time=F(i*.125),dt=F(F(.0125)+F(F(i%3)*F(.005))),fov=54+i,viewFov=44+i%9;
 const width=960+i*16,height=540+i*8,aspect=F(width/height),fade=F(i%5*.125),ads=F(i%3*.25),flash=F(i%4*.25),damage=F(i%2*.5);
 const camera=new T.PerspectiveCamera(fov,aspect,.08,900);camera.position.copy(eye);camera.lookAt(focus);camera.updateMatrixWorld(true);
 const vp=new T.Matrix4().multiplyMatrices(camera.projectionMatrix,camera.matrixWorldInverse);
 const cameraData=[...transpose(camera.matrixWorldInverse),...transpose(camera.matrixWorldInverse),...eye.toArray(),time,fov,viewFov,aspect,1,...S.sun.dir.toArray(),fade,0,0,0,0];
 const pp=new Float32Array(128),put=(slot,a)=>pp.set(a,32+slot*4),t=S.postTune;
 pp.set(transpose(camera.matrixWorld),16);
 const projected=S.sun.dir.clone().multiplyScalar(500).add(eye).project(camera),direction=camera.getWorldDirection(new T.Vector3());
 const sunOn=direction.dot(S.sun.dir)>.05?1-T.MathUtils.clamp((Math.max(Math.abs(projected.x),Math.abs(projected.y))-1)/.3,0,1):0;
 const tan=Math.tan(fov*Math.PI/360);
 put(0,[...eye.toArray(),time]);put(1,[tan*aspect,tan,.08,900]);put(2,[1,t.key,t.minExposure,t.maxExposure]);
 put(3,[1,i<2?1:1-Math.exp(-dt/t.adaptTau),i<2?1:1-Math.exp(-dt/.12),aspect]);
 put(4,[projected.x*.5+.5,projected.y*.5+.5,sunOn,flash]);
 put(5,[...S.sun.color.toArray().map(c=>c*S.sun.intensity*t.volSunScale),0]);
 put(6,[...S.environment.fog.toArray().map(c=>c*t.volAmbient),fade]);
 put(7,[-5,0,-5,t.volInteriorDust]);put(8,[5,4,5,0]);put(9,[damage,0,ads,1]);
 put(10,[t.bloom,t.dirt,t.streak,t.flare]);put(11,[t.ca,t.vignette,t.grain,t.sharpen]);
 put(12,[t.agxMix,1,1,1]);put(13,[16,12,0,0]);put(14,[i?Math.min(.5,1/190/Math.max(dt,.001)):0,width,height,0]);
 pp.set(transpose(vp.clone().invert()),96);pp.set(transpose(previous||vp),112);previous=vp;
 const lighting=new Float32Array(64);lighting.set([fit.width,fit.height,fit.depth,16]);
 for(let j=0;j<6;j++)lighting.set([0,0,0,12,0,0,0,2],4+j*8);
 lighting.set([...S.sun.dir.toArray(),2048],52);lighting.set([...S.sun.color.toArray().map(c=>c*S.sun.intensity),0],56);
 lighting[60]=+(eye.x>-5&&eye.x<5&&eye.z>-5&&eye.z<5&&eye.y<4);
 const expected=[...cameraData,...pp,...transpose(shadow.matrixWorldInverse),shadow.left,shadow.right,shadow.bottom,shadow.top,shadow.near,shadow.far,fit.width,fit.height,...lighting];
 const actual=lines[i].trim().split(/\s+/).map(Number);assert.equal(actual.length,expected.length);
 for(let j=0;j<actual.length;j++){
  const error=Math.abs(actual[j]-expected[j]),normalized=error/Math.max(1,Math.abs(expected[j]));
  assert(Number.isFinite(actual[j])&&normalized<1e-4,`case ${i} field ${j}: ${actual[j]} vs ${expected[j]}`);
  maximumAbsoluteError=Math.max(maximumAbsoluteError,error);maximumNormalizedError=Math.max(maximumNormalizedError,normalized);numericValues++;
 }
}
const report={type:'JimaoNativeSceneFrameDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 cases:24,numericValues,noiseBytes:noise.length,noiseFnv1a:hash,maximumAbsoluteError,maximumNormalizedError,
 platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
