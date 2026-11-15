"""Validate the published GUI shader and all three modes on actual WebGPU.

This isolated shader fixture does not authorize generic RHI command recording.
"""
import argparse
import json
from pathlib import Path
import shutil
import sys


HTML = r'''<!doctype html><meta charset="utf-8"><script>
let reported = false;
function result(success, diagnostic, pixels = []) {
  if (reported) return;
  reported = true;
  fetch('/result', {method:'POST', headers:{'Content-Type':'application/json'},
    body:JSON.stringify({success, diagnostic, pixels, scope:'GUI shader fixture only'})});
}
window.addEventListener('error', e => result(false, String(e.error?.stack || e.message)));
window.addEventListener('unhandledrejection', e => result(false, String(e.reason?.stack || e.reason)));
(async () => {
  const adapter = await navigator.gpu?.requestAdapter();
  if (!adapter) throw Error('GUI-WEBGPU-SHADER-NO-ADAPTER');
  const device = await adapter.requestDevice();
  device.addEventListener('uncapturederror', e => result(false, e.error.message));
  device.pushErrorScope('validation');
  const response = await fetch('gui_overlay.wgsl');
  if (!response.ok) throw Error('GUI-WEBGPU-SHADER-INPUT');
  const module = device.createShaderModule({code:await response.text()});
  const info = await module.getCompilationInfo();
  const errors = info.messages.filter(m => m.type === 'error');
  if (errors.length) throw Error(errors.map(m => m.message).join('\n'));
  const constants = device.createBuffer({size:64, usage:GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST});
  const uniformLayout = device.createBindGroupLayout({entries:[
    {binding:0, visibility:GPUShaderStage.VERTEX, buffer:{type:'uniform', hasDynamicOffset:false, minBindingSize:64}}
  ]});
  const atlasLayout = device.createBindGroupLayout({entries:[
    {binding:0, visibility:GPUShaderStage.FRAGMENT, texture:{sampleType:'float', viewDimension:'2d', multisampled:false}},
    {binding:1, visibility:GPUShaderStage.FRAGMENT, sampler:{type:'filtering'}}
  ]});
  const pipeline = await device.createRenderPipelineAsync({
    layout:device.createPipelineLayout({bindGroupLayouts:[uniformLayout, atlasLayout]}),
    vertex:{module, entryPoint:'vertexMain', buffers:[]},
    fragment:{module, entryPoint:'fragmentMain', targets:[{format:'rgba8unorm', writeMask:GPUColorWrite.ALL}]},
    primitive:{topology:'triangle-list', frontFace:'ccw', cullMode:'none'},
    multisample:{count:1, mask:0xffffffff, alphaToCoverageEnabled:false}
  });
  const atlas = device.createTexture({size:[1,1,1], format:'rgba8unorm',
    usage:GPUTextureUsage.COPY_DST | GPUTextureUsage.TEXTURE_BINDING});
  device.queue.writeTexture({texture:atlas}, new Uint8Array([128,64,32,128]), {bytesPerRow:4, rowsPerImage:1}, [1,1,1]);
  const sampler = device.createSampler({magFilter:'linear', minFilter:'linear', mipmapFilter:'nearest',
    addressModeU:'clamp-to-edge', addressModeV:'clamp-to-edge', addressModeW:'clamp-to-edge',
    lodMinClamp:0, lodMaxClamp:0, maxAnisotropy:1});
  const uniform = device.createBindGroup({layout:uniformLayout, entries:[{binding:0, resource:{buffer:constants, offset:0, size:64}}]});
  const sampled = device.createBindGroup({layout:atlasLayout, entries:[{binding:0, resource:atlas.createView()}, {binding:1, resource:sampler}]});
  const target = device.createTexture({size:[1,1,1], format:'rgba8unorm', usage:GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC});
  const pixels = [];
  for (const [textured, sdf, expected] of [
    [0,0,[255,128,64,255]], [1,0,[128,32,8,128]], [1,1,[255,128,64,128]]
  ]) {
    const values = new Float32Array([1,1, 0,0, 1,1, 0,0, 1,1, textured,sdf, 1,0.5,0.25,1]);
    device.queue.writeBuffer(constants, 0, values);
    const output = device.createBuffer({size:256, usage:GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
    const encoder = device.createCommandEncoder();
    const pass = encoder.beginRenderPass({colorAttachments:[{view:target.createView(),
      loadOp:'clear', storeOp:'store', clearValue:{r:0,g:0,b:0,a:0}}]});
    pass.setPipeline(pipeline);pass.setBindGroup(0,uniform);pass.setBindGroup(1,sampled);
    pass.setViewport(0,0,1,1,0,1);pass.setScissorRect(0,0,1,1);
    pass.draw(6,1,0,0);pass.end();
    encoder.copyTextureToBuffer({texture:target}, {buffer:output, bytesPerRow:256, rowsPerImage:1}, [1,1,1]);
    device.queue.submit([encoder.finish()]);
    await output.mapAsync(GPUMapMode.READ,0,256);
    const actual = Array.from(new Uint8Array(output.getMappedRange()).slice(0,4));
    output.unmap();output.destroy();
    pixels.push({textured,sdf,actual,expected});
    if (actual.some((v,i) => Math.abs(v-expected[i]) > 1)) throw Error('GUI-WEBGPU-SHADER-PIXEL: '+JSON.stringify(pixels));
  }
  await device.queue.onSubmittedWorkDone();
  const validation = await device.popErrorScope();
  if (validation) throw Error(validation.message);
  constants.destroy();atlas.destroy();target.destroy();device.destroy();
  result(true,'solid, texture and SDF shader modes passed actual GPU readback',pixels);
})().catch(e => result(false,String(e.stack || e)));
</script>'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--generated', type=Path, required=True)
    parser.add_argument('--browser', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.generated / 'gui_overlay.wgsl', output / 'gui_overlay.wgsl')
    (output / 'index.html').write_text(HTML, encoding='utf-8')
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
    from browser_contract_runner import BrowserContractRunner
    report = BrowserContractRunner(args.browser, output, 'index.html', output / 'browser', 60).run()
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return 0 if report.get('success') is True and not report.get('errors') else 1


if __name__ == '__main__':
    sys.exit(main())
