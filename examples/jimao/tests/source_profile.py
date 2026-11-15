"""Measure actual CPU capture and frame progress through the dedicated browser."""
import json,time
from source_browser import SourceBrowser
b=SourceBrowser()
print(json.dumps(b.js('({keys:Object.keys(ArpSource.context),quality:ArpSource.context.quality,adapter:Module.preinitializedWebGPUDevice?.adapterInfo})')))
b.js('''(()=>{const capture=ArpSource.capture.bind(ArpSource);window.__sourceCaptureTimes=[];ArpSource.capture=function(){let t=performance.now();capture();__sourceCaptureTimes.push(performance.now()-t);if(__sourceCaptureTimes.length>120)__sourceCaptureTimes.shift();};return true})()''')
before=b.js('Module.jimaoSourceFrames');start=time.monotonic();time.sleep(6)
print(json.dumps(b.js('({frames:Module.jimaoSourceFrames,times:__sourceCaptureTimes,quality:ArpSource.context.quality,game:Object.keys(ArpSource.context.game||{}),player:Object.keys(ArpSource.context.player||{})})')))
print('frames/seconds',b.js('Module.jimaoSourceFrames')-before,time.monotonic()-start)
print(json.dumps(b.js('ArpSource.buckets.flatMap(b=>b.members.filter(m=>m.mesh.isSkinnedMesh).map(m=>({name:m.mesh.name,count:m.count,vertices:m.mesh.geometry.attributes.position.count}))).sort((a,b)=>b.count-a.count).slice(0,20)')))
b.call('Profiler.enable');b.call('Profiler.start');time.sleep(4)
profile=b.call('Profiler.stop')['profile'];nodes=profile['nodes']
print(json.dumps(sorted([dict(function=n['callFrame']['functionName'],line=n['callFrame']['lineNumber'],hits=n.get('hitCount',0)) for n in nodes],key=lambda n:n['hits'],reverse=True)[:25]))
