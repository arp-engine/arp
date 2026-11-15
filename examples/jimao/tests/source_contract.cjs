// Runs source CPU factories without a graphics context. No meshes or textures are exported.
const fs=require('node:fs'),vm=require('node:vm'),assert=require('node:assert/strict'),path=require('node:path');
const root=path.resolve(__dirname,'..'),memory=new ArrayBuffer(32*1024*1024);let next=16;
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;}},window:{addEventListener(){}},navigator:{},location:{search:''},
 Module:{_malloc(bytes){const p=next;next=(next+bytes+15)&~15;assert(next<memory.byteLength);return p;}},
 HEAPF32:new Float32Array(memory),HEAPU8:new Uint8Array(memory)};
sandbox.window.__G={params:{tex:1024},quality:{tex:1024}};
for(const name of ['original.cpu.js','surface-kinds.js','arp-adapter.js']){vm.runInNewContext(fs.readFileSync(path.join(root,'web/source',name),'utf8'),sandbox);Object.assign(sandbox,sandbox.window);}
const bridge=sandbox.window.ArpSource,T=sandbox.window.JimaoSource.THREE,source=sandbox.window.JimaoSource;
// The original generator owns the complete 20-pass plan, geometry and normalized convolution weights.
bridge.prepareEnvironment();assert.equal(bridge.environmentPasses.length,20);assert.equal(bridge.environmentGeometries.length,11);
// Reflection may be inactive during boot: exclusions come from the original
// factory binding, independent of visibility or first-frame camera position.
const excluded=Array.from({length:4},()=>new T.Mesh()),ordinaryMesh=new T.Mesh();
bridge.context={ground:{planar:{sourceExcluded:excluded}}};
bridge.buckets=[{members:[{mesh:excluded[3]}]},{members:[{mesh:ordinaryMesh}]}];
bridge.bindPlanarBuckets();assert.equal(bridge.buckets[0].planar,false);assert.equal(bridge.buckets[1].planar,true);
bridge.buckets=[{members:[{mesh:excluded[0]},{mesh:ordinaryMesh}]}];assert.throws(()=>bridge.bindPlanarBuckets(),/MIXED-BUCKET/);
bridge.context.ground.planar.sourceExcluded=null;assert.throws(()=>bridge.bindPlanarBuckets(),/EXCLUSION-CONTRACT/);bridge.buckets=[];
for(let i=0;i<20;i++){
 const p=bridge.environmentPasses[i],v=new Float32Array(memory,p.pointer,32),samples=v[0];
 assert.equal(p.target,i%2?0:1);assert(samples>=1&&samples<=20);assert.equal(p.viewport[2]/p.viewport[3],1.5);
 let total=v[8];for(let j=1;j<samples;j++)total+=2*v[8+j];assert(Math.abs(total-1)<1e-6);
 assert(p.viewport[0]+p.viewport[2]<=768&&p.viewport[1]+p.viewport[3]<=1024);
}
const sun=new T.DirectionalLight(source.sun.color,source.sun.intensity),V=(...v)=>new T.Vector3(...v);
const fit=source.fitShadow(sun,V(-41,-.2,-33),V(37,32,31),V(-41,-3,-64),V(72,36,34));
assert(fit.width>0&&fit.height>0&&fit.depth>0);assert(sun.shadow.camera.far>sun.shadow.camera.near);
// Optimized affine palette must preserve original Three skinning for asymmetric transforms.
const g=new T.BufferGeometry();g.setAttribute('position',new T.Float32BufferAttribute([1,2,3,-2,4,.5],3));
g.setAttribute('skinIndex',new T.Uint16BufferAttribute([0,1,0,0,1,0,0,0],4));g.setAttribute('skinWeight',new T.Float32BufferAttribute([.3,.7,0,0,.2,.8,0,0],4));
const skinned=new T.SkinnedMesh(g,new T.MeshStandardMaterial()),a=new T.Bone(),c=new T.Bone();a.add(c);skinned.add(a);skinned.updateMatrixWorld(true);skinned.bind(new T.Skeleton([a,c]));
a.rotation.set(.2,.3,-.4);c.position.set(2,-1,3);c.rotation.set(-.1,.4,.6);skinned.updateMatrixWorld(true);
for(let i=0;i<2;i++){const p=new T.Vector3().fromBufferAttribute(g.attributes.position,i),normal=V(.2,.8,-.3).normalize(),reference=skinned.getVertexPosition(i,new T.Vector3());
 const zero=skinned.applyBoneTransform(i,new T.Vector3()),rn=skinned.applyBoneTransform(i,normal.clone()).sub(zero).normalize();
 bridge.skinVertex(skinned,i,p,normal,bridge.skinPalette(skinned));assert(p.distanceTo(reference)<1e-5);assert(normal.distanceTo(rn)<1e-5);}
const recipeName=Object.keys(source.sets)[0],recipe=source.sets[recipeName];
const set=bridge.generateSet(recipeName,recipe);assert.equal(bridge.generateSet(recipeName,recipe),set);assert.equal(bridge.recipes.length,1);
assert.equal(bridge.textures.length,3);assert(bridge.textures.every(t=>t.generated&&t.pointer===0));
assert(bridge.textures.every(t=>t.mipmaps));
bridge.materials.push({effect:false,textures:[0]},{effect:true,textures:[0]});
assert.equal(bridge.materialMipRequired(0),true);assert.equal(bridge.materialMipRequired(1),false);
// Runtime CPU data maps use the same original mip intent; effects retain their
// separate base texture binding even when sharing the ground mask.
bridge.textures.push({width:512,height:512,mipmaps:true,generated:false});
bridge.materials.push({effect:false,textures:[3]});assert.equal(bridge.materialMipRequired(3),true);
bridge.materials=[];
assert.equal(source.definitions.glove_fabric.set,'fabric');
assert.equal(source.sets.fabric.tile,.05);assert.equal(source.sets.fabric.fn,'fabric');
assert.throws(()=>bridge.generateSet('missing',null),/RECIPE-MISSING/);
assert.throws(()=>bridge.generateSet('unknown',{fn:'not-a-source-generator'}),/GENERATOR-MISSING/);
bridge.white=0;bridge.flatNormal=0;bridge.render={post:{fade:0}};
const material=new T.MeshStandardMaterial({color:0x123456,emissive:0x112233,emissiveIntensity:2});
bridge.material(material,false);const data=new Float32Array(memory,bridge.materials[0].pointer,32);
assert(Math.abs(data[28]-material.emissive.r*2)<1e-7);assert.equal(data[31],1);
// Three's ordinary map_fragment multiplies RGBA. SL_TINT=0 intentionally
// multiplies RGB only; an absent define must never be confused with zero.
assert.equal(data[22],3);
const decal=new T.MeshStandardMaterial({transparent:true,opacity:.4});decal.name='decal';
const decalId=bridge.material(decal,false),decalData=new Float32Array(memory,bridge.materials[decalId].pointer,32);
assert.equal(decalData[22],3);assert(Math.abs(decalData[3]-.4)<1e-6);
const paint=new T.MeshStandardMaterial();paint.defines={SL_TINT:0};
const paintId=bridge.material(paint,false);assert.equal(new Float32Array(memory,bridge.materials[paintId].pointer,32)[22],0);
const bad=new T.ShaderMaterial({vertexShader:'void main(){}',fragmentShader:'void main(){}'});
assert.throws(()=>bridge.material(bad,false),/EFFECT-CONTRACT/);
const blend=new T.MeshBasicMaterial({transparent:true,blending:T.CustomBlending,blendEquation:T.SubtractEquation});
assert.throws(()=>bridge.material(blend,false),/BLEND-EQUATION/);
console.log('PASS original runtime factories, PMREM plan/weights, material state and deterministic rejection');
