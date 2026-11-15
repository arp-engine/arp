// Original factories run only in this test process, never the native runtime.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const binary=path.resolve(process.argv[2]),root=path.resolve(__dirname,'..');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
assert(code.startsWith('// Source SHA256: '+sha));
const marker='window.JimaoSource={';assert.equal(code.split(marker).length,2);
code=code.replace(marker,marker+'seaSource:{kb,Cb,N1},');
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const S=sandbox.window.JimaoSource,T=S.THREE,G=S.seaSource;
const detail=G.Cb(512),texture=G.N1(detail.det,512),normal=G.N1(detail.nrm,512);
const sea=G.kb({}, {detail:texture,detailN:normal}).mesh,m=sea.material,g=sea.geometry;
const wasm=binary.endsWith('.js'),run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--sea']:['--sea'],{encoding:'utf8',maxBuffer:64*1024*1024});
assert.equal(run.status,0,run.stderr);const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,7);
const state=m.side+(m.depthTest?4:0)+(m.depthWrite?8:0)+(1<<9)+(1<<17);
assert.deepEqual(lines[0].split(/\s+/).map(Number),[state,g.index.count,0,+sea.castShadow,+sea.receiveShadow]);
const p=[m.color.r,m.color.g,m.color.b,m.opacity,m.roughness,m.metalness,m.alphaTest,m.opacity,
 1,1,0,0,0,1,0,0,0,0,1,0,3,0,3,0,1,1,m.normalScale.x,0,
 m.emissive.r,m.emissive.g,m.emissive.b,m.envMapIntensity];
let numericValues=0,maximumAbsoluteError=0,maximumNormalizedError=0;
function compare(actual,expected){const error=Math.abs(actual-expected),normalized=error/Math.max(1,Math.abs(expected));assert(Number.isFinite(actual)&&normalized<1e-6,`${numericValues}: ${actual} vs ${expected}`);maximumAbsoluteError=Math.max(maximumAbsoluteError,error);maximumNormalizedError=Math.max(maximumNormalizedError,normalized);numericValues++;}
lines[1].trim().split(/\s+/).map(Number).forEach((v,i)=>compare(v,p[i]));
function hash(data){let h=2166136261;for(const b of data)h=Math.imul(h^b,16777619)>>>0;return h;}
for(let i=0;i<4;i++){
 const data=i<2?new Uint8Array([255,255,255,255]):i===2?detail.det:detail.nrm;
 assert.deepEqual(lines[2+i].trim().split(/\s+/).map(Number),[i<2?1:512,i<2?1:512,0,+(i>=2),+(i>=2),hash(data)]);
}
const actual=lines[6].trim().split(/\s+/).map(Number);assert.equal(actual.length,g.index.count*24);
const a=g.attributes.position,n=g.attributes.normal;
for(let i=0;i<g.index.count;i++){
 const j=g.index.getX(i),v=new T.Vector3().fromBufferAttribute(a,j),normal=new T.Vector3().fromBufferAttribute(n,j);
 const expected=[...v.toArray(),...normal.toArray(),0,0,1,1,1,1,...v.toArray(),...normal.toArray(),1,0,0,0,1,0];
 for(let c=0;c<24;c++)compare(actual[i*24+c],expected[c]);
}
const report={type:'JimaoNativeSeaSceneDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 vertices:g.index.count,numericValues,exactTextureBytes:detail.det.length+detail.nrm.length+8,
 maximumAbsoluteError,maximumNormalizedError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
