"""Capture the source-adapted application and inspect real Dawn GPU payloads."""
import json,os,subprocess,time,argparse
from pathlib import Path
from source_browser import SourceBrowser
p=argparse.ArgumentParser();p.add_argument('--output',type=Path,required=True);p.add_argument('--native-fixture',action='store_true');p.add_argument('--capture-frames',type=int,choices=range(1,5),default=4);a=p.parse_args();out=a.output.resolve();out.mkdir(parents=True,exist_ok=False)
root=Path(__file__).resolve().parents[3]
target='arp_jimao_native_render_fixture' if a.native_fixture else 'arp_jimao_source'
(out/'config.json').write_text(json.dumps(dict(root=str(root),browser='C:/Program Files/Google/Chrome/Application/chrome.exe',url=f'http://127.0.0.1:8098/{target}.html?autostart=1&noaudio=1',nativeFixture=a.native_fixture,captureFrames=a.capture_frames)))
env=dict(os.environ,ARP_JIMAO_EVIDENCE=str(out))
with (out/'capture.log').open('w') as log:
 proc=subprocess.Popen(['C:/Program Files/RenderDoc/qrenderdoc.exe','--python',str(root/'examples/jimao/tests/renderdoc_capture.py')],env=env,stdout=log,stderr=subprocess.STDOUT)
 try:
  deadline=time.monotonic()+80;b=None
  while time.monotonic()<deadline:
   try:b=SourceBrowser(9340,target);break
   except Exception:time.sleep(.3)
  if not b:raise RuntimeError('JIMAO-SOURCE-CDP-TIMEOUT')
  state=b.wait(140);(out/'browser-state.json').write_text(json.dumps(state,indent=2))
  if a.native_fixture:
   manifest=b.js('({fixture:Module.jimaoNativeFixture,requests:performance.getEntriesByType("resource").map(r=>r.name),originalJs:!!window.ArpSource||!!window.JimaoSource,errors:window.__errors,gpuErrors:Module.webGpuUncapturedErrors})')
   assert manifest['fixture']['originalJs'] is False and not manifest['originalJs'],manifest
   assert not manifest.get('errors') and not manifest.get('gpuErrors'),manifest
   assert not any(any(f in url.lower() for f in ['original.cpu.js','arp-adapter.js','three.js','three.module']) for url in manifest['requests']),manifest
  else:
   b.click('[data-act=deploy]')
   deadline=time.monotonic()+60
   while b.js('Module.jimaoState.phase')!=2:
    if time.monotonic()>deadline:raise TimeoutError(b.state())
    time.sleep(.3)
   manifest=b.js('({scene:Module.jimaoScene,implementation:Module.jimaoImplementation,state:Module.jimaoState,requests:performance.getEntriesByType("resource").map(x=>x.name),originalJs:!!window.ArpSource||!!window.JimaoSource,errors:window.__errors,gpuErrors:Module.webGpuUncapturedErrors})')
   assert manifest['implementation']=='ARP C++/Wasm' and not manifest['originalJs'],manifest
   assert not manifest.get('errors') and not manifest.get('gpuErrors'),manifest
  (out/'material-manifest.json').write_text(json.dumps(manifest,indent=2))
  b.screenshot(out/'browser.png');(out/'ready').write_text('ready');proc.wait(timeout=130)
 finally:
  if proc.poll() is None:
   if b:
    try:b.call('Browser.close')
    except Exception:pass
   proc.terminate()
report=json.loads((out/'capture-report.json').read_text());assert report['success'],report
print(json.dumps(report,indent=2))
