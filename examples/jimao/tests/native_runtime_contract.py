"""The shipping native target must never reinstall the historical bridge."""
from pathlib import Path
import re
import subprocess
import yaml

ROOT = Path(__file__).resolve().parents[3]

def verify():
    # Empty authoring maps must survive the JS writer / YAML loader boundary.
    emitted = subprocess.check_output(['node', '-e',
        "process.stdout.write(require('./examples/jimao/tools/authoring_source.cjs').yaml({flags:{},options:{},items:[],text:''}))"],
        cwd=ROOT, text=True)
    assert yaml.safe_load(emitted) == dict(flags={}, options={}, items=[], text='')
    level = yaml.safe_load((ROOT / 'examples/jimao/assets/level-recipes.yaml').read_text(encoding='utf-8'))
    for node in level['nodes']:
        if 'prop' in node:
            assert isinstance(node['prop']['flags'], dict) and isinstance(node['prop']['options'], dict)
    cmake = (ROOT / 'cmake/ArpJimao.cmake').read_text(encoding='utf-8')
    shipping = cmake.split('add_executable(arp_jimao_source ', 1)[1]
    for forbidden in ('legacy_scene_data', 'web/source', 'original.cpu.js', 'arp-adapter.js', 'copy_directory'):
        assert forbidden not in shipping, forbidden
    shell = (ROOT / 'examples/jimao/web/native-shell.html').read_text(encoding='utf-8')
    assert 'JimaoSource' not in shell and 'ArpSource' not in shell
    for source in (ROOT / 'examples/jimao/native').glob('*'):
        if source.suffix not in ('.cpp', '.h', '.inc'):
            continue
        text = source.read_text(encoding='utf-8')
        assert not re.search(r'\b(eval|emscripten_run_script|emscripten_run_script_string|emscripten_run_script_int)\s*\(', text), source
        assert 'original.cpu.js' not in text and 'legacy_scene_data' not in text, source
    package = (ROOT / 'examples/jimao/tools/package_web.py').read_text(encoding='utf-8')
    assert "build / 'source'" not in package
    print('PASS native runtime / shipping dependency boundary')

if __name__ == '__main__':
    verify()
