// Source-data extraction only. No rendering, asset baking, or browser is involved.
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const root = path.resolve(__dirname, '..');
const sandbox = {console, performance, setTimeout, clearTimeout, URLSearchParams,AbortController,
  document: {getElementById(){return null;}},
  window: {addEventListener(){}}, navigator:{}, location:{search:''}};
try{vm.runInNewContext(fs.readFileSync(path.join(root, 'web/source/original.cpu.js'), 'utf8'), sandbox);}catch(error){console.log(error.message);process.exit(1);}
const source = sandbox.window.JimaoSource;
const pmrem=new source.THREE.PMREMGenerator({compile(){}});
pmrem._setSize(256);pmrem._allocateTargets();
const pmremSource={vertex:pmrem._blurMaterial.vertexShader,fragment:pmrem._blurMaterial.fragmentShader,defines:pmrem._blurMaterial.defines};
source.softShadow({width:1,height:1,depth:1});
const softShadow=source.THREE.ShaderChunk.shadowmap_pars_fragment;
const sky=source.sky(source.noise());
const skySource={fragment:sky.material.fragmentShader,uniforms:Object.fromEntries(Object.entries(sky.material.uniforms).filter(([key])=>key!=='tNoise').map(([key,u])=>[key,u.value?.isColor?{r:u.value.r,g:u.value.g,b:u.value.b}:u.value]))};
const out = path.resolve(root, '../../build/jimao-replica-assessment/procedural-source.json');
fs.writeFileSync(out, JSON.stringify({procedural:source.procedural,chunks:source.shaderChunks,sets:source.sets,definitions:source.definitions,sky:skySource,post:source.postSource,pmrem:pmremSource,softShadow,threeChunks:source.THREE.ShaderChunk},null,2));
console.log(out);
