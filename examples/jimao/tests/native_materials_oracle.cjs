// Original JS is an independent, test-only oracle, never a production dependency.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]||'build/win-vulkan-debug/arp_jimao_native_materials_tests.exe');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
const code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
assert(code.startsWith('// Source SHA256: '+sha));
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);
const source=sandbox.window.JimaoSource,T=source.THREE;
const kindScope={window:{}};vm.runInNewContext(fs.readFileSync(path.join(root,'web/source/surface-kinds.js'),'utf8'),kindScope);
const kindNames=kindScope.window.JimaoSurfaceKinds;
assert.equal(kindNames.length,27);
const commands=[],expected=[];
const f32=values=>Array.from(new Float32Array(values));
let resolution=1024;
sandbox.window.__jimaoGenerateSet=(name,d)=>{
 const tile=Array.isArray(d.tile)?d.tile:[d.tile,d.tile];
 let size=Math.max(32,Math.round(Math.min(resolution,1024)*d.size));
 if(d.hero&&resolution>=2048)size=2048;
 const [albedo,orm,normal]=[0,1,2].map(()=>{const t=new T.Texture();t.repeat.set(1/tile[0],1/tile[1]);return t;});
 return {key:name,tile,size,albedo,orm,normal};
};
function pack(m,wet=1,fade=0){
 const uniforms={};
 if(m.onBeforeCompile)m.onBeforeCompile({uniforms,vertexShader:'#include <common>\n#include <project_vertex>',fragmentShader:'#include <common>\n#include <map_fragment>'});
 const s=m.userData.sl,c=m.color,p=s?.uSlWetP.value||{x:0,y:1,z:0,w:0},a=s?.uSlMacro.value||{x:0,y:0,z:1,w:0};
 const uv=m.map?.repeat||{x:1,y:1};
 const payload=f32([c.r,c.g,c.b,m.opacity,m.roughness??1,m.metalness??0,m.alphaTest,m.opacity,
 uv.x,uv.y,0,0,p.x,p.y,p.z,p.w,a.x,a.y,a.z,a.w,m.isMeshBasicMaterial?1:0,
 m.defines?.SL_TRIPLANAR!==undefined?s.uSlUv.value.z:0,Number(m.defines?.SL_TINT??3),m.defines?.SL_FX!==undefined?1:0,
 wet,s?.uSlX.value.x??1,m.normalScale?.x??1,fade,0,0,0,(m.userData.interior?-1:1)*(m.envMapIntensity??1)]);
 let factors=[0,1,0,1],enabled=m.transparent;
 if(enabled)factors=[2,3,1,3];
 const pipeline=m.side+(m.depthTest?4:0)+(m.depthWrite?8:0)+(enabled?16:0)+factors.reduce((v,f,i)=>v+(f<<(5+i*4)),0);
 return [...payload,pipeline,+!!m.vertexColors,+m.transparent,+m.depthWrite,+(m.side===T.DoubleSide),+(m.alphaTest>0),+(m.defines?.SL_ACUT!==undefined),+(m.defines?.SL_FX!==undefined)];
}
(async()=>{
 for(const requested of [1,31,63,127,256,511,1024,2048,4096])for(const [name,d] of Object.entries(source.sets)){
  let size=Math.max(32,Math.round(Math.min(requested,1024)*d.size));if(d.hero&&requested>=2048)size=2048;
  const tile=Array.isArray(d.tile)?d.tile:[d.tile,d.tile],p=d.p||[];
  commands.push(`recipe ${name} ${requested}`);
  expected.push([size,...f32([p[0]||0,p[1]||0,p[2]||0,p[3]||0,d.seed||0,1/size,kindNames.indexOf(d.fn),0,d.bump*.001*size/tile[0],d.bump*.001*size/tile[1],0,0]),0,1,1,1,0,1,0,1,1,0,2,0,1,1,0]);
 }
 for(resolution of [256,1024,2048]){
  const factory=await source.materials({renderer:{capabilities:{getMaxAnisotropy:()=>1}},params:{},quality:{tex:resolution}});
  for(const name of Object.keys(source.definitions))for(let flags=0;flags<16;flags++)for(const scale of [.25,1,3.7]){
   const color=flags%3===0?0x080b0a:flags%3===1?0x9ec42d:undefined;
   const options={vertexColors:!!(flags&1),triplanar:!!(flags&2),doubleSide:!!(flags&4),interior:!!(flags&8),scale,color};
   const material=factory.get(name,options),wet=.375,fade=.25;
   commands.push(`material ${name} ${resolution} ${flags} ${scale} ${color??-1} ${wet} ${fade}`);
   expected.push(pack(material,wet,fade));
  }
  for(const color of [0,0xffffff,0x080a0b,0x917f22])for(const gain of [0,.5,4,19.7]){
   commands.push(`emissive ${color} ${gain}`);expected.push(pack(factory.emissive(color,gain)));
  }
 }
 const wasm=binary.endsWith('.js');
 const result=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{input:commands.join('\n')+'\n',encoding:'utf8',maxBuffer:64*1024*1024});
 assert.equal(result.status,0,result.stderr);
 const lines=result.stdout.trim().split(/\r?\n/);assert.equal(lines.length,commands.length);
 let maximumError=0,numericValues=0;
 for(let i=0;i<lines.length;i++){
  const actual=lines[i].trim().split(/\s+/).map(Number),want=expected[i];
  assert.equal(actual.length,want.length,commands[i]);
  for(let j=0;j<want.length;j++){
   const error=Math.abs(actual[j]-want[j]);
   assert(Number.isFinite(actual[j])&&error<=2e-7*Math.max(1,Math.abs(want[j])),`${commands[i]} field ${j}: ${actual[j]} vs ${want[j]}`);
   maximumError=Math.max(maximumError,error);numericValues++;
  }
 }
 const report={type:'JimaoNativeMaterialsDifferential',contractVersion:1,sourceSha256:sha,success:true,binary,cases:commands.length,numericValues,maximumError,textureSets:Object.keys(source.sets).length,materials:Object.keys(source.definitions).length,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false,renderDocValidated:false};
 if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');
 console.log(JSON.stringify(report,null,2));
})().catch(error=>{console.error(error);process.exitCode=1;});
