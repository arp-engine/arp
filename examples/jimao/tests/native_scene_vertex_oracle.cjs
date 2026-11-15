const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
assert(code.startsWith('// Source SHA256: '+sha));
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const S=sandbox.window.JimaoSource,T=S.THREE,materials=new Map();
const props=S.props({mats:{get(name,options={}){
 const key=[name,!!options.vertexColors,!!options.doubleSide,options.color].join('|');
 if(!materials.has(key))materials.set(key,new T.MeshStandardMaterial({vertexColors:!!options.vertexColors,side:options.doubleSide?T.DoubleSide:T.FrontSide}));
 return materials.get(key);
}}});
const names=['jersey_barrier','bollard_post','bollard_mooring','catwalk','fence_panel','stairs_metal','tire_stack','traffic_cone','sandbags'];
const wasm=binary.endsWith('.js'),run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--vertices']:['--vertices'],{encoding:'utf8',maxBuffer:64*1024*1024});
assert.equal(run.status,0,run.stderr);const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,names.length);
let numericValues=0,maximumAbsoluteError=0,maximumNormalizedError=0;
for(let caseIndex=0;caseIndex<names.length;caseIndex++){
 const prop=props.build(names[caseIndex],{seed:7,stripe:true});prop.position.set(2,3,4);prop.rotation.y=.5;prop.updateMatrixWorld(true);
 const expected=[prop.children.length];
 for(const child of prop.children){
  const g=child.geometry,p=g.attributes.position,n=g.attributes.normal,uv=g.attributes.uv,c=g.attributes.color;
  const count=g.index?g.index.count:p.count;expected.push(count);
  const normalMatrix=new T.Matrix3().getNormalMatrix(child.matrixWorld);
  const axisX=new T.Vector3(1,0,0).transformDirection(child.matrixWorld),axisY=new T.Vector3(0,1,0).transformDirection(child.matrixWorld);
  for(let i=0;i<count;i++){
   const index=g.index?g.index.getX(i):i,local=new T.Vector3().fromBufferAttribute(p,index),normal=new T.Vector3().fromBufferAttribute(n,index);
   const world=local.clone().applyMatrix4(child.matrixWorld),worldNormal=normal.clone().applyNormalMatrix(normalMatrix);
   expected.push(...world.toArray(),...worldNormal.toArray(),uv.getX(index),uv.getY(index),
    ...(child.material.vertexColors&&c?[c.getX(index),c.getY(index),c.getZ(index),1]:[1,1,1,1]),
    ...local.toArray(),...normal.toArray(),...axisX.toArray(),...axisY.toArray());
  }
 }
 const actual=lines[caseIndex].trim().split(/\s+/).map(Number);assert.equal(actual.length,expected.length,names[caseIndex]);
 for(let i=0;i<expected.length;i++){
  const error=Math.abs(actual[i]-expected[i]),normalized=error/Math.max(1,Math.abs(expected[i]));
  assert(Number.isFinite(actual[i])&&normalized<6e-6,`${names[caseIndex]} field ${i}: ${actual[i]} vs ${expected[i]}`);
  numericValues++;maximumAbsoluteError=Math.max(maximumAbsoluteError,error);maximumNormalizedError=Math.max(maximumNormalizedError,normalized);
 }
}
const report={type:'JimaoNativeSceneVertexAbiDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,cases:names.length,numericValues,maximumAbsoluteError,maximumNormalizedError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
