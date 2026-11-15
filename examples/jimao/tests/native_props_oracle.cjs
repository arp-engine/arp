// Original JS is a test-only oracle, never a production game dependency.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]||'build/win-vulkan-debug/arp_jimao_native_props_tests.exe');
const code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
assert(code.startsWith('// Source SHA256: '+sha));
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
  document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);
const source=sandbox.window.JimaoSource,T=source.THREE,materials=new Map();
const context={mats:{get(name,options={}){
  const key=name+'|'+!!options.vertexColors+'|'+!!options.doubleSide+'|'+options.color;
  if(!materials.has(key)) {const material=new T.MeshStandardMaterial({vertexColors:!!options.vertexColors,side:options.doubleSide?T.DoubleSide:T.FrontSide});material.name=name;material.userData.sourceColorBinding=options.color??-1;materials.set(key,material);}
  return materials.get(key);
}}};
const props=source.props(context),commands=[],expected=[],categories={};
const cases=[];
for(const name of ['jersey_barrier','bollard_post','bollard_mooring','catwalk','fence_panel','stairs_metal','tire_stack','traffic_cone','sandbags'])
  for(const seed of [-13,0,1,7,64,199,100000])for(const stripe of [0,1])cases.push({name,seed,stripe,rails:0,posts:0,lean:0});
for(let side=1;side<4;side++)for(const lean of [0,1])for(const name of ['catwalk','fence_panel'])cases.push({name,seed:13,stripe:0,rails:side,posts:side,lean});
for(const count of [-2,1,2,3,4,5,9])for(const seed of [-13,0,7])cases.push({name:'tire_stack',seed,stripe:0,rails:0,posts:0,lean:0,count});
for(const seed of [-13,0,1,7,199])cases.push({name:'traffic_cone',seed,stripe:0,rails:0,posts:0,lean:0,lying:1});
for(const courses of [-2,0,1,2,3,4,5,6,7,9])for(const seed of [-13,0,7,2147483647,-2147483648])
  cases.push({name:'sandbags',seed,stripe:0,rails:0,posts:0,lean:0,courses});
for(const {name,seed,stripe,rails,posts,lean,count=0,lying=0,courses=0} of cases) {
    const sides=['both','left','right','none'];
    const prop=props.build(name,{seed,stripe:!!stripe,rails:sides[rails],posts:sides[posts],lean,count,lying:!!lying,courses});
    const result=[prop.children.length];
    for(const child of prop.children) {
      const mesh=child.geometry.index?child.geometry.toNonIndexed():child.geometry;
      const p=mesh.attributes.position,n=mesh.attributes.normal,uv=mesh.attributes.uv,color=mesh.attributes.color;
      result.push(child.material.name,+child.material.vertexColors,+(child.material.side===T.DoubleSide),child.material.userData.sourceColorBinding,p.count);
      for(let i=0;i<p.count;i++)result.push(p.getX(i),p.getY(i),p.getZ(i),n.getX(i),n.getY(i),n.getZ(i),uv.getX(i),uv.getY(i),
        color?color.getX(i):1,color?color.getY(i):1,color?color.getZ(i):1);
    }
    result.push(...prop.userData.size,prop.userData.colliders.length);
    for(const collider of prop.userData.colliders)result.push(...collider.min,...collider.max,collider.surface);
    commands.push([name,seed,stripe,rails,posts,lean,count,lying,courses].join(' '));expected.push(result);categories[name]=(categories[name]||0)+1;
  }
const wasm=binary.endsWith('.js');
const run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle']:['--oracle'],{input:commands.join('\n')+'\n',encoding:'utf8',maxBuffer:128*1024*1024});
assert.equal(run.status,0,run.stderr);
const lines=run.stdout.trim().split(/\r?\n/);assert.equal(lines.length,commands.length);
let maximumError=0,numericValues=0;
for(let i=0;i<lines.length;i++) {
  const values=lines[i].trim().split(/\s+/),want=expected[i];
  assert.equal(values.length,want.length,`shape ${commands[i]}: ${values.length} vs ${want.length}`);
  for(let j=0;j<want.length;j++) {
    if(typeof want[j]==='string')assert.equal(values[j],want[j],commands[i]);
    else {
      const actual=Number(values[j]),error=Math.abs(actual-want[j]);
      assert(Number.isFinite(actual)&&error<=6e-6*Math.max(1,Math.abs(want[j])),`${commands[i]} field ${j}: ${actual} vs ${want[j]}, error ${error}`);
      maximumError=Math.max(maximumError,error);numericValues++;
    }
  }
}
const report={type:'JimaoNativePropsDifferential',contractVersion:1,sourceSha256:sha,success:true,binary,
  cases:commands.length,categories,numericValues,maximumError,platform:wasm?'Wasm/Node':'Windows/MinGW',
  productionUsesOriginalJs:false,renderDocValidated:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');
console.log(JSON.stringify(report,null,2));
