const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');assert(code.startsWith('// Source SHA256: '+sha));
const marker='window.JimaoSource={';assert.equal(code.split(marker).length,2);code=code.replace(marker,marker+'surfaces:{Ib,kb,Rb,Cb},');
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const S=sandbox.window.JimaoSource,T=S.THREE,G=S.surfaces;
// Explicit test mark bytes; the full Pb raster has its own real-browser oracle.
const marks=new Uint8Array(32*32*4).fill(255),mask=G.Rb(32),detail=G.Cb(32),white=new Uint8Array([255,255,255,255]),normal=new Uint8Array([128,128,255,255]);
const apron=G.Ib({}, {marks:{image:{width:32}},mask:{image:{width:32}}}),skirt=G.kb({}, {detail:null,detailN:null}).skirt;
const wasm=binary.endsWith('.js'),run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--surfaces']:['--surfaces'],{encoding:'utf8'});
assert.equal(run.status,0,run.stderr);const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,2);
let numericValues=0,maximumNormalizedError=0,exactTextureBytes=0;
function hash(data){let h=2166136261;for(const b of data)h=Math.imul(h^b,16777619)>>>0;exactTextureBytes+=data.length;return h;}
for(let index=0;index<2;index++){
 const mesh=index?skirt:apron.mesh,m=mesh.material,g=mesh.geometry,u=index?null:apron.uniforms;
 const payload=[m.color.r,m.color.g,m.color.b,1,m.roughness,m.metalness,m.alphaTest,1,
 1,1,0,0,0,1,0,0,0,0,1,0,0,0,3,0,1,1,1,0,0,0,0,1];
 if(!index){const r=u.uMaskRect.value,k=u.uMarkRect.value;payload.splice(8,4,r.x,r.y,r.z,u.uMarkRes.value);payload.splice(16,4,...k.toArray());payload[20]=2;payload[24]=u.uWetG.value;payload[25]=u.uRain.value;payload[26]=u.uMaskRes.value;}
 const expected=[m.side+(m.depthTest?4:0)+(m.depthWrite?8:0)+(1<<9)+(1<<17),g.index.count,index,0,1,...payload];
 const textures=index?[white,white,normal,white]:[mask,marks,detail.det,detail.nrm];
 for(let j=0;j<4;j++)expected.push(index?1:32,index?1:32,0,+(!index&&j>=2),+!index,hash(textures[j]));
 for(let i=0;i<g.index.count;i++){
  const j=g.index.getX(i),a=g.attributes,p=new T.Vector3().fromBufferAttribute(a.position,j),n=new T.Vector3().fromBufferAttribute(a.normal,j),wn=n.clone().normalize();
  expected.push(...p.toArray(),...wn.toArray(),a.uv.getX(j),a.uv.getY(j),1,1,1,1,...p.toArray(),...n.toArray(),1,0,0,0,1,0);
 }
 const actual=lines[index].trim().split(/\s+/).map(Number);assert.equal(actual.length,expected.length);
 for(let j=0;j<actual.length;j++){
  if(j<5||(j>=37&&j<61))assert.equal(actual[j],expected[j],`exact metadata ${index}/${j}`);
  const error=Math.abs(actual[j]-expected[j])/Math.max(1,Math.abs(expected[j]));
  assert(Number.isFinite(actual[j])&&error<2e-7,`surface ${index} field ${j}: ${actual[j]} vs ${expected[j]}`);
  maximumNormalizedError=Math.max(maximumNormalizedError,error);numericValues++;
 }
}
const report={type:'JimaoNativeGroundSceneDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 cases:2,numericValues,exactTextureBytes,maximumNormalizedError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
