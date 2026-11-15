/* SourceSceneBridge/1. Original CPU algorithms; ARP is the sole runtime GPU owner. */
class ArpSourceBridge {
  constructor() {
    this.textures=[];this.recipes=[];this.materials=[];this.buckets=[];
    this.textureIds=new Map();this.materialIds=new Map();this.sets=new Map();
    this.prototypeDiagnostics=new Set();this.frame=0;this.loop=null;this.ready=false;
  }
  allocate(bytes) {const p=Module._malloc(bytes);if(!p)throw Error('JIMAO-SOURCE-CPU-BUDGET');return p;}
  materialMipRequired(id){const t=this.textures[id];return !!t.mipmaps&&Math.max(t.width,t.height)>1&&this.materials.some(m=>!m.effect&&m.textures.includes(id));}
  planarExtent(){const r=this.render.resolution,p=this.context.quality.planar;return {width:Math.max(64,Math.round(r.x*p/16)*16),height:Math.max(32,Math.round(r.y*p/8)*8)};}
  diagnostic(id,detail){if(!this.prototypeDiagnostics.has(id+detail)){this.prototypeDiagnostics.add(id+detail);console.warn(id+': '+detail);}}
  bindPlanarBuckets(){
    const excluded=this.context.ground.planar?.sourceExcluded;
    if(!Array.isArray(excluded)||excluded.length!==4||excluded.some(mesh=>!mesh?.isMesh))throw Error('JIMAO-SOURCE-PLANAR-EXCLUSION-CONTRACT');
    const hidden=new Set(excluded);
    for(const b of this.buckets){const flags=b.members.map(m=>hidden.has(m.mesh));if(flags.some(Boolean)&&flags.some(v=>!v))throw Error('JIMAO-SOURCE-PLANAR-MIXED-BUCKET');b.planar=flags.every(v=>!v);}
  }
  generateSet(name,definition) {
    if(this.sets.has(name))return this.sets.get(name);
    if(!definition)throw Error('JIMAO-SOURCE-RECIPE-MISSING '+name);
    const T=JimaoSource.THREE,kind=JimaoSurfaceKinds.indexOf(definition.fn);
    if(kind<0)throw Error('JIMAO-SOURCE-GENERATOR-MISSING '+definition.fn);
    const requested=+(window.__G.params.tex||0)||window.__G.quality.tex||1024;
    let size=Math.max(32,Math.round(Math.min(requested,1024)*definition.size));
    if(definition.hero&&requested>=2048)size=2048;
    const tile=Array.isArray(definition.tile)?definition.tile:[definition.tile,definition.tile];
    const textures=['albedo','orm','normal'].map((semantic)=>{
      const texture=new T.Texture();texture.image={width:size,height:size};
      texture.name='sl_'+name;texture.repeat.set(1/tile[0],1/tile[1]);
      texture.wrapS=texture.wrapT=T.RepeatWrapping;texture.flipY=false;
      texture.colorSpace=semantic==='albedo'?T.SRGBColorSpace:T.NoColorSpace;
      const id=this.textures.length;this.textureIds.set(texture,id);
      this.textures.push({id,width:size,height:size,pointer:0,bytes:0,srgb:semantic==='albedo',repeat:true,generated:true,mipmaps:true});
      return texture;
    });
    const p=definition.p||[],recipe=this.allocate(48);
    HEAPF32.set([p[0]||0,p[1]||0,p[2]||0,p[3]||0,definition.seed||0,1/size,kind,0,
      definition.bump*.001*size/tile[0],definition.bump*.001*size/tile[1],0,0],recipe/4);
    this.recipes.push({pointer:recipe,size,ids:textures.map(t=>this.textureIds.get(t))});
    const result={key:name,albedo:textures[0],orm:textures[1],normal:textures[2],tile,size,targets:[]};
    this.sets.set(name,result);return result;
  }
  texture(texture,semantic) {
    if(!texture)return semantic==='normal'?this.flatNormal:this.white;
    if(this.textureIds.has(texture))return this.textureIds.get(texture);
    const T=JimaoSource.THREE,image=texture.image;
    if(!image||!Number.isInteger(image.width)||!Number.isInteger(image.height))throw Error('JIMAO-SOURCE-TEXTURE-IMAGE '+texture.name);
    let rgba;
    if(image.data){
      const d=image.data,channels=d.length/(image.width*image.height);
      if(!(d instanceof Uint8Array||d instanceof Uint8ClampedArray)||![1,2,3,4].includes(channels))throw Error('JIMAO-SOURCE-TEXTURE-FORMAT '+texture.name);
      rgba=new Uint8Array(image.width*image.height*4);
      for(let i=0;i<image.width*image.height;i++){rgba[i*4]=d[i*channels];rgba[i*4+1]=channels>1?d[i*channels+1]:0;rgba[i*4+2]=channels>2?d[i*channels+2]:0;rgba[i*4+3]=channels===4?d[i*channels+3]:255;}
    }else{
      const canvas=document.createElement('canvas');canvas.width=image.width;canvas.height=image.height;
      const context=canvas.getContext('2d',{willReadFrequently:true});context.drawImage(image,0,0);
      rgba=context.getImageData(0,0,image.width,image.height).data;
    }
    if(texture.flipY){const flipped=new Uint8Array(rgba.length),row=image.width*4;for(let y=0;y<image.height;y++)flipped.set(rgba.subarray(y*row,(y+1)*row),(image.height-1-y)*row);rgba=flipped;}
    const pointer=this.allocate(rgba.length);HEAPU8.set(rgba,pointer);
    const id=this.textures.length;this.textures.push({id,width:image.width,height:image.height,pointer,bytes:rgba.length,
      srgb:texture.colorSpace===T.SRGBColorSpace,repeat:texture.wrapS===T.RepeatWrapping,generated:false,mipmaps:texture.generateMipmaps});
    this.textureIds.set(texture,id);return id;
  }
  defaults(){
    const T=JimaoSource.THREE;
    this.white=this.texture(new T.DataTexture(new Uint8Array([255,255,255,255]),1,1),'base');
    this.flatNormal=this.texture(new T.DataTexture(new Uint8Array([128,128,255,255]),1,1),'normal');
  }
  makeRenderer(context){
    const T=JimaoSource.THREE,scene=new T.Scene(),camera=new T.PerspectiveCamera(74,16/9,.08,900),viewCamera=new T.PerspectiveCamera(54,16/9,.01,10);
    camera.layers.set(0);camera.rotation.order='YXZ';scene.add(camera);viewCamera.layers.set(1);
    const sky=JimaoSource.sky(JimaoSource.noise());this.sky=sky;
    const sun=new T.DirectionalLight(JimaoSource.sun.color,JimaoSource.sun.intensity);
    this.shadowFit=JimaoSource.fitShadow(sun,new T.Vector3(-41,-.2,-33),new T.Vector3(37,32,31),new T.Vector3(-41,-3,-64),new T.Vector3(72,36,34));
    this.sun=sun;const lights=[];this.lights=lights;for(let i=0;i<6;i++){const light=new T.PointLight(0xffffff,0,12,2);scene.add(light);lights.push(light);}
    const pool={flash(position,color=0xffc880,intensity=30,distance=10,ttl=.06){const light=lights.find(l=>!l.userData.ttl)||lights[0];light.position.copy(position);light.color.set(color);light.intensity=intensity;light.distance=distance;light.userData={ttl,peak:intensity,duration:ttl};},
      acquire(){const light=lights.find(l=>!l.userData.ttl);if(!light)return null;light.userData.ttl=Infinity;return{light,release(){light.intensity=0;light.userData.ttl=0;}};},
      update(dt){for(const l of lights)if(Number.isFinite(l.userData.ttl)){l.userData.ttl=Math.max(0,l.userData.ttl-dt);l.intensity=l.userData.peak*(l.userData.ttl/l.userData.duration)||0;}}};
    if(!Number.isInteger(Module.jimaoMaxTextureSize))throw Error('JIMAO-SOURCE-NATIVE-TEXTURE-CAPABILITY');
    const renderer={capabilities:{maxTextureSize:Module.jimaoMaxTextureSize,getMaxAnisotropy:()=>1},
      domElement:Module.canvas,shadowMap:{enabled:true,autoUpdate:false},xr:{enabled:false},
      setAnimationLoop:callback=>{this.loop=callback;},getDrawingBufferSize:out=>out.set(Module.canvas.width,Module.canvas.height),
      getPixelRatio:()=>1,getSize:out=>out.set(Module.canvas.width,Module.canvas.height),
      getRenderTarget:()=>null,info:{render:{calls:0,triangles:0},memory:{},programs:[]}};
    const post={damage:0,lowHealth:0,ads:0,flash:0,fade:0,saturation:1,focusDist:0,shake:0,wet:1};
    const result={renderer,scene,camera,viewCamera,sun,sunDir:JimaoSource.sun.dir.clone(),lightPool:pool,post,exposure:1,
      resolution:new T.Vector2(1280,720),advanced:true,autoExposure:true,depthTextureIsLive:false,depthTexture:null,tune:{...JimaoSource.postTune},
      addPrePass:pass=>{this.reflectionPass=pass;},
      renderWorld:(camera,target)=>{this.planarCapture={camera,target,hidden:new Set()};scene.traverse(mesh=>{if(mesh.isMesh&&!this.visible(mesh))this.planarCapture.hidden.add(mesh);});},
      setQuality:q=>{context.quality=q;},resize(){camera.aspect=viewCamera.aspect=Module.canvas.clientWidth/Module.canvas.clientHeight;camera.updateProjectionMatrix();viewCamera.updateProjectionMatrix();},
      onLevelReady:async()=>{this.context=context;this.prepare();this.ready=true;},
      frame:dt=>{camera.updateMatrixWorld(true);viewCamera.matrixAutoUpdate=false;viewCamera.matrixWorldAutoUpdate=false;viewCamera.matrixWorld.copy(camera.matrixWorld);viewCamera.matrixWorldInverse.copy(camera.matrixWorld).invert();pool.update(dt);if(this.reflectionPass)this.reflectionPass(renderer,scene,camera);this.capture();},
      stats:()=>({calls:this.buckets.length,tris:this.vertices/3,backend:'ARP WebGPU',sourceFactories:true,generatedSets:this.recipes.length,prototypeDiagnostics:[...this.prototypeDiagnostics]})};
    result.resize();window.addEventListener('resize',()=>result.resize());this.render=result;return result;
  }
  material(material,view){
    const key=material.id+'/'+view;if(this.materialIds.has(key))return this.materialIds.get(key);
    const uniforms={};
    if(material.onBeforeCompile){const shader={uniforms,vertexShader:'#include <common>\n#include <begin_vertex>\n#include <project_vertex>',fragmentShader:'#include <common>\n#include <map_fragment>'};material.onBeforeCompile(shader);}
    let kind=material.isMeshBasicMaterial?1:0;
    if(material.name==='apron_wet')kind=2;else if(material.name==='sea')kind=3;
    else if(uniforms.uKind)kind=4+uniforms.uKind.value;
    else if(material.isShaderMaterial){
      const v=material.vertexShader,f=material.fragmentShader;
      const effect=material.name==='fx_lit'?4:material.name==='fx_add'?5:
        v.includes('uniform float uTilt')?0:v.includes('attribute float aType')?1:
        v.includes('uDrip')&&v.includes('aSeed')?2:v.includes('sHash')&&v.includes('aSeed')?3:
        v.includes('skinning_pars_vertex')&&f.includes('uGain')?6:-1;
      if(effect<0)throw Error('JIMAO-SOURCE-EFFECT-CONTRACT '+material.name);
      kind=7+effect;
      if(material.uniforms.uSoft?.value)throw Error('JIMAO-SOURCE-SOFT-DEPTH-REQUIRES-LIVE-TEXTURE');
    }
    const ids=kind===2?[uniforms.uMask?.value,uniforms.uMarks?.value,uniforms.uDetail?.value,uniforms.uDetailN?.value]
      :kind===3?[null,null,uniforms.uDetail?.value,uniforms.uDetailN?.value]
      :kind>=7?[material.uniforms.uTex?.value||material.uniforms.uMask?.value,null,null,null]
      :[material.map,material.roughnessMap,material.normalMap,null];
    const textures=ids.map((t,j)=>this.texture(t,j===2?'normal':'base'));
    const id=this.materials.length,pointer=this.allocate(128);
    const T=JimaoSource.THREE,factors=[T.ZeroFactor,T.OneFactor,T.SrcAlphaFactor,T.OneMinusSrcAlphaFactor,T.DstAlphaFactor,T.OneMinusDstAlphaFactor,T.SrcColorFactor,T.OneMinusSrcColorFactor,T.DstColorFactor,T.OneMinusDstColorFactor];
    const factor=value=>{const i=factors.indexOf(value);if(i<0)throw Error('JIMAO-SOURCE-BLEND-FACTOR '+value);return i;};
    let blend=[0,1,0,1],enabled=material.transparent&&material.blending!==T.NoBlending;
    if(enabled){
      if(material.blending===T.NormalBlending)blend=[material.premultipliedAlpha?1:2,3,1,3];
      else if(material.blending===T.AdditiveBlending)blend=[material.premultipliedAlpha?1:2,1,1,1];
      else if(material.blending===T.CustomBlending){
        if(material.blendEquation!==T.AddEquation||(material.blendEquationAlpha!==null&&material.blendEquationAlpha!==T.AddEquation))throw Error('JIMAO-SOURCE-BLEND-EQUATION');
        blend=[material.blendSrc,material.blendDst,material.blendSrcAlpha??material.blendSrc,material.blendDstAlpha??material.blendDst].map(factor);
      }else throw Error('JIMAO-SOURCE-BLEND-MODE '+material.blending);
    }
    if(![T.FrontSide,T.BackSide,T.DoubleSide].includes(material.side))throw Error('JIMAO-SOURCE-CULL-SIDE');
    const pipelineState=material.side+(material.depthTest?4:0)+(material.depthWrite?8:0)+(enabled?16:0)+blend.reduce((v,f,i)=>v+(f<<(5+i*4)),0);
    this.materials.push({id,material,uniforms,kind,view,textures,pointer,pipelineState,transparent:material.transparent,depthWrite:material.depthWrite,
      effect:kind>=7,uniformPointer:kind>=7?this.allocate(704):0,
      premultiplied:material.premultipliedAlpha,
      additive:material.blending===JimaoSource.THREE.AdditiveBlending});this.materialIds.set(key,id);this.updateMaterial(this.materials[id]);return id;
  }
  updateMaterial(record){
    const m=record.material,u=record.uniforms,s=m.userData.sl;
    const color=m.color||{r:1,g:1,b:1},p=s?.uSlWetP.value||{x:0,y:1,z:0,w:0},macro=s?.uSlMacro.value||{x:0,y:0,z:1,w:0};
    const uv=m.map?.repeat||{x:1,y:1},offset=m.map?.offset||{x:0,y:0};
    const a=[color.r,color.g,color.b,m.opacity??1,m.roughness??1,m.metalness??0,m.alphaTest||0,m.opacity??1,
      uv.x,uv.y,offset.x,offset.y,p.x,p.y,p.z,p.w,macro.x,macro.y,macro.z,macro.w,
      record.kind,m.defines?.SL_TRIPLANAR!==undefined?s.uSlUv.value.z:0,Number(m.defines?.SL_TINT??3),m.defines?.SL_FX!==undefined?1:0,
      s?.uSlWet.value??1,s?.uSlX.value.x??1,m.normalScale?.x??1,this.render.post.fade||0,0,0,0,0];
    if(record.kind===2){const r=u.uMaskRect.value,k=u.uMarkRect.value;a.splice(8,4,r.x,r.y,r.z,u.uMarkRes.value);a.splice(16,4,k.x,k.y,k.z,k.w);a[24]=u.uWetG.value;a[25]=u.uRain.value;a[26]=u.uMaskRes.value;}
    if(record.kind>=4)a[25]=u.uRain?.value??1;
    const emission=m.emissive||{r:0,g:0,b:0},gain=m.emissiveIntensity??1;
    a.splice(28,4,emission.r*gain,emission.g*gain,emission.b*gain,(m.userData.interior?-1:1)*(m.envMapIntensity??1));
    HEAPF32.set(a,record.pointer/4);
    if(record.effect)this.updateEffect(record);
  }
  updateEffect(record){
    const u=record.material.uniforms,values=new Float32Array(176),kind=record.kind-7;
    const view=this.context.camera.matrixWorldInverse.elements;
    for(let i=0;i<16;i++)values[i]=view[(i%4)*4+Math.floor(i/4)];
    const put=(slot,value)=>{if(!value)return;const a=value.isColor?[value.r,value.g,value.b]:value.toArray?value.toArray():value;values.set(a,16+slot*4);};
    const get=name=>u[name]?.value;
    put(0,get(kind===4?'uSun':kind===0?'uSun':'uSunDir'));
    put(6,get('uSunDir'));
    put(1,get(kind===4?'uAmbLo':'uSunCol'));put(2,get(kind===4?'uAmbHi':'uAmb'));
    if(kind===0){put(3,[get('uBright')]);put(4,get('uZen'));put(5,get('uHor'));}
    if(kind===1)put(3,['uSeed','uInt','uHeat','uJet'].map(get));
    if(kind===2||kind===3){put(3,[get('uRain'),get('uPix')||0,get('uDrip')||0,0]);put(4,get(kind===2?'uVel':'uMaskRect'));put(5,get('uBox'));
      get('uBoxMin').forEach((v,i)=>put(8+i,v));get('uBoxMax').forEach((v,i)=>put(12+i,v));get('uSky')?.forEach((v,i)=>put(16+i,v));}
    if(kind===4||kind===5){const atlas=get('uAtlas');put(3,[atlas.x,atlas.y,get('uPx'),0]);}
    if(kind===6){put(0,get('uColor'));put(3,[get('uGain')]);}
    HEAPF32.set(values,record.uniformPointer/4);
  }
  prepare(){
    this.defaults();this.noiseId=this.texture(this.sky.material.uniforms.tNoise.value,'base');
    this.prepareEnvironment();
    this.members=[];this.bucketMap=new Map();this.vertices=0;
    this.context.scene.updateMatrixWorld(true);
    this.context.scene.traverse(mesh=>{
      if(!mesh.isMesh||!mesh.geometry)return;
      if(mesh.name==='sky')return;
      const g=mesh.geometry,p=g.attributes.position;if(!p)return;
      if(!g.attributes.normal&&mesh.material?.isMeshStandardMaterial)throw Error('JIMAO-SOURCE-NORMAL-MISSING '+mesh.name);
      const view=!!(mesh.layers.mask&2),materials=Array.isArray(mesh.material)?mesh.material:[mesh.material];
      const groups=Array.isArray(mesh.material)&&g.groups.length?g.groups:[{start:0,count:g.index?.count??p.count,materialIndex:0}];
      for(const group of groups){const material=materials[group.materialIndex||0];if(!material)throw Error('JIMAO-SOURCE-MATERIAL-GROUP');
        const id=this.material(material,view);if(id<0)continue;
        const start=Math.max(group.start,g.drawRange.start),end=Math.min(group.start+group.count,g.drawRange.start+g.drawRange.count,g.index?.count??p.count);
        if(start>=end)continue;
        const instances=mesh.isInstancedMesh?mesh.instanceMatrix.count:g.isInstancedBufferGeometry?(g.attributes.aSeed||g.attributes.aPos).count:1;
        const count=(end-start)*instances;if(count%3)throw Error('JIMAO-SOURCE-TRIANGLE-TOPOLOGY '+mesh.name);
        const bucketKey=id+'/'+Number(mesh.castShadow)+'/'+Number(mesh.receiveShadow);
        let bucket=this.bucketMap.get(bucketKey);if(!bucket){bucket={id,capacity:0,count:0,pointer:0,members:[],view,castShadow:mesh.castShadow,receiveShadow:mesh.receiveShadow,dirty:true};this.bucketMap.set(bucketKey,bucket);this.buckets.push(bucket);}
        const firstOffsets=new Int32Array(end-start),seen=new Map();
        for(let j=start;j<end;j++){const index=g.index?g.index.getX(j):j,prior=seen.get(index);firstOffsets[j-start]=prior===undefined?-1:prior;if(prior===undefined)seen.set(index,(j-start)*24);}
        const member={mesh,start,end,firstOffsets,offset:bucket.capacity,count,lastMatrix:null,positionsVersion:-1,normalsVersion:-1,cache:null};
        bucket.capacity+=count;bucket.members.push(member);this.vertices+=count;
      }
    });
    for(const b of this.buckets)b.pointer=this.allocate(b.capacity*96);
    this.buckets.sort((a,b)=>Number(a.view)-Number(b.view)||Number(this.materials[a.id].transparent)-Number(this.materials[b.id].transparent));
    this.cameraPointer=this.allocate(48*4);this.postPointer=this.allocate(512);this.shadowPointer=this.allocate(96);this.lightingPointer=this.allocate(256);this.reflectionPointer=this.allocate(240);
    HEAPF32.fill(0,this.reflectionPointer/4,this.reflectionPointer/4+60);
    this.render.camera.updateMatrixWorld(true);if(this.reflectionPass)this.reflectionPass(this.render.renderer,this.context.scene,this.context.camera);
    this.bindPlanarBuckets();
    this.capture();
    window.__arpSourceContract={version:1,sourceSha256:'9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966',
      meshes:this.buckets.reduce((n,b)=>n+b.members.length,0),vertices:this.vertices,materials:this.materials.length,generators:this.recipes.length,
      runtimeGeneration:true,staticMeshFiles:0,bakedMaterialFiles:0};
    console.log('SourceSceneBridge/1',window.__arpSourceContract);
  }
  prepareEnvironment(){
    const exterior=this.environmentPlan(256),interior=this.environmentPlan(128);
    this.environmentGeometries=exterior.geometries;this.environmentPasses=exterior.passes;
    this.interiorEnvironment=interior;
  }
  environmentPlan(size){
    // The original PMREMGenerator builds the LOD geometry, weights, pole axes and pass sequence.
    // This renderer records that CPU plan; all raster work is subsequently owned by ARP.
    const T=JimaoSource.THREE,geometryIds=new Map(),geometries=[],passes=[],cameras=[];
    let target=null;
    const recorder={compile(){},autoClear:false,toneMapping:0,getClearColor(out){out.set(0);},state:{buffers:{depth:{getReversed:()=>false}}},setRenderTarget(value){target=value;},render:(mesh,camera)=>{
      if(mesh.isScene){camera.updateMatrixWorld(true);const pointer=this.allocate(80),v=target.viewport;
        HEAPF32.set([...Array(16)].map((_,i)=>camera.matrixWorldInverse.elements[(i%4)*4+Math.floor(i/4)]).concat(camera.position.toArray(),camera.fov),pointer/4);cameras.push({pointer,viewport:[v.x,v.y,v.z,v.w]});return;}
      if(mesh.material.name==='PMREM.Background')return;
      if(!target||!mesh.material.uniforms.envMap)throw Error('JIMAO-SOURCE-PMREM-PASS');
      let geometry=geometryIds.get(mesh.geometry);
      if(geometry===undefined){geometry=geometries.length;geometryIds.set(mesh.geometry,geometry);const g=mesh.geometry,a=new Float32Array(g.attributes.position.count*6);
        for(let i=0;i<g.attributes.position.count;i++)a.set([g.attributes.position.getX(i),g.attributes.position.getY(i),g.attributes.position.getZ(i),g.attributes.uv.getX(i),g.attributes.uv.getY(i),g.attributes.faceIndex.getX(i)],i*6);
        const pointer=this.allocate(a.byteLength);HEAPF32.set(a,pointer/4);geometries.push({pointer,count:g.attributes.position.count});}
      const u=mesh.material.uniforms,values=new Float32Array(32);values.set([u.samples.value,Number(u.latitudinal.value),u.dTheta.value,1,...u.poleAxis.value.toArray(),u.mipInt.value]);values.set(u.weights.value,8);
      values.set([0,pmrem._lodMax,1/target.width,1/target.height],28);
      const pointer=this.allocate(128);HEAPF32.set(values,pointer/4);const v=target.viewport;
      passes.push({geometry,pointer,target:target===pmrem._pingPongRenderTarget?1:0,viewport:[v.x,v.y,v.z,v.w]});
    }};
    const pmrem=new T.PMREMGenerator(recorder);pmrem._setSize(size);const output=pmrem._allocateTargets();
    // Register the original largest LOD through a source-planned blur, then discard only that recording.
    pmrem._halfBlur(output,pmrem._pingPongRenderTarget,0,0,.01,'latitudinal');passes.length=0;
    if(size===128&&this.context){const box=this.context.level.interiorBoxes[0],position=new T.Vector3((box.min.x+box.max.x)/2,box.min.y+Math.min(2.4,(box.max.y-box.min.y)*.4),(box.min.z+box.max.z)/2);
      pmrem._sceneToCubeUV(this.context.scene,.15,300,output,position);}
    pmrem._applyPMREM(output);
    if(output.width!==3*size||output.height!==4*size||passes.length!==2*(Math.log2(size)+2))throw Error('JIMAO-SOURCE-PMREM-REVISION');
    pmrem.dispose();
    return {geometries,passes,cameras,width:output.width,height:output.height,size};
  }
  visible(mesh){for(let p=mesh;p;p=p.parent)if(!p.visible)return false;return true;}
  skinPalette(mesh){
    if(mesh.morphTargetInfluences?.some(v=>v!==0))throw Error('JIMAO-SOURCE-MORPH-CONTRACT');
    const T=JimaoSource.THREE;let cache=mesh.userData.arpSkinPalette;
    if(!cache){cache={frame:-1,matrices:new Float32Array(mesh.skeleton.boneMatrices.length),matrix:new T.Matrix4()};mesh.userData.arpSkinPalette=cache;}
    if(cache.frame!==this.frame){mesh.skeleton.update();for(let j=0;j<mesh.skeleton.bones.length;j++){
      cache.matrix.fromArray(mesh.skeleton.boneMatrices,j*16).premultiply(mesh.bindMatrixInverse).multiply(mesh.bindMatrix);cache.matrix.toArray(cache.matrices,j*16);
    }cache.frame=this.frame;}
    return cache.matrices;
  }
  skinVertex(mesh,index,p,n,palette){
    const g=mesh.geometry,weights=g.attributes.skinWeight,indices=g.attributes.skinIndex;
    const x=p.x,y=p.y,z=p.z,nx=n.x,ny=n.y,nz=n.z;let px=0,py=0,pz=0,ox=0,oy=0,oz=0;
    for(let c=0;c<4;c++){const weight=weights.array[index*weights.itemSize+c];if(weight===0)continue;
      const at=indices.array[index*indices.itemSize+c]*16,m=palette;
      px+=weight*(m[at]*x+m[at+4]*y+m[at+8]*z+m[at+12]);py+=weight*(m[at+1]*x+m[at+5]*y+m[at+9]*z+m[at+13]);pz+=weight*(m[at+2]*x+m[at+6]*y+m[at+10]*z+m[at+14]);
      ox+=weight*(m[at]*nx+m[at+4]*ny+m[at+8]*nz);oy+=weight*(m[at+1]*nx+m[at+5]*ny+m[at+9]*nz);oz+=weight*(m[at+2]*nx+m[at+6]*ny+m[at+10]*nz);
    }p.set(px,py,pz);n.set(ox,oy,oz).normalize();
  }
  captureEffect(member,dst,offset,record){
    const mesh=member.mesh,g=mesh.geometry,kind=record.kind-7,T=JimaoSource.THREE;
    const instances=g.isInstancedBufferGeometry?g.instanceCount:1;
    const p=new T.Vector3(),n=new T.Vector3(),x=new T.Vector3(1,0,0).transformDirection(mesh.matrixWorld),y=new T.Vector3(0,1,0).transformDirection(mesh.matrixWorld),nm=new T.Matrix3().getNormalMatrix(mesh.matrixWorld);
    const read=(a,i)=>a?[a.getX(i),a.getY(i),a.getZ(i),a.getW(i)]:[0,0,0,0];
    let count=0;
    for(let ins=0;ins<instances;ins++)for(let j=member.start;j<member.end;j++){
      const index=g.index?g.index.getX(j):j;mesh.getVertexPosition(index,p);
      if(kind===0||kind===1||kind===6){p.applyMatrix4(mesh.matrixWorld);n.fromBufferAttribute(g.attributes.normal||g.attributes.position,index);
        if(kind===0)n.set(0,-record.material.uniforms.uTilt.value,1);
        if(mesh.isSkinnedMesh){const z=new T.Vector3();mesh.applyBoneTransform(index,z);mesh.applyBoneTransform(index,n);n.sub(z);}
        n.applyNormalMatrix(nm);}
      else n.set(0,1,0);
      const uv=g.attributes.uv,seed=g.attributes.aSeed;
      const a=seed?read(seed,ins):g.attributes.aPos?read(g.attributes.aPos,ins):[x.x,x.y,x.z,0];
      const b=g.attributes.aAxis?read(g.attributes.aAxis,ins):[y.x,y.y,y.z,0];
      const c=g.attributes.aCol?read(g.attributes.aCol,ins):[1,1,1,1];
      const d=g.attributes.aMisc?read(g.attributes.aMisc,ins):[g.attributes.aType?.getX(index)||0,0,0,0];
      if((offset+count+1)*24>dst.length)throw Error('JIMAO-SOURCE-EFFECT-VERTEX-ADMISSION');
      dst.set([p.x,p.y,p.z,uv?.getX(index)||0,...a,...b,...c,...d,n.x,n.y,n.z,uv?.getY(index)||0],(offset+count)*24);count++;
    }
    return count;
  }
  capture(){
    if(!this.context)return;
    const T=JimaoSource.THREE;
    this.context.scene.updateMatrixWorld(true);
    const p=new T.Vector3(),n=new T.Vector3(),axisX=new T.Vector3(),axisY=new T.Vector3(),normalMatrix=new T.Matrix3(),matrix=new T.Matrix4(),instance=new T.Matrix4(),zero=new T.Vector3();
    for(const b of this.buckets){
      let count=0,dirty=false;const dst=new Float32Array(HEAPF32.buffer,b.pointer,b.capacity*24);
      for(const member of b.members){
        const mesh=member.mesh;if(!this.visible(mesh))continue;
        if(this.materials[b.id].effect){
          const record=this.materials[b.id],g=mesh.geometry;
          const versions=Object.values(g.attributes).map(a=>a.version),matrices=mesh.matrixWorld.elements;
          const effectCount=(member.end-member.start)*(g.isInstancedBufferGeometry?g.instanceCount:1);
          const tilt=record.material.uniforms.uTilt?.value;
          const changed=mesh.isSkinnedMesh||!member.effectVersions||versions.some((v,i)=>v!==member.effectVersions[i])||
            matrices.some((v,i)=>v!==member.lastMatrix[i])||member.effectCount!==effectCount||member.effectTilt!==tilt;
          if(changed){if(!member.cache)member.cache=new Float32Array(member.count*24);
            member.effectCount=this.captureEffect(member,member.cache,0,record);member.effectVersions=versions;member.lastMatrix=[...matrices];member.effectTilt=tilt;}
          if(changed||member.lastOffset!==count){dst.set(member.cache.subarray(0,member.effectCount*24),count*24);dirty=true;}
          member.lastOffset=count;count+=member.effectCount;continue;
        }
        const activeCount=(member.end-member.start)*(mesh.isInstancedMesh?mesh.count:1);
        if(activeCount>member.count)throw Error('JIMAO-SOURCE-INSTANCE-ADMISSION '+mesh.name);
        if(!activeCount)continue;
        const g=mesh.geometry,position=g.attributes.position,normal=g.attributes.normal,uv=g.attributes.uv,color=g.attributes.color;
        const material=Array.isArray(mesh.material)?null:mesh.material;
        const matrices=mesh.matrixWorld.elements,changed=mesh.isSkinnedMesh||!member.lastMatrix||member.instanceVersion!==mesh.instanceMatrix?.version||member.instanceCount!==mesh.count||member.positionsVersion!==position.version||member.normalsVersion!==normal?.version||matrices.some((v,i)=>v!==member.lastMatrix[i]);
        if(changed){
          if(!member.cache)member.cache=new Float32Array(member.count*24);
          const cache=member.cache,palette=mesh.isSkinnedMesh?this.skinPalette(mesh):null;let at=0;
          for(let ins=0;ins<(mesh.isInstancedMesh?mesh.count:1);ins++){
            const instanceStart=at;
            if(mesh.isInstancedMesh){mesh.getMatrixAt(ins,instance);matrix.multiplyMatrices(mesh.matrixWorld,instance);}else matrix.copy(mesh.matrixWorld);
            normalMatrix.getNormalMatrix(matrix);axisX.set(1,0,0).transformDirection(matrix);axisY.set(0,1,0).transformDirection(matrix);
            for(let j=member.start;j<member.end;j++){
              const index=g.index?g.index.getX(j):j;const local=position;
              const prior=member.firstOffsets[j-member.start];if(prior>=0){cache.copyWithin(at,instanceStart+prior,instanceStart+prior+24);at+=24;continue;}
              p.fromBufferAttribute(position,index);
              if(normal)n.fromBufferAttribute(normal,index);else n.set(0,1,0);
              if(palette)this.skinVertex(mesh,index,p,n,palette);
              p.applyMatrix4(matrix);n.applyNormalMatrix(normalMatrix);
              cache[at++]=p.x;cache[at++]=p.y;cache[at++]=p.z;cache[at++]=n.x;cache[at++]=n.y;cache[at++]=n.z;
              cache[at++]=uv?uv.getX(index):0;cache[at++]=uv?uv.getY(index):0;
              const vertexColor=color&&this.materials[b.id].material.vertexColors;
              cache[at++]=vertexColor?color.getX(index):1;cache[at++]=vertexColor?color.getY(index):1;cache[at++]=vertexColor?color.getZ(index):1;cache[at++]=vertexColor&&color.itemSize>3?color.getW(index):1;
              cache[at++]=local.getX(index);cache[at++]=local.getY(index);cache[at++]=local.getZ(index);
              cache[at++]=normal?normal.getX(index):0;cache[at++]=normal?normal.getY(index):1;cache[at++]=normal?normal.getZ(index):0;
              cache[at++]=axisX.x;cache[at++]=axisX.y;cache[at++]=axisX.z;cache[at++]=axisY.x;cache[at++]=axisY.y;cache[at++]=axisY.z;
            }
          }
          member.lastMatrix=[...matrices];member.positionsVersion=position.version;member.normalsVersion=normal?.version;member.instanceVersion=mesh.instanceMatrix?.version;member.instanceCount=mesh.count;dirty=true;
        }
        if(changed||member.lastOffset!==count||b.count!==b.lastCount){dst.set(member.cache.subarray(0,activeCount*24),count*24);dirty=true;}
        member.lastOffset=count;count+=activeCount;
      }
      b.dirty=dirty||b.count!==count;b.lastCount=b.count;b.count=count;this.updateMaterial(this.materials[b.id]);
    }
    const camera=this.context.camera,viewCamera=this.context.viewCamera;
    const transpose=m=>[...Array(16)].map((_,i)=>m.elements[(i%4)*4+Math.floor(i/4)]);
    if(this.planarCapture){const c=this.planarCapture.camera,u=this.context.ground.uniforms,t=this.planarCapture.target;
      HEAPF32.set([...transpose(c.matrixWorldInverse),...transpose(c.projectionMatrix),...c.position.toArray(),this.context.time.t,...transpose(u.uReflMatrix.value),u.uReflScale.value.x,u.uReflScale.value.y,u.uReflLod.value,u.uReflOn.value,t.width,t.height,1+Math.floor(Math.log2(Math.max(t.width,t.height))),0],this.reflectionPointer/4);}
    const shadow=this.sun.shadow.camera;shadow.position.copy(this.sun.position);shadow.lookAt(this.sun.target.position);shadow.updateMatrixWorld(true);
    HEAPF32.set([...transpose(shadow.matrixWorldInverse),shadow.left,shadow.right,shadow.bottom,shadow.top,shadow.near,shadow.far,this.shadowFit.width,this.shadowFit.height],this.shadowPointer/4);
    const lighting=new Float32Array(64);lighting.set([this.shadowFit.width,this.shadowFit.height,this.shadowFit.depth,this.context.quality.name==='low'?10:16]);
    for(let i=0;i<this.lights.length;i++){const l=this.lights[i];lighting.set([l.position.x,l.position.y,l.position.z,l.distance,l.color.r*l.intensity,l.color.g*l.intensity,l.color.b*l.intensity,l.decay],4+i*8);}
    lighting.set([...JimaoSource.sun.dir.toArray(),this.context.quality.shadow],52);lighting.set([...JimaoSource.sun.color.toArray().map(v=>v*JimaoSource.sun.intensity),0],56);
    const room=this.context.level.interiorBoxes[0];lighting[60]=Number(camera.position.x>room.min.x&&camera.position.x<room.max.x&&camera.position.z>room.min.z&&camera.position.z<room.max.z&&camera.position.y<room.max.y);
    HEAPF32.set(lighting,this.lightingPointer/4);
    HEAPF32.set([...transpose(camera.matrixWorldInverse),...transpose(viewCamera.matrixWorldInverse),camera.position.x,camera.position.y,camera.position.z,this.context.time.t,
      camera.fov,viewCamera.fov,camera.aspect,this.context.render.exposure,...this.context.render.sunDir.toArray(),this.context.render.post.fade],this.cameraPointer/4);
    const pp=new Float32Array(128),post=this.render.post,tune=this.render.tune,dt=this.context.time.dt,quality=this.context.quality;
    pp.set(transpose(camera.matrixWorld),16);
    const put=(slot,array)=>pp.set(array,32+slot*4),sun=JimaoSource.sun,sky=this.sky.material.uniforms;
    const projected=sun.dir.clone().multiplyScalar(500).add(camera.position).project(camera),direction=camera.getWorldDirection(new T.Vector3());
    const sunOn=direction.dot(sun.dir)>.05?1-T.MathUtils.clamp((Math.max(Math.abs(projected.x),Math.abs(projected.y))-1)/.3,0,1):0;
    const tan=Math.tan(camera.fov*Math.PI/360),box=this.context.level.interiorBoxes[0];
    put(0,[camera.position.x,camera.position.y,camera.position.z,this.context.time.t]);put(1,[tan*camera.aspect,tan,camera.near,camera.far]);
    put(2,[this.render.exposure,tune.key,tune.minExposure,tune.maxExposure]);
    put(3,[Number(this.render.autoExposure),this.frame<2?1:1-Math.exp(-dt/tune.adaptTau),this.frame<2?1:1-Math.exp(-dt/.12),camera.aspect]);
    put(4,[projected.x*.5+.5,projected.y*.5+.5,sunOn,T.MathUtils.clamp(post.flash,0,1)]);
    put(5,[sun.color.r*sun.intensity*tune.volSunScale,sun.color.g*sun.intensity*tune.volSunScale,sun.color.b*sun.intensity*tune.volSunScale,0]);
    const fog=JimaoSource.environment.fog;put(6,[fog.r*tune.volAmbient,fog.g*tune.volAmbient,fog.b*tune.volAmbient,T.MathUtils.clamp(post.fade,0,1)]);
    put(7,[box.min.x,box.min.y,box.min.z,tune.volInteriorDust]);put(8,[box.max.x,box.max.y,box.max.z,0]);
    put(9,[T.MathUtils.clamp(post.damage,0,1),T.MathUtils.clamp(post.lowHealth,0,1),T.MathUtils.clamp(post.ads,0,1),post.saturation]);
    put(10,[quality.bloom?tune.bloom:0,quality.bloom?tune.dirt:0,quality.bloom?tune.streak:0,tune.flare]);put(11,[tune.ca,tune.vignette,tune.grain,tune.sharpen]);
    put(12,[tune.agxMix,Number(quality.ao),Number(quality.volSteps>0),1]);put(13,[quality.volSteps,quality.name==='low'?8:quality.name==='ultra'?16:12,0,0]);
    const vp=new T.Matrix4().multiplyMatrices(camera.projectionMatrix,camera.matrixWorldInverse);
    const shutter=quality.motionBlur&&this.previousViewProjection&&dt>0?Math.min(.5,1/190/Math.max(dt,.001)):0;
    put(14,[shutter,Module.canvas.width,Module.canvas.height,0]);pp.set(transpose(vp.clone().invert()),96);pp.set(transpose(this.previousViewProjection||vp),112);this.previousViewProjection=vp;
    HEAPF32.set(pp,this.postPointer/4);
    this.frame++;
  }
  step(){if(this.loop)this.loop();}
}
window.ArpSource=new ArpSourceBridge();
window.arpStart=async()=>{
  JimaoSource.installGenerator((name,definition)=>ArpSource.generateSet(name,definition));
  JimaoSource.installRenderer(context=>ArpSource.makeRenderer(context));
  await JimaoSource.boot();
};
window.addEventListener('unhandledrejection',event=>{window.__fatal=String(event.reason?.stack||event.reason);console.error(window.__fatal);});
