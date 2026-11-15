"""Run a C++/Wasm native fixture in a dedicated headless Chrome."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import time
import urllib.error
import urllib.request

import websocket


def run(args, verify=None):
    profiles = {
        'physics': ('engine-physics', 'jimaoPhysicsResult', 'JIMAO_ENGINE_PHYSICS_PASS', 'JimaoEnginePhysicsBrowserSmoke'),
        'geometry': ('native-geometry', 'jimaoGeometryResult', 'JIMAO_NATIVE_GEOMETRY_PASS', 'JimaoNativeGeometryBrowserSmoke'),
        'props': ('native-props', 'jimaoPropsResult', 'JIMAO_NATIVE_PROPS_PASS', 'JimaoNativePropsBrowserSmoke'),
        'materials': ('native-materials', 'jimaoMaterialsResult', 'JIMAO_NATIVE_MATERIALS_PASS', 'JimaoNativeMaterialsBrowserSmoke'),
        'environment': ('native-environment', 'jimaoEnvironmentResult', 'JIMAO_NATIVE_ENVIRONMENT_PASS', 'JimaoNativeEnvironmentBrowserSmoke'),
        'scene': ('native-scene', 'jimaoSceneResult', 'JIMAO_NATIVE_SCENE_PASS', 'JimaoNativeSceneBrowserSmoke'),
        'reflection': ('native-reflection', 'jimaoReflectionResult', 'JIMAO_NATIVE_REFLECTION_PASS', 'JimaoNativeReflectionBrowserSmoke'),
        'canvas': ('native-canvas', 'jimaoCanvasResult', 'JIMAO_NATIVE_CANVAS_PASS', 'JimaoNativeCanvasBrowserSmoke'),
        'ground': ('native-ground', 'jimaoGroundResult', 'JIMAO_NATIVE_GROUND_PASS', 'JimaoNativeGroundBrowserSmoke'),
    }
    fixture, result_name, pass_marker, report_type = profiles[args.fixture]
    endpoint = f'http://localhost:{args.port}'
    try:
        urllib.request.urlopen(endpoint + '/json', timeout=1).close()
    except (urllib.error.URLError, TimeoutError):
        pass
    else:
        raise RuntimeError('Refusing to reuse an existing browser debug port')
    profile = Path(args.output).resolve().parent / (fixture + '-browser')
    process = subprocess.Popen([
        args.chrome, '--headless=new', '--no-first-run', '--no-default-browser-check',
        f'--user-data-dir={profile}', f'--remote-debugging-port={args.port}',
        f'--remote-allow-origins={endpoint}', 'about:blank'],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
    socket = None
    errors, requests = [], []
    serial = 0
    try:
        deadline = time.monotonic() + 30
        while True:
            try:
                pages = json.load(urllib.request.urlopen(endpoint + '/json', timeout=2))
                page = next(p for p in pages if p.get('type') == 'page')
                break
            except (urllib.error.URLError, StopIteration, TimeoutError):
                if time.monotonic() >= deadline:
                    raise TimeoutError('Chrome startup')
                time.sleep(.1)
        socket = websocket.create_connection(page['webSocketDebuggerUrl'], origin=endpoint, timeout=20)

        def call(method, params=None):
            nonlocal serial
            serial += 1
            socket.send(json.dumps(dict(id=serial, method=method, params=params or {})))
            while True:
                message = json.loads(socket.recv())
                if message.get('method') == 'Runtime.exceptionThrown':
                    errors.append(message['params'])
                if message.get('method') == 'Network.requestWillBeSent':
                    requests.append(message['params']['request']['url'])
                if message.get('id') == serial:
                    if 'error' in message:
                        raise RuntimeError(message['error'])
                    return message.get('result', {})

        call('Runtime.enable')
        call('Network.enable')
        call('Page.enable')
        call('Page.navigate', dict(url=args.url))
        deadline = time.monotonic() + 90
        while True:
            response = call('Runtime.evaluate', dict(
                expression='({result:window.' + result_name + ' || window.jimaoNativeFailure,output:document.getElementById("output")?.textContent || document.querySelector("textarea")?.value})',
                returnByValue=True))
            state = response.get('result', {}).get('value', {})
            if state.get('result') or errors:
                break
            if time.monotonic() >= deadline:
                raise TimeoutError(state)
            time.sleep(.1)
        assert not errors, errors
        assert state['result']['success'], state
        assert pass_marker in state['output'], state
        forbidden = ('original.cpu.js', 'arp-adapter.js', 'three.js', 'three.module')
        assert not any(any(name in url.lower() for name in forbidden) for url in requests), requests
        report = dict(type=report_type, contractVersion=1,
                      success=True, url=args.url, result=state['result'], output=state['output'],
                      requests=requests, exceptions=errors)
        if verify:
            report['verification'] = verify(call)
        Path(args.output).resolve().parent.mkdir(parents=True, exist_ok=True)
        Path(args.output).write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps(report, ensure_ascii=False, indent=2))
    finally:
        if socket:
            try:
                serial += 1
                socket.send(json.dumps(dict(id=serial, method='Browser.close')))
            except Exception:
                pass
            socket.close()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=10)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--fixture', choices=['physics', 'geometry', 'props', 'materials', 'environment', 'scene', 'ground', 'canvas', 'reflection'], default='physics')
    parser.add_argument('--url')
    parser.add_argument('--chrome', default='C:/Program Files/Google/Chrome/Application/chrome.exe')
    parser.add_argument('--port', type=int, default=9343)
    parser.add_argument('--output')
    args = parser.parse_args()
    target = 'engine_physics' if args.fixture == 'physics' else 'native_' + args.fixture
    args.url = args.url or f'http://127.0.0.1:8098/arp_jimao_{target}_tests.html'
    args.output = args.output or f'build/jimao-evidence/{target.replace("_", "-")}-browser.json'
    run(args)
