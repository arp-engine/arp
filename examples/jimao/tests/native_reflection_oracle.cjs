// Original zb executes only in this independent CPU oracle.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');assert(code.startsWith('// Source SHA256: '+sha));
const marker='window.JimaoSource={';assert.equal(code.split(marker).length,2);code=code.replace(marker,marker+'reflectionFactory:zb,');
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const S=sandbox.window.JimaoSource,T=S.THREE,F=Math.fround;
const transpose=m=>[...Array(16)].map((_,i)=>m.elements[(i%4)*4+Math.floor(i/4)]);
const wasm=binary.endsWith('.js'),run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{encoding:'utf8'});
assert.equal(run.status,0,run.stderr);const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,48);
let numericValues=0,maximumAbsoluteError=0,maximumNormalizedError=0;
for(let caseIndex=0;caseIndex<48;caseIndex++){
 const i=caseIndex%24,width=960+i*16,height=540+i*8,quality=caseIndex<24?.5:.37;
 const camera=new T.PerspectiveCamera(54+i,F(width/height),.08,900);
 camera.position.set(F((i-12)*.25),F(1.5+i%4),i%7);camera.up.set(F((i%3-1)*.1),1,F(.05));
 const focus=camera.position.clone().add(new T.Vector3(F((i%5-2)*.25),-.25,-1));camera.lookAt(focus);camera.updateMatrixWorld(true);
 const uniforms={uReflOn:{value:0},uReflMatrix:{value:new T.Matrix4()},uReflScale:{value:new T.Vector2()},uReflLod:{value:0},uRefl:{value:null}};
 let rendered=0;
 const context={quality:{planar:quality},render:{resolution:new T.Vector2(width,height),renderWorld(c,t){rendered++;}}};
 const hidden=[{visible:true},{visible:false}];
 const plan=S.reflectionFactory(context,uniforms,hidden);plan.pass({}, {},camera);
 assert.equal(rendered,1);assert.equal(hidden[0].visible,true);assert.equal(hidden[1].visible,false);
 const c=plan.camera,t=plan.target;
 const expected=[...transpose(c.matrixWorldInverse),...transpose(c.projectionMatrix),...c.position.toArray(),F(i*.125),
 ...transpose(uniforms.uReflMatrix.value),uniforms.uReflScale.value.x,uniforms.uReflScale.value.y,
 uniforms.uReflLod.value,uniforms.uReflOn.value,t.width,t.height,1+Math.floor(Math.log2(Math.max(t.width,t.height))),0];
 const actual=lines[caseIndex].trim().split(/\s+/).map(Number);assert.equal(actual.length,expected.length);
 for(let j=0;j<expected.length;j++){
  const error=Math.abs(actual[j]-expected[j]),normalized=error/Math.max(1,Math.abs(expected[j]));
  assert(Number.isFinite(actual[j])&&normalized<2e-5,`case ${caseIndex} field ${j}: ${actual[j]} vs ${expected[j]}`);
  numericValues++;maximumAbsoluteError=Math.max(maximumAbsoluteError,error);maximumNormalizedError=Math.max(maximumNormalizedError,normalized);
 }
 plan.enabled=false;plan.pass({}, {},camera);assert.equal(uniforms.uReflOn.value,0);assert.equal(rendered,1);
 plan.enabled=true;camera.position.y=.02;camera.updateMatrixWorld(true);plan.pass({}, {},camera);assert.equal(uniforms.uReflOn.value,0);assert.equal(rendered,1);
 t.dispose();
}
const report={type:'JimaoNativeReflectionDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 cases:48,numericValues,maximumAbsoluteError,maximumNormalizedError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
