"""Check sustained fog example display after its logical source scope is destroyed."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--executable', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--backend', choices=('null', 'vulkan'), default='null')
parser.add_argument('--renderdoc', type=Path)
args = parser.parse_args()
executable = args.executable.resolve(strict=True)
root = args.output.resolve()
root.mkdir(parents=True, exist_ok=True)
report_path = root / 'fog.yaml'
report_path.unlink(missing_ok=True)
command = [str(executable), '--backend', args.backend, '--hidden', '--frames', '32',
           '--quality', 'low', '--pixels', '16', '--slices', '16', '--fixed-time', '1',
           '--report', str(report_path)]
if args.renderdoc:
    assert args.backend == 'vulkan'
    command += ['--capture', str(root / 'fog'), '--capture-frame', '31']
    command = [str(args.renderdoc.resolve(strict=True)), 'capture', '-w',
               '--opt-api-validation', *command]
startup = None
if os.name == 'nt':
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
result = dict(type='arp.light-presentation-smoke/v1', executable=str(executable),
              binary_sha256=hashlib.sha256(executable.read_bytes()).hexdigest(),
              command=command, status='running')
try:
    with (root / 'client.log').open('w', encoding='utf-8') as log:
        completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                   startupinfo=startup, timeout=180)
    assert completed.returncode == 0, completed.returncode
    values = dict(line.split(': ', 1) for line in report_path.read_text(encoding='utf-8').splitlines())
    assert int(values['frames']) == 32
    submitted = int(values['submittedFrames'])
    retries = int(values['presentationRetryUpdates'])
    assert submitted == 32
    assert int(values['presentationDisplayFrames']) == 1 + submitted + retries
    if args.backend == 'null':
        assert retries == 0
    assert int(values['committedPresentationRevision']) == 1
    assert float(values['committedSimulationTime']) == 0
    assert values['validatorOnly'] == ('true' if args.backend == 'null' else 'false')
    assert hashlib.sha256(executable.read_bytes()).hexdigest() == result['binary_sha256']
    if args.renderdoc:
        assert (root / 'fog_capture.rdc').is_file()
    result.update(status='passed', values=values)
except Exception as error:
    result.update(status='failed', error=repr(error))
    raise
finally:
    (root / 'run.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result, indent=2))
