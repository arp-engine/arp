"""Compile the actual public header; invalid construction must fail at its key."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', required=True)
    parser.add_argument('--include-root', required=True)
    args = parser.parse_args()
    prefix = '#include "renderer/mesh/resident_mesh_resource.h"\n'
    with tempfile.TemporaryDirectory(prefix='arp-resident-factory-') as directory:
        source = Path(directory) / 'access.cpp'
        command = [args.compiler, '-std=c++17', '-DARP_STATIC_LINK=1', '-fsyntax-only',
                   '-I' + args.include_root, str(source)]
        source.write_text(prefix + 'using R = arp::renderer::ResidentMeshResource;\n'
                          'static_assert(!std::is_default_constructible_v<R>);\n', encoding='utf-8')
        valid = subprocess.run(command, capture_output=True, text=True)
        assert valid.returncode == 0, valid.stderr
        for expression in ('arp::renderer::ResidentMeshResource bypass({});',
                           'arp::renderer::ResidentMeshResource::ConstructionKey bypass;'):
            source.write_text(prefix + 'int main(){' + expression + '}\n', encoding='utf-8')
            invalid = subprocess.run(command, capture_output=True, text=True)
            assert invalid.returncode != 0 and 'private' in invalid.stderr and 'ConstructionKey' in invalid.stderr, invalid.stderr
    print('Resident mesh factory access: valid header and two rejected public construction routes PASS')


if __name__ == '__main__':
    main()
