"""Audit the independent procedural renderer fixture's build/runtime boundary."""
import argparse
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[3]
FORBIDDEN = re.compile(r'\b(?:ArpSource|JimaoSource|THREE)\b|original\.cpu\.js|arp-adapter\.js|three\.module', re.I)


def audit(build):
    native = ROOT / 'examples/jimao/native'
    files = list(native.glob('*.cpp')) + list(native.glob('*.h'))
    files += [ROOT / 'examples/jimao/source_renderer.cpp', ROOT / 'examples/jimao/source_renderer.h',
              ROOT / 'examples/jimao/tests/native_render_main.cpp',
              ROOT / 'examples/jimao/tests/native_render_shell.html']
    for file in files:
        assert not FORBIDDEN.search(file.read_text(encoding='utf-8')), file
    cmake = (ROOT / 'cmake/ArpJimao.cmake').read_text(encoding='utf-8')
    block = cmake.split('add_executable(arp_jimao_native_render_fixture ', 1)[1].split('add_executable(arp_jimao_source ', 1)[0]
    assert 'legacy_scene_data' not in block and 'web/source' not in block
    assert 'PRIVATE arp_platform arp_jimao_native_scene' in block
    for extension in ['html', 'js', 'wasm', 'data']:
        artifact = build / ('arp_jimao_native_render_fixture.' + extension)
        assert artifact.is_file() and artifact.stat().st_size > 0, artifact
        if extension in ['html', 'js']:
            assert not FORBIDDEN.search(artifact.read_text(encoding='utf-8')), artifact
    return dict(type='JimaoNativeDependencyAudit', contractVersion=1, success=True,
                target='arp_jimao_native_render_fixture', productionGameComplete=False,
                sourceFiles=[str(p.relative_to(ROOT)) for p in files],
                referenceProviderLinked=False, sourceGameJsIncluded=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build/web-webgpu-debug')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    result = audit(args.build_dir.resolve())
    if args.output:
        args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2))
