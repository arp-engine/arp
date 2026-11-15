"""Run inside qrenderdoc. Capture actual Chrome Dawn work, preserving browser sandbox."""
import json, os, time, traceback
from pathlib import Path
import renderdoc as rd
out=Path(os.environ['ARP_JIMAO_EVIDENCE']);config=json.loads((out/'config.json').read_text())
target=None;pid=0;report={}
try:
 options=rd.GetDefaultCaptureOptions();options.hookIntoChildren=False
 command=('--in-process-gpu --enable-dawn-features=enable_renderdoc_process_injection '
  '--no-first-run --no-default-browser-check --disable-background-networking '
  '--disable-renderer-backgrounding --disable-background-timer-throttling '
  '--disable-backgrounding-occluded-windows --window-size=1320,820 '
  '--remote-debugging-port=9340 --remote-allow-origins=http://localhost:9340 '
  '--user-data-dir="{}" --app="{}"').format(out/'profile',config['url'])
 launch=rd.ExecuteAndInject(config['browser'],config['root'],command,[],str(out/'jimao'),options,False)
 if launch.result.code!=rd.ResultCode.Succeeded:raise RuntimeError(str(launch.result))
 target=rd.CreateTargetControl('',launch.ident,'Jimao Dawn WebGPU validation',True)
 if not target:raise RuntimeError('JIMAO-CAPTURE-TARGET')
 pid=target.GetPID();captures=[];started=time.monotonic();armed=False
 while target.Connected() and time.monotonic()-started<180:
  msg=target.ReceiveMessage(None)
  if armed and msg.type==rd.TargetControlMessageType.NewCapture:
   captures.append(str(msg.newCapture.path));(out/'captures.json').write_text(json.dumps(captures))
  if not armed and (out/'ready').exists():target.TriggerCapture(config.get('captureFrames',4));armed=True
  if len(captures)>=config.get('captureFrames',4):break
  time.sleep(.01)
 report=dict(success=bool(captures),captures=captures,armed=armed,pid=pid)
except:report=dict(success=False,error=traceback.format_exc())
finally:
 if target:target.Shutdown()
 if pid:os.system('taskkill /PID {} /T /F >NUL 2>&1'.format(pid))
 (out/'capture-report.json').write_text(json.dumps(report,indent=2));os._exit(0 if report.get('success') else 1)
