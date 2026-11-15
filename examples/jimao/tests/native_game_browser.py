"""Exercise the native shipping game and its explicit test-only fixture."""
import argparse,json,time
from pathlib import Path
from source_browser import SourceBrowser

p=argparse.ArgumentParser();p.add_argument('--port',type=int,default=9338);p.add_argument('--output',type=Path,required=True);p.add_argument('--fixture',action='store_true');a=p.parse_args()
a.output.mkdir(parents=True,exist_ok=True)
b=SourceBrowser(a.port,'arp_jimao_native_game_smoke' if a.fixture else 'arp_jimao_source')
def state():return b.js('({fatal:window.__fatal,errors:window.__errors,ready:window.__ready,frames:window.__frames,game:Module.jimaoState,implementation:Module.jimaoImplementation,gpuErrors:Module.webGpuUncapturedErrors,boot:document.getElementById("boot-msg").textContent})')
def wait(predicate,seconds=180):
 end=time.monotonic()+seconds
 while time.monotonic()<end:
  s=state();assert not s.get('fatal') and not s.get('errors') and not s.get('gpuErrors'),s
  if predicate(s):return s
  time.sleep(.2)
 raise TimeoutError(s)
def key(code,on):b.call('Input.dispatchKeyEvent',{'type':'keyDown' if on else 'keyUp','code':code,'key':code[3:] if code.startswith('Key') else code,'windowsVirtualKeyCode':ord(code[3:]) if code.startswith('Key') else {'Enter':13,'Space':32}.get(code,0)})

def click(selector):
 b.click(selector)
def framewait(count):
 start=state()['frames'];return wait(lambda s:s['frames']>=start+count)
report={'title':wait(lambda s:s.get('frames',0)>3)}
assert report['title']['implementation']=='ARP C++/Wasm'
requests=b.js('performance.getEntriesByType("resource").map(x=>x.name)')
assert not any(any(x in u.lower() for x in ['original.cpu','arp-adapter','three.module','three.js']) for u in requests),requests
click('[data-act=deploy]')
if a.fixture:b.js('Module._jimao_smoke(0,0,0,0)')
wait(lambda s:s['game']['phase']==2)
report['audio']=b.js('Module.jimaoAudioDevices.map(d=>({state:d.context.state,error:d.error,liveSources:d.liveSources}))')
assert report['audio'] and all(d['state']=='running' and not d.get('error') for d in report['audio']),report['audio']
# Use keyboard turn/fire to exercise the native path without pointer-lock assumptions.
b.screenshot(a.output/'playing.png');before=state()['game'];key('KeyW',True);framewait(12);key('KeyW',False)
report['movement']=state();assert abs(report['movement']['game']['x']-before['x'])+abs(report['movement']['game']['z']-before['z'])>.05
key('Enter',True);framewait(9);key('Enter',False);report['fire']=state();assert report['fire']['game']['ammo']<30
key('KeyR',True);framewait(1);key('KeyR',False);wait(lambda s:s['game']['ammo']==30 and not s['game']['reload'])
key('KeyP',True);framewait(1);key('KeyP',False);report['pause']=wait(lambda s:s['game']['phase']==3)
click('[data-act=resume]');wait(lambda s:s['game']['phase']==2)
if a.fixture:
 b.js('Module._jimao_smoke(2,0,0,0)');report['dead']=wait(lambda s:s['game']['phase']==4)
 click('[data-act=retry]');wait(lambda s:s['game']['phase']==2)
 b.js('Module._jimao_smoke(1,-32,0,6)');b.js('Module._jimao_smoke(3,0,0,0)');framewait(1);b.js('Module._jimao_smoke(3,0,0,0)');framewait(1);b.js('Module._jimao_smoke(3,0,0,0)');report['relays']=wait(lambda s:s['game']['cuts']==3)
 b.js('Module._jimao_smoke(1,29,0,20)');report['complete']=wait(lambda s:s['game']['phase']==5)
 b.screenshot(a.output/'complete.png')
report['final']=state();report['requests']=requests
(a.output/'browser-report.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
print(json.dumps(report['final'],ensure_ascii=False))
