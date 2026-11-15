"""Run GUI pixels and custody through public owning and legacy command recording."""
import argparse
import json
from pathlib import Path
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', type=Path, required=True)
    parser.add_argument('--browser', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    directory = args.directory.resolve()
    for name in ('gui_webgpu_browser.html',
                 'arp_gui_webgpu_smoke.js',
                 'arp_gui_webgpu_smoke.wasm'):
        if not (directory / name).is_file():
            parser.error('GUI-WEBGPU-BROWSER-FIXTURE-MISSING: ' + str(directory / name))
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
    from browser_contract_runner import BrowserContractRunner
    for mode in ('legacy', 'owned'):
        report = BrowserContractRunner(args.browser, directory,
            'gui_webgpu_browser.html' + ('?owned=1' if mode == 'owned' else ''),
            args.output / mode, 60, cross_origin_isolated=True).run()
        print(json.dumps(report, indent=2, ensure_ascii=False))
        if report.get('success') is not True or report.get('errors'):
            return 1
    return 0



if __name__ == '__main__':
    sys.exit(main())
