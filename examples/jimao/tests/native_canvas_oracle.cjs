// Original Pb runs only as an independent drawing-command oracle.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const assert=require('node:assert/strict'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'),binary=path.resolve(process.argv[2]);
const sha='9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966';
let code=fs.readFileSync(path.join(root,'web/source/original.cpu.js'),'utf8');assert(code.startsWith('// Source SHA256: '+sha));
const marker='window.JimaoSource={';assert.equal(code.split(marker).length,2);code=code.replace(marker,marker+'roadMarks:Pb,');
const method={setLineDash:4,beginPath:5,moveTo:6,lineTo:7,stroke:8,strokeRect:9,fillRect:10,save:11,restore:12,
 translate:13,rotate:14,scale:15,fillText:19,rect:21,clip:22,closePath:23,fill:24,ellipse:25,quadraticCurveTo:26,setTransform:27};
const property={fillStyle:0,strokeStyle:1,lineWidth:2,lineCap:3,font:16,textAlign:17,textBaseline:18,globalCompositeOperation:20};
let commands=[];
const context=new Proxy({},{get(target,name){
 if(name==='measureText')return text=>{commands.push([28,[],text]);return {width:Array.from(text).reduce((s,c)=>s+(c.codePointAt(0)<128?53.25:100.5),0)};};
 assert(name in method,`unexpected method ${String(name)}`);return(...args)=>{
  if(name==='setLineDash')args=args[0];let text='';if(name==='fillText')text=args.shift();commands.push([method[name],args,text]);
 };
},set(target,name,value){assert(name in property,`unexpected property ${String(name)}`);
 let numbers=[],text='';if(typeof value==='number')numbers=[value];else if(value.startsWith('rgba('))numbers=value.slice(5,-1).split(',').map(Number);else text=value;
 commands.push([property[name],numbers,text]);return true;
}});
const sandbox={console,performance,setTimeout,clearTimeout,URLSearchParams,AbortController,
 document:{getElementById(){return null;},createElement(name){assert.equal(name,'canvas');return {getContext(type){assert.equal(type,'2d');return context;}};}},
 window:{addEventListener(){}},navigator:{},location:{search:''}};
vm.runInNewContext(code,sandbox);const source=sandbox.window.JimaoSource;
const wasm=binary.endsWith('.js');let numericValues=0,textBytes=0,maximumError=0,totalCommands=0;
for(const size of [128,256,512,1024,2048]) {
 commands=[];source.roadMarks(size);
 const run=cp.spawnSync(wasm?process.execPath:binary,wasm?[binary,'--oracle',String(size)]:['--oracle',String(size)],{encoding:'utf8',maxBuffer:8*1024*1024});
 assert.equal(run.status,0,run.stderr);const lines=run.stdout.trimEnd().split(/\r?\n/);assert.equal(lines.length,commands.length);
 for(let i=0;i<lines.length;i++){
  const fields=lines[i].trim().split(' '),op=+fields[0],count=+fields[1],values=fields.slice(2,2+count).map(Number),text=Buffer.from(fields[2+count]||'','hex').toString('utf8');
  const expected=commands[i];assert.equal(op,expected[0],`size ${size} op ${i}`);assert.equal(count,expected[1].length,`args ${i}`);assert.equal(text,expected[2],`text ${i}`);textBytes+=Buffer.byteLength(text);
  for(let j=0;j<count;j++){const error=Math.abs(values[j]-expected[1][j]);assert(error<1e-12,`size ${size} command ${i}/${j}: ${values[j]} vs ${expected[1][j]}`);numericValues++;maximumError=Math.max(maximumError,error);}
 }totalCommands+=commands.length;
}
const report={type:'JimaoNativeRoadMarkCommandDifferential',contractVersion:1,success:true,sourceSha256:sha,binary,
 profiles:5,totalCommands,numericValues,textBytes,maximumError,platform:wasm?'Wasm/Node':'Windows/MinGW',productionUsesOriginalJs:false};
if(process.argv[3])fs.writeFileSync(process.argv[3],JSON.stringify(report,null,2)+'\n');console.log(JSON.stringify(report,null,2));
