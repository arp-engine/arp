"""Browser inspection and real WebGPU source-port smoke, driven through CDP."""
import argparse
import base64
import json
from pathlib import Path
import time
import urllib.request
import websocket

class SourceBrowser:
    def __init__(self,port=9338,page_match='arp_jimao_source'):
        page=next(p for p in json.load(urllib.request.urlopen(f'http://localhost:{port}/json')) if page_match in p.get('url',''))
        self.url=page['url']
        self.socket=websocket.create_connection(page['webSocketDebuggerUrl'],origin=f'http://localhost:{port}',timeout=120)
        self.serial=0
        self.events=[]
    def call(self,method,params=None):
        self.serial+=1;self.socket.send(json.dumps(dict(id=self.serial,method=method,params=params or {})))
        while True:
            r=json.loads(self.socket.recv())
            if 'method' in r:self.events.append(r)
            if r.get('id')==self.serial:
                if 'error' in r:raise RuntimeError(r)
                return r.get('result',{})
    def js(self,expression):
        r=self.call('Runtime.evaluate',dict(expression=expression,returnByValue=True))
        if 'exceptionDetails' in r:raise RuntimeError(r)
        return r['result'].get('value')
    def state(self):return self.js('({fatal:window.__fatal,errors:window.__errors,ready:window.__ready,arpReady:window.Module?.jimaoReady||window.ArpSource?.ready,frames:window.__frames||window.Module?.jimaoSourceFrames,contract:window.__arpSourceContract,stats:window.__stats?.(),boot:document.getElementById("boot-msg")?.textContent,gpuErrors:window.Module?.webGpuUncapturedErrors})')
    def wait(self,seconds=180):
        deadline=time.monotonic()+seconds
        while time.monotonic()<deadline:
            state=self.state()
            if state.get('fatal'):raise RuntimeError(state)
            if state.get('frames',0)>2:return state
            time.sleep(.2)
        raise TimeoutError(state)
    def screenshot(self,path):
        r=self.call('Page.captureScreenshot',dict(format='png'));Path(path).write_bytes(base64.b64decode(r['data']))
    def click(self,selector):
        point=self.js('(()=>{const r=document.querySelector('+json.dumps(selector)+').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()')
        for kind in ['mousePressed','mouseReleased']:
            self.call('Input.dispatchMouseEvent',dict(type=kind,button='left',clickCount=1,**point))

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--port',type=int,default=9338);parser.add_argument('--reload',action='store_true');parser.add_argument('--close',action='store_true');parser.add_argument('--wait',action='store_true');parser.add_argument('--screenshot');parser.add_argument('--js')
    args=parser.parse_args();b=SourceBrowser(args.port)
    if args.close:b.call('Browser.close');raise SystemExit(0)
    if args.reload:b.call('Page.enable');b.call('Page.navigate',dict(url=b.url))
    if args.js:print(json.dumps(b.js(args.js),ensure_ascii=False))
    else:print(json.dumps(b.wait() if args.wait else b.state(),ensure_ascii=False))
    if args.screenshot:b.screenshot(args.screenshot)
