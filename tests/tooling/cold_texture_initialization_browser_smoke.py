"""Run the actual ColdTextureInitialization/1 browser executable and receipts."""
import argparse
import json
from pathlib import Path
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', type=Path, required=True)
    parser.add_argument('--browser', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--disable-timestamp-query', action='store_true')
    args = parser.parse_args()
    directory = args.directory.resolve()
    for name in ('cold_texture_initialization_browser.html',
                 'arp_cold_texture_initialization_browser_smoke.js',
                 'arp_cold_texture_initialization_browser_smoke.wasm'):
        if not (directory / name).is_file():
            parser.error('COLD-TEXTURE-BROWSER-FIXTURE-MISSING: ' + str(directory / name))
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
    from browser_contract_runner import BrowserContractRunner
    page = 'cold_texture_initialization_browser.html'
    if args.disable_timestamp_query:
        page += '?disable-timestamp-query=1'
    report = BrowserContractRunner(args.browser, directory,
        page, args.output, 60,
        cross_origin_isolated=True).run()
    print(json.dumps(report, indent=2, ensure_ascii=False))
    query_messages = [message for message in report.get('messages', [])
                      if message.startswith('QueryCreationResult/1 browser: ')]
    query_valid = False
    if len(query_messages) == 1:
        refused = query_messages[0] == 'QueryCreationResult/1 browser: explicit timestamp refusal'
        native = (query_messages[0].startswith('QueryCreationResult/1 browser: native owner, exact budget ')
                  and query_messages[0].endswith(', short/zero CPU before native passed'))
        query_valid = refused or (native and not args.disable_timestamp_query)
    messages = report.get('messages', [])
    observation_valid = messages.count(
        'QueryObservationResult/1 browser: missing-payload validator refusal hot0') == 1
    pool_valid = messages.count(
        'PoolReuseResult/1 browser: native ownership and copied-ID refusal hot0') == 1
    return 0 if (report.get('success') is True and not report.get('errors')
                 and query_valid and observation_valid and pool_valid
                 and messages.count('Ordinary buffer native words: [1,2,3,4]') == 1
                 and messages.count('OrdinaryBufferWriteResult/1 browser: native words, foreign, range, alignment, usage, seal hot0') == 1
                 and messages.count('OrdinaryBufferWriteResult/1 browser: physical loss refuses cached device hot0') == 1
                 and messages.count(
                     "PoolReuseStateAdmission/1 browser: pending Undefined and nonuniform refusal hot0") == 1) else 1


if __name__ == '__main__':
    sys.exit(main())
