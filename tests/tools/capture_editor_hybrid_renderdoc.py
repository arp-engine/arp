"""Capture the real Hybrid editor before/after body publication and replay it.

The editor's isolated fixture asserts receiver identity and backend counters.
RenderDoc independently verifies the submitted Vulkan GUI and exports its pixels.
Run with Python: --build <MinGW build> --output <new evidence directory>.
"""
import json
import os
from pathlib import Path
import subprocess
import sys


def replay(output):
    report = dict(success=False, productionReady=False, phases=[])
    try:
        import renderdoc as rd
        sys.path.insert(0, os.environ['ARP_HYBRID_REPLAY_SCRIPT_DIR'])
        from analyze_ui_text_renderdoc import (
            descriptor_resource, flatten, rgba8_pixels, texture_bytes, write_bmp,
        )
        images = []
        for phase in ('before', 'after'):
            captures = list(output.glob(phase + '*.rdc'))
            assert len(captures) == 1, captures
            capture = rd.OpenCaptureFile()
            controller = None
            try:
                assert capture.OpenFile(str(captures[0]), '', None).code == rd.ResultCode.Succeeded
                status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
                assert status.code == rd.ResultCode.Succeeded and controller
                assert controller.GetAPIProperties().pipelineType == rd.GraphicsAPI.Vulkan
                draws = [a for a in flatten(controller.GetRootActions())
                         if a.flags & rd.ActionFlags.Drawcall]
                assert draws, 'HYBRID-CAPTURE-NO-DRAWS'
                controller.SetFrameEvent(draws[-1].eventId, True)
                pipe = controller.GetPipelineState()
                shader = pipe.GetShaderReflection(rd.ShaderStage.Fragment)
                assert shader and any(r.name == 'GuiAtlasTexture' for r in shader.readOnlyResources)
                target = descriptor_resource(pipe.GetOutputTargets()[0])
                texture = next(t for t in controller.GetTextures() if t.resourceId == target)
                data = texture_bytes(controller, target)
                assert len(data) == texture.width * texture.height * 4
                pixels = rgba8_pixels(data, texture.format.Name())
                assert len(set(pixels)) > 16, 'HYBRID-CAPTURE-CONSTANT-FRAME'
                image = output / (phase + '.bmp')
                write_bmp(str(image), texture.width, texture.height, pixels)
                images.append(data)
                messages = [dict(severity=str(m.severity), text=str(m.description))
                            for m in controller.GetDebugMessages()]
                assert not [m for m in messages if m['severity'] == 'MessageSeverity.High']
                report['phases'].append(dict(phase=phase, capture=str(captures[0]),
                    image=str(image), draws=len(draws), extent=[texture.width, texture.height],
                    api='Vulkan', replayMessages=messages))
            finally:
                if controller:
                    controller.Shutdown()
                capture.Shutdown()
        assert len(images[0]) == len(images[1])
        changed = sum(a != b for a, b in zip(*images))
        assert changed > 0, 'HYBRID-CAPTURE-NO-VISIBLE-CHANGE'
        report['changedBytes'] = changed
        report['success'] = True
    except Exception:
        import traceback
        report['error'] = traceback.format_exc()
    (output / 'renderdoc-report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    os._exit(0 if report['success'] else 1)


def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    build, output = args.build.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    for phase in ('before', 'after'):
        env = dict(os.environ, ARP_RENDERDOC_CAPTURE_PATH=str(output / phase))
        with (output / (phase + '.log')).open('w', encoding='utf-8') as log:
            result = subprocess.run(['C:/Program Files/RenderDoc/renderdoccmd.exe', 'capture', '-w',
                str(build / 'arp_editor.exe'), '--smoke', '--inspector-safety-smoke',
                'script_hybrid_' + phase], cwd=build, env=env, stdout=log,
                stderr=subprocess.STDOUT, timeout=600)
        contents = (output / (phase + '.log')).read_text(encoding='utf-8', errors='replace')
        assert result.returncode == 0 and 'HYBRID_CAPTURE_PASS' in contents, contents
    env = dict(os.environ, ARP_HYBRID_REPLAY_OUTPUT=str(output),
               ARP_HYBRID_REPLAY_SCRIPT_DIR=str(Path(__file__).resolve().parent))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    with (output / 'replay.log').open('w', encoding='utf-8') as log:
        subprocess.run(['C:/Program Files/RenderDoc/qrenderdoc.exe', '--python',
            str(Path(__file__).resolve())], env=env, stdout=log, stderr=subprocess.STDOUT,
            startupinfo=startup, check=True, timeout=120)
    print('PASS Hybrid native editor capture/replay: ' + str(output))


if os.environ.get('ARP_HYBRID_REPLAY_OUTPUT'):
    replay(Path(os.environ['ARP_HYBRID_REPLAY_OUTPUT']))
elif __name__ == '__main__':
    main()
