// Original ground factories execute solely in this independent test oracle.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
assert(code.startsWith('// Source SHA256: '+sha));
const marker='window.JimaoSource={';assert.equal(code.split(marker).length,2);
code=code.replace(marker,marker+'groundData:{Rb,Cb,U1,Lb},');
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const source=sandbox.window.JimaoSource.groundData;
const wasm=binary.endsWith('.js');
const run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{encoding:'utf8',maxBuffer:8*1024*1024});
assert.equal(run.status,0,run.stderr);const lines=run.stdout.trim().split(/\r?\n/);
const sizes=[2,7,16,32,64,128,256,512,1024];assert.equal(lines.length,sizes.length);
let pixelBytes=0,numericValues=0,maximumError=0;const digests=[];
function hash(bytes){let h=2166136261;for(const b of bytes)h=Math.imul(h^b,16777619)>>>0;pixelBytes+=bytes.length;return h;}
for(let c=0;c<sizes.length;c++) {
 const n=sizes[c],mask=source.Rb(n),detail=source.Cb(Math.min(n,512));
 const dig=[hash(mask),hash(detail.det),hash(detail.nrm)];digests.push({resolution:n,mask:dig[0],detail:dig[1],normal:dig[2]});
 const expected=[n,...dig];
 const inside=(x,z)=>(x>-5&&x<5&&z>-5&&z<5)||(x>-25&&x<-17&&z>-23&&z<-17);
 const inMask=(x,z)=>x>-44&&x<36&&z>-40&&z<40;
 const smooth=(x,a,b)=>{const t=Math.max(0,Math.min(1,(x-a)/(b-a)));return t*t*(3-2*t);};
 for(let i=0;i<256;i++) {
  const x=-60+(i%29)*3.7,z=-55+(i%31)*3.1;
  const depth=x>30||!inMask(x,z)||inside(x,z)?-.2:.5-source.U1(mask,n,x,z,0);
  let wet;
  if(x>30)wet=1;else if(inside(x,z))wet=.12;else if(!inMask(x,z))wet=.6;
  else {const d=.5-source.U1(mask,n,x,z,0);if(d>.015)wet=1;
   else {const rim=smooth(d,-.11,0),band=smooth(d,-.65,-.02),dry=1-smooth(source.U1(mask,n,x,z,1)+band*.55,.2,.42);wet=Math.min(.95,.25+(1-dry)*.4+rim*.3);}}
  for(let channel=0;channel<4;channel++)expected.push(source.U1(mask,n,x,z,channel));
  expected.push(depth,+(depth>.015),wet,source.Lb(x,z,i*.137));
 }
 const actual=lines[c].trim().split(/\s+/).map(Number);assert.equal(actual.length,expected.length);
 for(let i=0;i<actual.length;i++) {
  if(i<4)assert.equal(actual[i],expected[i],`full-byte digest resolution ${n} field ${i}`);
  else {const error=Math.abs(actual[i]-expected[i]);assert(Number.isFinite(actual[i])&&error<1e-12,`sample ${n}/${i}: ${actual[i]} vs ${expected[i]}`);maximumError=Math.max(maximumError,error);numericValues++;}
 }
}
const report={type:'JimaoNativeGroundDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 profiles:sizes.length,exactPixelBytes:pixelBytes,numericValues,maximumError,digests,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false,rendererIntegrated:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
