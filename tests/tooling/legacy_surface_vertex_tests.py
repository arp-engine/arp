"""Legacy surface input ABI: exact member identity, compiled targets, GPU pixels."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
import compile_shaders as compiler

MODULES = ('skinned_layer_surface', 'terrain_layer_surface',
           'instanced_layer_surface', 'vertex_colored_surface')


class LoweringTests(unittest.TestCase):
    def test_exact_identity_and_no_varying_remap(self):
        attributes = [dict(name='input.position', location=0, format='Float3'),
                      dict(name='input.normal', location=1, format='Float3')]
        text = '''struct Inputs { @location(1) position_3 : vec3<f32>,
            @location(0) normal_4 : vec3<f32>, };
            struct Outputs { @location(8) normal_9 : vec3<f32>, };
            @vertex fn vertexMain(input : Inputs) -> Outputs {}'''
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / 'test.wgsl'
            target.write_text(text)
            compiler.lower_wgsl_legacy_surface_vertex_inputs(target, 'vertexMain', attributes)
            fixed = target.read_text()
            compiler.validate_wgsl_vertex_input_interface(fixed, 'vertexMain', attributes)
            self.assertIn('@location(8) normal_9', fixed)
            for mutation in (text.replace('normal_4', 'unknown_4'),
                             text.replace('normal_4', 'position_4'),
                             text.replace('@location(1)', '@location(0)'),
                             text.replace('@location(0) normal_4 : vec3<f32>,', ''),
                             text.replace('normal_4 : vec3', 'normal_4 : vec4'),
                             text.replace('fn vertexMain', 'fn other')):
                target.write_text(mutation)
                with self.assertRaises(RuntimeError):
                    compiler.lower_wgsl_legacy_surface_vertex_inputs(target, 'vertexMain', attributes)
                self.assertEqual(target.read_text(), mutation)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--slangc')
    parser.add_argument('--generated', type=Path)
    parser.add_argument('--browser', type=Path)
    parser.add_argument('--negative-control', action='store_true',
                        help='Also prove the real GPU fixture rejects the original terrain location permutation')
    parser.add_argument('--output', type=Path, default=ROOT / 'build/legacy-surface-vertex')
    args = parser.parse_args()
    if not unittest.TextTestRunner().run(unittest.defaultTestLoader.loadTestsFromTestCase(LoweringTests)).wasSuccessful():
        return 1
    if args.slangc:
        args.output.mkdir(parents=True, exist_ok=True)
        generated = args.generated or args.output / 'shaders'
        for module in MODULES:
            subprocess.run([sys.executable, str(ROOT / 'scripts/compile_shaders.py'),
                            '--slangc', args.slangc, '--module', module,
                            '--out-dir', str(generated)], check=True)
    elif args.generated:
        generated = args.generated
    else:
        return 0
    import yaml
    for module in MODULES:
        reflection = yaml.safe_load((generated / (module + '.reflection.yaml')).read_text())
        attributes = reflection['vertexAttributes']
        compiler.validate_wgsl_vertex_input_interface(
            (generated / (module + '.wgsl')).read_text(), 'vertexMain', attributes)
        metal = (generated / (module + '.metal')).read_text()
        for attribute in attributes:
            if not re.search(r'\b' + re.escape(attribute['name']) + r'_\d+\s*\[\[attribute\('
                             + str(attribute['location']) + r'\)\]\]', metal):
                raise RuntimeError('MSL-SURFACE-VERTEX-INPUT: ' + module)
    if args.browser:
        import shutil
        from browser_contract_runner import BrowserContractRunner
        page = args.output / 'browser'
        page.mkdir(parents=True, exist_ok=True)
        for module in MODULES:
            for suffix in ('.wgsl', '.reflection.yaml'):
                shutil.copyfile(generated / (module + suffix), page / (module + suffix))
        shutil.copyfile(Path(__file__).with_name('legacy_surface_vertex_browser.html'), page / 'index.html')
        result = BrowserContractRunner(args.browser, page, 'index.html', args.output / 'evidence', 60).run()
        if not result.get('success'):
            raise RuntimeError(str(result))
        print(result)
        if args.negative_control:
            html = (page / 'index.html').read_text()
            anchor = "    const code = await (await fetch(name+'.wgsl')).text();"
            if html.count(anchor) != 1:
                raise RuntimeError('SURFACE-NEGATIVE-CONTROL-ANCHOR')
            html = html.replace(anchor, """    let code = await (await fetch(name+'.wgsl')).text();
    if (terrain) code = code.replace(/(struct vertexInput_\\d+\\s*\\{)([\\s\\S]*?)(\\};)/,
      (_,head,body,tail) => head + body.replace(/@location\\((\\d+)\\)/g,
        (_,location) => '@location('+[0,4,5,1,2,3][Number(location)]+')') + tail);""")
            (page / 'negative.html').write_text(html, encoding='utf-8')
            result = BrowserContractRunner(args.browser, page, 'negative.html',
                args.output / 'negative-evidence', 60).run()
            if (result.get('success') or 'terrain_layer_surface: wrong GPU pixel' not in result.get('error', '')):
                raise RuntimeError('SURFACE-NEGATIVE-CONTROL-NOT-DETECTED: ' + str(result))
            print('Original terrain location permutation rejected by real GPU pixel readback')
    return 0


if __name__ == '__main__':
    sys.exit(main())
