"""Exercise the Wasm ABI bridge with real GUI pixels before and after heap growth."""
import argparse
import json
from pathlib import Path
import shutil
import sys

from gui_overlay_webgpu_smoke import HTML


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--generated', type=Path, required=True)
    parser.add_argument('--module', type=Path, required=True)
    parser.add_argument('--browser', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.generated / 'gui_overlay.wgsl', output / 'gui_overlay.wgsl')
    for suffix in ('.js', '.wasm'):
        shutil.copyfile(args.module.with_suffix(suffix), output / ('dynamic_offsets' + suffix))
    html = HTML.replace("(async () => {", "var Module={locateFile:p=>p.endsWith('.wasm')?'dynamic_offsets.wasm':p,onRuntimeInitialized:async () => {")
    html = html.replace("size:64, usage:GPUBufferUsage.UNIFORM", "size:1024, usage:GPUBufferUsage.UNIFORM")
    html = html.replace('hasDynamicOffset:false', 'hasDynamicOffset:true')
    html = html.replace('device.queue.writeBuffer(constants, 0, values);', '''
    const dynamicOffset = pixels.length * 256;
    device.queue.writeBuffer(constants, dynamicOffset, values);
    if (pixels.length === 1) {
      const oldSize = Module.HEAPU8.length;
      const block = Module._malloc(oldSize + 65536);
      if (!block || Module.HEAPU8.length <= oldSize) throw Error('HEAP-GROWTH-NOT-EXERCISED');
      Module._free(block);
    }''')
    html = html.replace('pass.setPipeline(pipeline);pass.setBindGroup(0,uniform);pass.setBindGroup(1,sampled);', '''
    const bundleMode = pixels.length === 2;
    const drawPass = bundleMode ? device.createRenderBundleEncoder({colorFormats:['rgba8unorm'],sampleCount:1}) : pass;
    drawPass.setPipeline(pipeline);
    Module.fixturePass=drawPass;Module.fixtureGroup=uniform;
    if (!Module._fixtureBind(dynamicOffset,bundleMode ? 1 : 0)) throw Error('DYNAMIC-OFFSETS-BRIDGE-FAILED');
    drawPass.setBindGroup(1,sampled);''')
    html = html.replace('pass.draw(6,1,0,0);pass.end();', '''
    drawPass.draw(6,1,0,0);
    if (bundleMode) pass.executeBundles([drawPass.finish()]);
    pass.end();''')
    html = html.replace("scope:'GUI shader fixture only'", "scope:'Real Wasm dynamic offsets, render/bundle and heap growth'")
    html = html.replace("})().catch(e => result(false,String(e.stack || e)));", "}};")
    html = html.replace('</script>', '</script><script src="dynamic_offsets.js"></script>')
    (output / 'index.html').write_text(html, encoding='utf-8')
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
    from browser_contract_runner import BrowserContractRunner
    report = BrowserContractRunner(args.browser, output, 'index.html', output / 'browser', 90).run()
    print(json.dumps(report, indent=2))
    return 0 if report.get('success') is True else 1


if __name__ == '__main__':
    sys.exit(main())
