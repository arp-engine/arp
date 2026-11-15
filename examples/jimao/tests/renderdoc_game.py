"""Launch RenderDoc and drive the actual product using CDP, without runtime fixtures."""
import argparse, json, os, subprocess, time
from pathlib import Path
from browser_game import Browser
p=argparse.ArgumentParser();p.add_argument('--output',type=Path,required=True);p.add_argument('--url',default='http://127.0.0.1:8098/arp_jimao.html');a=p.parse_args()
out=a.output.resolve();out.mkdir(parents=True,exist_ok=False);root=Path(__file__).resolve().parents[3]
(out/'config.json').write_text(json.dumps(dict(root=str(root),browser='C:/Program Files/Google/Chrome/Application/chrome.exe',url=a.url)))
env=dict(os.environ,ARP_JIMAO_EVIDENCE=str(out))
with (out/'capture.log').open('w') as log:
 proc=subprocess.Popen(['C:/Program Files/RenderDoc/qrenderdoc.exe','--python',str(root/'examples/jimao/tests/renderdoc_capture.py')],env=env,stdout=log,stderr=subprocess.STDOUT)
 try:
  deadline=time.monotonic()+120;b=None
  while time.monotonic()<deadline:
   try:b=Browser(9340,out);break
   except Exception:time.sleep(.2)
  if not b:raise RuntimeError('JIMAO-CDP-TIMEOUT')
  b.wait(lambda s:s['frames']>3,90);b.key('Enter');b.wait(lambda s:s['phase']==1)
  b.key('KeyW',True);time.sleep(.25);b.key('KeyW',False)
  b.key('ArrowLeft',True);time.sleep(.10);b.key('ArrowLeft',False)
  b.screenshot('browser');(out/'ready').write_text('ready')
  proc.wait(timeout=100)
 finally:
  if proc.poll() is None:proc.terminate()
report=json.loads((out/'capture-report.json').read_text());assert report['success'],report
with (out/'replay.log').open('w') as log:
 run=subprocess.run(['C:/Program Files/RenderDoc/qrenderdoc.exe','--python',str(root/'examples/jimao/tests/renderdoc_replay.py')],env=env,stdout=log,stderr=subprocess.STDOUT,timeout=180)
report=json.loads((out/'replay-report.json').read_text());assert report['success'],report
print(json.dumps(report,indent=2))
