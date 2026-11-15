"""Compare native road marking pixels with the source in one real font environment."""
import argparse
import json
from pathlib import Path
from engine_physics_browser import run

ROOT = Path(__file__).resolve().parents[3]
source = (ROOT / 'examples/jimao/web/source/original.cpu.js').read_text(encoding='utf-8')
sha = '9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966'
assert source.startswith('// Source SHA256: ' + sha)
assert source.count('window.JimaoSource={') == 1
source = source.replace('window.JimaoSource={', 'window.JimaoSource={roadMarks:Pb,')


def verify(call):
    # Source code enters only this test's isolated oracle closure. No production files change.
    expression = '''(()=>{
const original=(new Function('window','document',SOURCE+';return window.JimaoSource;'))(
 {addEventListener(){}},{getElementById(){return null;},createElement(name){const canvas=document.createElement(name),get=canvas.getContext.bind(canvas);
 canvas.getContext=type=>get(type,{willReadFrequently:true});return canvas;}});
const profiles=[];
for(const record of Module.jimaoRoadRaster){
 const n=record.resolution,texture=original.roadMarks(n),canvas=texture.image;
 const expected=canvas.getContext('2d').getImageData(0,0,n,n).data,actual=record.pixels;
 if(actual.length!==expected.length)throw Error('pixel length mismatch');
 let differentBytes=0,maximumError=0,fnv=2166136261;const examples=[],channels=[0,0,0,0];
 for(let i=0;i<expected.length;i++){
  if(actual[i]!==expected[i]){differentBytes++;channels[i%4]++;if(examples.length<16)examples.push([Math.floor(i/4)%n,Math.floor(i/4/n),i%4,actual[i],expected[i]]);}
  maximumError=Math.max(maximumError,Math.abs(actual[i]-expected[i]));
  fnv=Math.imul(fnv^actual[i],16777619)>>>0;
 }
 profiles.push({resolution:n,bytes:expected.length,differentBytes,maximumError,fnv1a:fnv,channels,examples});
 texture.dispose();
}
return {success:profiles.every(p=>p.differentBytes===0),profiles,
 rasterPolicy:'Canvas2D CPU / willReadFrequently:true',fontEnvironment:navigator.userAgent,sourceSha256:SHA,productionUsesOriginalJs:false};
})()'''.replace('SHA', json.dumps(sha)).replace('SOURCE', json.dumps(source))
    reply = call('Runtime.evaluate', dict(expression=expression, returnByValue=True))
    assert 'exceptionDetails' not in reply, reply
    value = reply['result']['value']
    assert value['success'], value
    return value


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('--port', type=int, default=9348)
    p.add_argument('--output', default='build/jimao-evidence/native-canvas-pixel-differential.json')
    a = p.parse_args()
    a.fixture = 'canvas'
    a.chrome = 'C:/Program Files/Google/Chrome/Application/chrome.exe'
    a.url = 'http://127.0.0.1:8098/arp_jimao_native_canvas_tests.html'
    run(a, verify)
