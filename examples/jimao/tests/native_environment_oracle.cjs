const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]||'build/win-vulkan-debug/arp_jimao_native_environment_tests.exe');
const code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
assert(code.startsWith('// Source SHA256: '+sha));
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const T=sandbox.window.JimaoSource.THREE;
const expected=[];
for(const size of [128,256])for(const capture of [0,1]){
 let target,pmrem;const ids=new Map(),geometries=[],passes=[],cameras=[];
 const renderer={compile(){},autoClear:false,toneMapping:0,getClearColor(c){return c.set(0);},state:{buffers:{depth:{getReversed:()=>false}}},setRenderTarget(t){target=t;},render(mesh,camera){
  if(mesh.isScene){camera.updateMatrixWorld(true);const a=camera.matrixWorldInverse.elements;
   cameras.push([...Array(16)].map((_,i)=>a[(i%4)*4+Math.floor(i/4)]).concat(camera.position.toArray(),camera.fov,target.viewport.toArray()));return;}
  if(mesh.material.name==='PMREM.Background')return;
  let id=ids.get(mesh.geometry);
  if(id===undefined){id=geometries.length;ids.set(mesh.geometry,id);const g=mesh.geometry,a=[];
   for(let i=0;i<g.attributes.position.count;i++)a.push(g.attributes.position.getX(i),g.attributes.position.getY(i),g.attributes.position.getZ(i),g.attributes.uv.getX(i),g.attributes.uv.getY(i),g.attributes.faceIndex.getX(i));
   geometries.push(a);}
  const u=mesh.material.uniforms,c=new Float32Array(32);
  c.set([u.samples.value,+u.latitudinal.value,u.dTheta.value,1,...u.poleAxis.value.toArray(),u.mipInt.value]);
  c.set(u.weights.value,8);c.set([0,pmrem._lodMax,1/target.width,1/target.height],28);
  passes.push([id,+(target===pmrem._pingPongRenderTarget),...target.viewport.toArray(),...c]);
 }};
 pmrem=new T.PMREMGenerator(renderer);pmrem._setSize(size);const output=pmrem._allocateTargets();
 pmrem._halfBlur(output,pmrem._pingPongRenderTarget,0,0,.01,'latitudinal');passes.length=0;
 if(capture)pmrem._sceneToCubeUV(new T.Scene(),.15,300,output,new T.Vector3(-2,Math.fround(2.4),3));
 pmrem._applyPMREM(output);
 expected.push([size,pmrem._lodMax,output.width,output.height,geometries.length,...geometries.flat(),passes.length,...passes.flat(),cameras.length,...cameras.flat()]);
 pmrem.dispose();
}
const wasm=binary.endsWith('.js');
const r=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{encoding:'utf8',maxBuffer:16*1024*1024});
assert.equal(r.status,0,r.stderr);const lines=r.stdout.trim().split(/\r?\n/);assert.equal(lines.length,expected.length);
let numericValues=0,maximumError=0;
for(let i=0;i<lines.length;i++){
 const actual=lines[i].trim().split(/\s+/).map(Number),want=expected[i];assert.equal(actual.length,want.length);
 for(let j=0;j<want.length;j++){
  const error=Math.abs(actual[j]-want[j]);assert(Number.isFinite(actual[j])&&error<2e-7*Math.max(1,Math.abs(want[j])),`plan ${i} value ${j}: ${actual[j]} vs ${want[j]}`);
  maximumError=Math.max(maximumError,error);numericValues++;
 }
}
const report={type:'JimaoNativeEnvironmentDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,cases:expected.length,numericValues,maximumError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false,renderDocValidated:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
