"""Source-constant schema and checked-in publication contracts."""
import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import material_catalog as catalog


class CatalogContract(unittest.TestCase):
    def setUp(self):
        self.document = catalog.yaml.load(
            (catalog.ROOT / 'assets/material_catalog.yaml').read_text(encoding='utf-8'),
            Loader=catalog.UniqueLoader)

    def rejects(self, document, diagnostic):
        with self.assertRaisesRegex(ValueError, diagnostic):
            catalog.generate(document)

    def test_exact_publication(self):
        self.assertEqual(len(self.document['textureSets']), 29)
        self.assertEqual(len(self.document['materials']), 48)
        self.assertEqual(catalog.generate(self.document),
                         (catalog.ROOT / 'native/material_catalog.generated.inl').read_text(encoding='utf-8'))

    def test_duplicate_yaml_key(self):
        with self.assertRaisesRegex(ValueError, 'JIMAO-CATALOG-DUPLICATE'):
            catalog.yaml.load('color: 1\ncolor: 2\n', Loader=catalog.UniqueLoader)

    def test_version_and_kind_order(self):
        self.document['contractVersion'] = True
        self.rejects(self.document, 'VERSION')
        self.document['contractVersion'] = 1
        self.document['generatorKinds'].reverse()
        self.rejects(self.document, 'GENERATOR-ORDER')

    def test_unknown_fields_and_bindings(self):
        material = next(iter(self.document['materials'].values()))
        material['set'] = 'missing'
        self.rejects(self.document, 'MATERIAL-SET')
        material['unexpected'] = 1
        self.rejects(self.document, 'MATERIAL-FIELDS')

    def test_nonfinite_and_boolean_numbers(self):
        texture = next(iter(self.document['textureSets'].values()))
        for value in [float('nan'), float('inf'), True]:
            document = copy.deepcopy(self.document)
            next(iter(document['textureSets'].values()))['size'] = value
            self.rejects(document, 'NUMBER')
        texture['tile'] = [1, 0]
        self.rejects(self.document, 'POSITIVE')

    def test_texture_semantics(self):
        texture = next(iter(self.document['textureSets'].values()))
        texture['tile'] = [1, 1, 1]
        self.rejects(self.document, 'VECTOR-SHAPE')
        texture['tile'] = 1
        texture['hero'] = 1
        self.rejects(self.document, 'BOOLEAN-hero')

    def test_color_and_tint_contract(self):
        material = next(iter(self.document['materials'].values()))
        material['color'] = 0x1000000
        self.rejects(self.document, 'COLOR')
        material['color'] = 0
        material['tint'] = 4
        self.rejects(self.document, 'TINT')


if __name__ == '__main__':
    unittest.main()
