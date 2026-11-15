"""Create a self-contained Windows WebGPU preview from the current source build."""
import argparse
import hashlib
from pathlib import Path
import shutil
import zipfile

ROOT = Path(__file__).resolve().parents[3]


def package(build, output):
    html = (build / 'arp_jimao_source.html').read_text(encoding='utf-8')
    javascript = (build / 'arp_jimao_source.js').read_text(encoding='utf-8')
    assert 'jimaoImplementation' in javascript and 'ARP C++/Wasm' in javascript, 'Native runtime build required'
    for forbidden in ('original.cpu.js', 'arp-adapter.js', 'ArpSource', 'JimaoSource'):
        assert forbidden not in html and forbidden not in javascript, f'Historical bridge in build: {forbidden}'
    output.mkdir(parents=True, exist_ok=False)
    web = output / 'web'
    web.mkdir(parents=True)
    for suffix in ('html', 'js', 'wasm', 'data'):
        source = build / ('arp_jimao_source.' + suffix)
        assert source.is_file(), source
        shutil.copy2(source, web / source.name)
    shutil.copy2(ROOT / 'examples/jimao/docs/native-runtime-contract.md', output / 'Native-Runtime-Contract.md')
    for source in (ROOT / 'examples/jimao/package').iterdir():
        if source.is_file():
            content = source.read_text(encoding='utf-8')
            (output / source.name).write_bytes(content.replace('\r\n', '\n').replace('\n', '\r\n').encode('utf-8'))
    files = sorted(p for p in output.rglob('*') if p.is_file())
    manifest = '\n'.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.relative_to(output).as_posix() for p in files)+'\n'
    (output / 'SHA256SUMS.txt').write_text(manifest, encoding='utf-8')
    archive = output.with_suffix('.zip')
    with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as zipped:
        for source in sorted(output.rglob('*')):
            if source.is_file():
                zipped.write(source, output.name+'/'+source.relative_to(output).as_posix())
    print(archive, archive.stat().st_size, hashlib.sha256(archive.read_bytes()).hexdigest(), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, default=ROOT / 'build/web-webgpu-debug')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    package(args.build.resolve(), args.output.resolve())
