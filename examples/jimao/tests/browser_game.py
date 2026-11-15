"""Real WebGPU/Wasm input smoke. Mutation hooks exist only in the smoke target."""
import argparse
import base64
import json
from pathlib import Path
import time
import urllib.request
import websocket


class Browser:
    def __init__(self, port, output):
        self.port, self.output, self.serial = port, output, 0
        self.output.mkdir(parents=True, exist_ok=True)
        pages = json.load(urllib.request.urlopen(f'http://localhost:{port}/json'))
        page = next(p for p in pages if 'arp_jimao' in p.get('url', ''))
        self.socket = websocket.create_connection(page['webSocketDebuggerUrl'], origin=f'http://localhost:{port}', timeout=30)

    def call(self, method, params=None):
        self.serial += 1
        self.socket.send(json.dumps(dict(id=self.serial, method=method, params=params or {})))
        while True:
            result = json.loads(self.socket.recv())
            if result.get('id') == self.serial:
                if 'error' in result:
                    raise RuntimeError(result)
                return result.get('result', {})

    def js(self, code):
        result = self.call('Runtime.evaluate', dict(expression=code, returnByValue=True))
        if 'exceptionDetails' in result:
            raise RuntimeError(result)
        return result['result'].get('value')

    def wait(self, predicate, seconds=45):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            state = self.js('({state:Module.jimaoState,error:document.getElementById("error").textContent})')
            if state.get('error'):
                raise RuntimeError(state['error'])
            if state.get('state') and predicate(state['state']):
                return state['state']
            time.sleep(.05)
        raise TimeoutError(state)

    def key(self, code, down=None):
        for event in ([down] if down is not None else [True, False]):
            self.call('Input.dispatchKeyEvent', dict(type='keyDown' if event else 'keyUp', code=code, key=code[3:] if code.startswith('Key') else code))

    def screenshot(self, name):
        result = self.call('Page.captureScreenshot', dict(format='png'))
        (self.output / (name + '.png')).write_bytes(base64.b64decode(result['data']))

    def run(self):
        self.call('Page.enable')
        self.call('Page.bringToFront')
        self.wait(lambda s: s['frames'] > 2)
        assert self.js('!!navigator.gpu && Module.preinitializedWebGPUDevice instanceof GPUDevice')
        self.screenshot('menu')
        self.key('Enter')
        self.wait(lambda s: s['phase'] == 1)
        before = self.js('Module.jimaoState')
        self.key('KeyD', True)
        time.sleep(.4)
        self.key('KeyD', False)
        moved = self.js('Module.jimaoState')
        assert ((moved['x']-before['x'])**2+(moved['z']-before['z'])**2)**.5 > .25
        self.screenshot('playing')
        self.js('Module.dragMode=true')
        yaw_before=self.js('Module.jimaoState.yaw')
        rect=self.js('(()=>{let r=Module.canvas.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()')
        self.call('Input.dispatchMouseEvent',dict(type='mouseMoved',**rect))
        self.call('Input.dispatchMouseEvent',dict(type='mousePressed',button='right',clickCount=1,**rect))
        self.call('Input.dispatchMouseEvent',dict(type='mouseMoved',x=rect['x']+35,y=rect['y'],button='right',buttons=2))
        time.sleep(.15)
        self.call('Input.dispatchMouseEvent',dict(type='mouseReleased',button='right',clickCount=1,x=rect['x']+35,y=rect['y']))
        assert self.js('Module.jimaoState.yaw')>yaw_before+.02
        self.js('Module.dragMode=false')
        self.key('KeyQ',True)
        self.wait(lambda s:s['ads']>.95)
        self.screenshot('aiming')
        self.key('KeyQ',False)
        self.key('KeyC',True)
        time.sleep(.25)
        self.key('KeyC',False)
        self.key('Space')
        self.key('KeyP')
        self.wait(lambda s: s['phase'] == 2)
        self.key('Enter')
        self.wait(lambda s: s['phase'] == 1)
        if self.js('typeof Module._jimao_fixture === "function"'):
            self.js('Module._jimao_fixture(4,0)')
            rect = self.js('(()=>{let r=Module.canvas.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()')
            self.call('Input.dispatchMouseEvent', dict(type='mousePressed', button='left', clickCount=1, **rect))
            time.sleep(.35)
            self.call('Input.dispatchMouseEvent', dict(type='mouseReleased', button='left', clickCount=1, **rect))
            self.wait(lambda s: s['ammo'] < 30)
            self.key('KeyR')
            self.wait(lambda s: s['reload'] > 0)
            self.wait(lambda s: s['reload'] == 0 and s['ammo'] == 30)
            for relay in range(3):
                self.js(f'Module._jimao_fixture(0,0);Module._jimao_fixture(1,{relay})')
                self.key('KeyE', True)
                self.wait(lambda s: s['relays'] == relay + 1)
                self.key('KeyE', False)
            self.js('Module._jimao_fixture(0,0);Module._jimao_fixture(2,0)')
            self.wait(lambda s: s['phase'] == 4)
            self.screenshot('complete')
            self.key('Enter')
            self.wait(lambda s: s['phase'] == 1 and s['relays'] == 0)
            self.js('Module._jimao_fixture(5,0)')
            time.sleep(.35)
            self.screenshot('combat')
            self.js('Module._jimao_fixture(3,0)')
            self.wait(lambda s: s['phase'] == 3)
            self.screenshot('death')
            self.key('Enter')
            self.wait(lambda s: s['phase'] == 1 and s['health'] == 100)
        errors = self.js('Module.webGpuUncapturedErrors')
        assert not errors, errors
        report = dict(success=True, backend='WebGPU', state=self.js('Module.jimaoState'), uncapturedErrors=errors)
        (self.output / 'browser-report.json').write_text(json.dumps(report, indent=2))
        print(json.dumps(report))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=9338)
    parser.add_argument('--output', type=Path, default=Path('build/jimao-evidence'))
    args = parser.parse_args()
    Browser(args.port, args.output).run()
