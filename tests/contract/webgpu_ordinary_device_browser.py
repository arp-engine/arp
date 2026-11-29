"""Execute retained ordinary WebGPU contracts after bindless removal."""
import argparse
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
from browser_contract_runner import BrowserContractRunner

def main():
    parser = argparse.ArgumentParser()
    for key in ('directory', 'browser', 'output'):
        parser.add_argument('--' + key, required=True)
    route = parser.add_mutually_exclusive_group()
    route.add_argument('--part', type=int, choices=range(7))
    route.add_argument('--pipeline-only', action='store_true')
    args = parser.parse_args()
    page = 'webgpu_ordinary_device_runner.html'
    if args.part is not None:
        page += '?ordinaryContractPart=' + str(args.part)
    elif args.pipeline_only:
        page += '?ordinaryPipelineOnly=1'
    result = BrowserContractRunner(args.browser, Path(args.directory),
        page, args.output, 180, capture_progress=True).run()
    if (result.get('success') is not True or result.get('diagnostic') != ''
            or result.get('nativeErrors') != []
            or 'WEBGPU_ORDINARY_DEVICE_CONTRACTS_OK' not in result.get('messages', [])):
        raise RuntimeError('WEBGPU-ORDINARY-DEVICE-CONTRACTS: ' + repr(result))
    if args.pipeline_only:
        messages = result.get('messages', [])
        if ('BINDLESS_RHI_ORDINARY_PIPELINE_OWNERSHIP_OK 7' not in messages
                or 'WEBGPU_SCALAR_ENTRY_NEGATIVES_OK array-capacity element duplicate buffer texture sampler lowering-ticket unchanged-publication' not in messages
                or 'WEBGPU_WORKER_BUNDLES_ORDERED_READBACK_OK arrival=1,0 execute=0,1 rgba=0,255,0,255' not in messages
                or 'WEBGPU_BUNDLE_DESCRIPTOR_SNAPSHOT_OK rgba=0,255,0,255 budget=6' not in messages
                or 'WEBGPU_BUNDLE_PUSH_CONSTANTS_OK red=255,0,0,255 green=0,255,0,255' not in messages):
            raise RuntimeError('WEBGPU-ORDINARY-PIPELINE-COVERAGE: ' + repr(result))
    print('Ordinary WebGPU contracts passed; BindlessCross absent')

if __name__ == '__main__':
    main()
