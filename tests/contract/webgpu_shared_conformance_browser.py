"""Production WebGPU workloads with separately attributed test output observation."""
import argparse
from pathlib import Path
import sys
import hashlib

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
from browser_contract_runner import BrowserContractRunner


def main():
    parser = argparse.ArgumentParser()
    for key in ('directory', 'browser', 'output'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--storage', action='store_true')
    parser.add_argument('--sampled', action='store_true')
    args = parser.parse_args()
    if args.sampled:
        return sampled(args)
    if args.storage:
        return storage(args)
    result = BrowserContractRunner(args.browser, Path(args.directory),
        'webgpu_shared_conformance_runner.html', args.output, 60).run()
    messages = result.get('messages', [])
    observation = result.get('canvasObservation') or {}
    fixture_source = (Path(__file__).resolve().parents[1]
        / 'fixtures/rhi_conformance_clear.yaml').read_bytes()
    authored = yaml.safe_load(fixture_source)['frames']
    frames = observation.get('frames', [])
    expected_frames = [dict(width=frame['extent']['width'], height=frame['extent']['height'],
        rgba=frame['rgba8'], verifiedPixels=frame['extent']['width'] * frame['extent']['height'],
        actualOutputBytes=frame['extent']['width'] * frame['extent']['height'] * 4)
        for frame in authored]
    if (result.get('success') is not True or result.get('nativeErrors') != []
            or result.get('diagnostic') != ''
            or any(result.get(key) is not False for key in
                ('productionReady', 'readinessPromoted', 'nativeSyncPromoted'))
            or 'WebGpuSharedConformance/2 productionNegatives explicitProfile hostFence oneShot acceptedDeadlineRetained callbacksDrained completionFailed' not in messages
            or 'WebGpuSharedConformance/2 retiredNativeRenderEnd record0 finish0 allocation0' not in messages
            or 'WebGpuSharedConformance/2 crossDeviceResource rejectedBeforeSubmit stateRestored' not in messages
            or 'WebGpuSharedConformance/2 missingPresent overwrittenPresent retainedAcceptedFrame nativePresent0' not in messages
            or 'WebGpuSharedConformance/2 ClearResize frames3 externalPixels9728 explicitPrototypeBatch3 deviceRetirement noSealedReceipt' not in messages
            or observation.get('contractVersion') != 1
            or observation.get('source') != 'ExternalTestCanvasCopy/1'
            or observation.get('sealedNativeReceipt') is not False
            or observation.get('workloadSha256') != 'sha256:' + hashlib.sha256(fixture_source).hexdigest()
            or observation.get('testMismatchRejected') != 1
            or observation.get('testStoreOpRejected') != 1
            or observation.get('testAdmissionRejected') != 1 or frames != expected_frames):
        raise RuntimeError('WEBGPU-SHARED-CONFORMANCE: ' + repr(result))
    print('Clear/Resize: explicit PrototypeCommandBatch/3; three native outputs compared by external test copy/map; no sealed receipt')
    loss = BrowserContractRunner(args.browser, Path(args.directory),
        'webgpu_shared_conformance_runner.html?nativeLoss=1',
        str(Path(args.output) / 'native-loss'), 60).run()
    if (loss.get('success') is not True or loss.get('nativeErrors') != []
            or loss.get('diagnostic') != ''
            or any(loss.get(key) is not False for key in
                ('productionReady', 'readinessPromoted', 'nativeSyncPromoted'))
            or 'WebGpuSharedConformance/2 actualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed'
                not in loss.get('messages', []) or loss.get('canvasObservation') is not None):
        raise RuntimeError('WEBGPU-SHARED-CONFORMANCE-LOSS: ' + repr(loss))
    print('Native loss: accepted production/profile work retained until callbacks drain; completion stays failed')


def sampled(args):
    fixture_root = Path(__file__).resolve().parents[1] / 'fixtures'
    for version, loss in ((1, False), (2, False), (1, True)):
        label = 'native-loss' if loss else ('sampled' if version == 1 else 'pingpong')
        result = BrowserContractRunner(args.browser, Path(args.directory),
            'webgpu_shared_conformance_runner.html?conformanceSampledOnly=1'
            + '&conformanceSampledVersion=' + str(version)
            + ('&nativeLoss=1' if loss else ''),
            str(Path(args.output) / label), 90).run()
        messages = result.get('messages', [])
        kind = 'Sampled' if version == 1 else 'PingPong'
        marker = ('WebGpuSharedConformance/2 sampledActualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed'
            if loss else 'WebGpuSharedConformance/2 ' + kind
            + ' frames3 externalPixels9728 explicitPrototypeBatch3 deviceRetirement noSealedReceipt')
        if (result.get('success') is not True or result.get('nativeErrors') != []
                or result.get('diagnostic') != '' or marker not in messages
                or any(result.get(key) is not False for key in
                    ('productionReady', 'readinessPromoted', 'nativeSyncPromoted'))):
            raise RuntimeError('WEBGPU-SHARED-SAMPLED: ' + repr(result))
        if loss:
            if (result.get('canvasObservation') is not None
                    or 'sampledAcceptedDeadline: accepted1 callbackDrain completionFailed retainedNativeCommand'
                        not in messages):
                raise RuntimeError('WEBGPU-SHARED-SAMPLED-LOSS: ' + repr(result))
            print('Sampled: genuine native loss, callback drain and failed completion; no output claim')
            continue
        source = (fixture_root / ('rhi_conformance_sampled.yaml' if version == 1
            else 'rhi_conformance_pingpong.yaml')).read_bytes()
        workload = yaml.safe_load(source)
        if workload['type'] != 'ConformanceSampledWorkload' or workload['contractVersion'] != version:
            raise ValueError('WEBGPU-SHARED-SAMPLED-WORKLOAD-CONTRACT')
        authored = workload['frames']
        expected = []
        for frame in authored:
            if version == 1:
                rgba = frame['expected']
            else:
                # Version 2 authors each ping-pong draw; only the final Output
                # draw is the canvas oracle. Do not infer or recompute its color.
                draws = frame['draws']
                if not draws or draws[-1]['target'] != 'Output':
                    raise ValueError('WEBGPU-SHARED-SAMPLED-OUTPUT-CONTRACT')
                rgba = draws[-1]['expected']
            width, height = frame['extent']['width'], frame['extent']['height']
            expected.append(dict(width=width, height=height, rgba=rgba,
                verifiedPixels=width * height, actualOutputBytes=width * height * 4))
        observation = result.get('canvasObservation') or {}
        trace = result.get('shaderTrace') or {}
        expected_draws = 3 if version == 1 else 12
        if (observation.get('source') != 'ExternalTestCanvasCopy/1'
                or observation.get('contractVersion') != 1
                or observation.get('sealedNativeReceipt') is not False
                or observation.get('workloadSha256') != 'sha256:' + hashlib.sha256(source).hexdigest()
                or observation.get('testOracleRejected') != 1
                or observation.get('frames') != expected
                or len(trace.get('modules', [])) != version
                or len(trace.get('pipelines', [])) != version
                or len(trace.get('draws', [])) != expected_draws
                or len(trace.get('submissions', [])) != 3
                or len([m for m in messages if m.startswith('shared' + kind + 'Frame')]) != 3):
            raise RuntimeError('WEBGPU-SHARED-SAMPLED-OUTPUT: ' + repr(result))
        if version == 1:
            prefix = 'sampledProductionNegatives: '
            scenarios = [set(message[len(prefix):].split()) for message in messages
                         if message.startswith(prefix)]
            required = {'emptyIndexedDraw', 'forgedAttachment', 'nestedPass', 'profileVersion',
                        'missingIndex', 'indexOverrun', 'attachmentFormat', 'vertexOverrun',
                        'firstVertex', 'missingVertex', 'vertexFootprint', 'legalFreshResources',
                        'repeatedPipelineAndDraw'}
            if ('sampledProductionFactoryNegatives: missingShader ownedAllocationDiagnostic'
                    not in messages or len(scenarios) != 1 or not required <= scenarios[0]
                    or 'sampledAcceptedDeadline: accepted1 callbackDrain completionFailed retainedNativeCommand'
                    not in messages):
                raise RuntimeError('WEBGPU-SHARED-SAMPLED-GATES: ' + repr(result))
        print(kind + ': explicit PrototypeCommandBatch/3; external native canvas pixels, shader/draw trace; no sealed receipt')


def storage(args):
    source = (Path(__file__).resolve().parents[1]
        / 'fixtures/rhi_conformance_storage_mrt.yaml').read_bytes()
    authored = yaml.safe_load(source)['frames']
    expected_frames = []
    for frame in authored:
        width, height = frame['extent']['width'], frame['extent']['height']
        pixels = width * height
        expected_frames.append(dict(width=width, height=height,
            rgba=frame['expectedColor0'], verifiedPixels=pixels, actualOutputBytes=pixels * 4,
            color1=dict(rgba=frame['expectedColor1'], verifiedPixels=pixels, actualOutputBytes=pixels * 4),
            storage=dict(rgba=frame['expectedStorage'], verifiedPixels=pixels, actualOutputBytes=pixels * 8)))
    for loss in (False, True):
        result = BrowserContractRunner(args.browser, Path(args.directory),
            'webgpu_shared_conformance_runner.html?conformanceStorageOnly=1' + ('&nativeLoss=1' if loss else ''),
            str(Path(args.output) / ('native-loss' if loss else 'storage')), 90).run()
        messages = result.get('messages', [])
        marker = ('WebGpuSharedConformance/2 storageActualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed'
            if loss else 'WebGpuSharedConformance/2 StorageMrt frames3 dispatch3 draw3 outputs9 externalBytes155648 explicitPrototypeBatch3 deviceRetirement noSealedReceipt')
        if (result.get('success') is not True or result.get('nativeErrors') != []
                or result.get('diagnostic') != '' or marker not in messages
                or any(result.get(key) is not False for key in
                    ('productionReady', 'readinessPromoted', 'nativeSyncPromoted'))
                or 'storageAcceptedDeadline: accepted1 callbackDrain completionFailed retainedNativeInputs'
                    not in messages):
            raise RuntimeError('WEBGPU-SHARED-STORAGE: ' + repr(result))
        if loss:
            if result.get('canvasObservation') is not None:
                raise RuntimeError('WEBGPU-SHARED-STORAGE-LOSS: ' + repr(result))
            print('Storage/MRT: genuine native loss, callback drain and failed completion; no output claim')
            continue
        observation = result.get('canvasObservation') or {}
        trace = result.get('shaderTrace') or {}
        draws = trace.get('draws', [])
        if (observation.get('source') != 'ExternalTestCanvasCopy/1'
                or observation.get('contractVersion') != 1
                or observation.get('sealedNativeReceipt') is not False
                or observation.get('workloadSha256') != 'sha256:' + hashlib.sha256(source).hexdigest()
                or observation.get('testOracleRejected') != 3
                or observation.get('testAdmissionRejected') != 1
                or observation.get('frames') != expected_frames
                or len(trace.get('modules', [])) != 2 or len(trace.get('pipelines', [])) != 2
                or len(draws) != 6 or len(trace.get('submissions', [])) != 3
                or [d.get('args') for d in draws if d.get('kind') == 'dispatch']
                    != [[f['extent']['width'], f['extent']['height'], 1] for f in authored]
                or len([d for d in draws if d.get('kind') == 'draw']) != 3
                or 'storageProductionGates: shaderPayload descriptorIdentity viewUsage activeFinish repeatedEnd explicitProfile'
                    not in messages
                or 'storageAdditionalGates: unexpectedPush wrongBefore orderedRepeatedDispatch'
                    not in messages
                or len([m for m in messages if m.startswith('sharedStorageFrame')]) != 3):
            raise RuntimeError('WEBGPU-SHARED-STORAGE-OUTPUT: ' + repr(result))
        print('Storage/MRT: explicit PrototypeCommandBatch/3; native compute-to-sampled identity, nine external outputs; no sealed receipt')

    # Change native work, not the expected pixels. Neither mutation is an RHI
    # validation error; the real copy/map oracle must detect incomplete output.
    first = authored[0]['extent']
    for mutation in ('short-dispatch', 'short-draw'):
        result = BrowserContractRunner(args.browser, Path(args.directory),
            'webgpu_shared_conformance_runner.html?conformanceStorageOnly=1'
            + '&storageMutation=' + mutation,
            str(Path(args.output) / mutation), 90).run()
        trace = result.get('shaderTrace') or {}
        draws = trace.get('draws', [])
        dispatch = [d.get('args') for d in draws if d.get('kind') == 'dispatch']
        graphics = [d.get('args') for d in draws if d.get('kind') == 'draw']
        observation = result.get('canvasObservation') or {}
        expected_dispatch = [first['width'] - int(mutation == 'short-dispatch'), first['height'], 1]
        expected_draw = 2 if mutation == 'short-draw' else 3
        if (result.get('success') is not False or result.get('nativeErrors') != []
                or dispatch != [expected_dispatch]
                or len(graphics) != 1 or graphics[0][0] != expected_draw
                or len(trace.get('submissions', [])) != 1
                or observation.get('frames') != []
                or not observation.get('failure', '').startswith('Error: CANVAS-OBSERVER-PIXELS-')):
            raise RuntimeError('WEBGPU-SHARED-STORAGE-MUTATION: ' + repr(result))
        print('Storage/MRT: actual ' + mutation + ' rejected by unchanged native pixel oracle')


if __name__ == '__main__':
    main()
