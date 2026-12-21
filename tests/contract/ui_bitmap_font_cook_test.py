"""Deterministic cooked upload identity and explicit unsupported-input rejection."""
import copy
from pathlib import Path
import sys

from PIL import Image
import yaml

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'skills/arp-ui/scripts'))
from cook_ui_bitmap_font import BitmapFontCook
from rasterize_ui_bitmap_font import StaticBitmapFontRasterizer


def main():
    face = (ROOT / "examples/build_a_queen/assets/native/DroidSans.ttf").read_bytes()
    repertoire = StaticBitmapFontRasterizer.repertoire
    assert repertoire(face, None) == tuple(range(32, 127))
    assert repertoire(face, "A\u00da A") == (65, 218, 32)
    for characters, code in (("", "GLYPH-BUDGET"), ("A\n", "CODEPOINT U+000A"),
                             ("A\u4e2d", "SOURCE-MISSING U+4E2D"),
                             ("".join(map(chr, range(32, 128))), "GLYPH-BUDGET")):
        try:
            repertoire(face, characters)
        except ValueError as rejection:
            assert str(rejection) == "UI-BITMAP-FONT-" + code
        else:
            raise AssertionError(characters)

    folder = ROOT / 'tests/fixtures/scene_2d'
    authoring = yaml.safe_load((folder / 'glyph.font.authoring.yaml').read_text())
    atlas = yaml.safe_load((folder / 'glyph.yaml').read_text())
    image = Image.open(folder / 'glyph.png')
    cooked = BitmapFontCook.publish(authoring, atlas, image)
    assert cooked == yaml.safe_load((folder / 'glyph.font.yaml').read_text())
    assert StaticBitmapFontRasterizer.binding(cooked) == (
        authoring['fontToken'], 8, atlas['resourceId'], authoring['resourceId'])
    for change in (dict(type=authoring['type']), dict(contractVersion=True), dict(sizePx=True),
                   dict(atlasPage=1), dict(srgb=0), dict(fontToken=''), dict(resourceId='invalid'),
                   dict(resourceId=atlas['resourceId']), dict(glyphPolicy='fallback')):
        try:
            StaticBitmapFontRasterizer.binding(dict(cooked, **change))
        except ValueError as error:
            assert str(error).startswith('UI-BITMAP-FONT-')
        else:
            raise AssertionError(change)
    assert yaml.safe_dump(cooked) == yaml.safe_dump(BitmapFontCook.publish(authoring, atlas, image))
    for mutate in (
            lambda x: x.update(cookProfile='SdfCook/1'),
            lambda x: x.update(srgb=True),
            lambda x: x['glyphs'][0].update(slice='missing'),
            lambda x: x['glyphs'][0].update(codepoint=0xd800),
            lambda x: x['glyphs'].append(copy.deepcopy(x['glyphs'][0])),
            lambda x: x['glyphs'][0].update(advanceX=0)):
        bad = copy.deepcopy(authoring)
        mutate(bad)
        try:
            BitmapFontCook.publish(bad, atlas, image)
        except ValueError:
            pass
        else:
            raise AssertionError('unsupported authoring accepted')
    print('UiBitmapFontCook/1 deterministic artifact and unsupported-input tests passed')


if __name__ == '__main__':
    main()
