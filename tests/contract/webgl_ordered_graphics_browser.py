"""Actual RenderSystem -> FrameGraph -> original WebGL1 queue/canvas smoke."""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
from browser_contract_runner import BrowserContractRunner


def main():
    parser = argparse.ArgumentParser()
    for name in ('directory', 'output', 'browser'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--recording-threads', action='store_true')
    parser.add_argument('--portable-scene', action='store_true')
    args = parser.parse_args()
    cases = [('normal', ''), ('loss', '&orderedLoss=1'), ('partial-issue', '&orderedFault=1')]
    if args.recording_threads:
        cases.append(('parallel', '&render-recording=parallel'))
    if args.portable_scene:
        cases.append(('display-transfer', '&displayTransfer=1'))
        if args.recording_threads:
            cases.append(('display-transfer-parallel', '&displayTransfer=1&render-recording=parallel'))
    for suffix, query in cases:
        result = BrowserContractRunner(args.browser, args.directory,
            'pipeline.html?orderedOnly=1' + query, Path(args.output) / suffix, 60,
            cross_origin_isolated=args.recording_threads).run()
        if (result.get('type') != 'RenderSystemOrderedGraphicsSmoke'
            or result.get('contractVersion') != 1
            or result.get('frames') != (1 if suffix.startswith('display-transfer') else 8)
            or any(result.get(k) is not True for k in
                   ('success', 'subscriptionsRetired', 'webGpuUnavailable'))
            or result.get('gpuCompletionClaimed') is not False
            or result.get('productionReady') is not False):
            raise RuntimeError('ORDERED-GRAPHICS-ENGINE: ' + repr(result))
        expected_worker_frames = {'parallel': 8, 'display-transfer-parallel': 1}.get(suffix, 0)
        if result.get('workerFrames') != expected_worker_frames:
            raise RuntimeError('ORDERED-GRAPHICS-RECORDING-MODE: ' + repr(result))
    print('Eight actual engine graph frames, ordered pool/staging reuse, resize and pause/resume passed')
    if args.portable_scene:
        print('Pretransformed surface and display transfer pixel checks passed')


if __name__ == '__main__':
    main()
