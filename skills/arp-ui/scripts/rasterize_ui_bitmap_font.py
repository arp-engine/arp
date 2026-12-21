"""Cook an ARP UI font for a declared repertoire (printable ASCII by default)."""
import argparse
import hashlib
from io import BytesIO
import json
from pathlib import Path
import subprocess

from fontTools.ttLib import TTFont, TTLibError
from PIL import Image, ImageDraw, ImageFont
import yaml

from cook_ui_bitmap_font import BitmapFontCook


class StaticBitmapFontRasterizer:
    # Match the installed menu and arp_bitmap_font_check Resource budgets.
    max_glyphs = 95
    max_atlas_bytes = 16 * 1024 * 1024

    @staticmethod
    def binding(document):
        # Only reuse resource identities and metrics. Regenerate every glyph and hash.
        BitmapFontCook.validate_binding(document, 'arp.ui-bitmap-font')
        if document['atlasPage'] != 0:
            raise ValueError('UI-BITMAP-FONT-BINDING-PAGE')
        return document['fontToken'], document['sizePx'], document['atlasResourceId'], document['resourceId']

    @classmethod
    def repertoire(cls, source_bytes, characters):
        points = tuple(range(32, 127)) if characters is None else tuple(dict.fromkeys(map(ord, characters)))
        if not 0 < len(points) <= cls.max_glyphs:
            raise ValueError('UI-BITMAP-FONT-GLYPH-BUDGET')
        # Pillow will rasterize .notdef for unmapped characters. Never publish
        # that image under a requested code point as if the font contained it.
        try:
            with TTFont(BytesIO(source_bytes)) as face:
                mapping = face.getBestCmap()
                if not mapping:
                    raise ValueError('UI-BITMAP-FONT-SOURCE-CMAP')
                for point in points:
                    if not chr(point).isprintable():
                        raise ValueError(f'UI-BITMAP-FONT-CODEPOINT U+{point:04X}')
                    if point not in mapping or not face.getGlyphID(mapping[point]):
                        raise ValueError(f'UI-BITMAP-FONT-SOURCE-MISSING U+{point:04X}')
        except TTLibError as exc:
            raise ValueError('UI-BITMAP-FONT-SOURCE-INVALID') from exc
        return points

    def publish(self, source, output, token, size, atlas_id, font_id, characters=None):
        source, output = Path(source), Path(output)
        source_bytes = source.read_bytes()
        codepoints = self.repertoire(source_bytes, characters)
        cell, columns = size * 2, 16
        rows = (len(codepoints) + columns - 1) // columns
        if size <= 0 or cell * cell * columns * rows * 4 > self.max_atlas_bytes:
            raise ValueError('UI-BITMAP-FONT-ATLAS-BUDGET')
        font = ImageFont.truetype(BytesIO(source_bytes), size, encoding='unic')
        image = Image.new('RGBA', (cell * columns, cell * rows))
        draw = ImageDraw.Draw(image)
        slices, glyphs = [], []
        for index, cp in enumerate(codepoints):
            char = chr(cp)
            left, top, right, bottom = font.getbbox(char, anchor='la')
            width, height = max(1, right - left), max(1, bottom - top)
            if width > cell or height > cell:
                raise ValueError('UI-BITMAP-FONT-RASTER-CELL-CAPACITY')
            x, y = index % columns * cell, index // columns * cell
            draw.text((x - left, y - top), char, font=font, fill='white', anchor='la')
            name = f'glyph_{cp}'
            slices.append(dict(name=name, x=x, y=y, width=width, height=height,
                               pivotX=0, pivotY=0, pixelsPerUnit=size))
            glyphs.append(dict(codepoint=cp, slice=name, advanceX=font.getlength(char),
                               bearingX=left, bearingY=top))
        atlas = dict(type='arp.sprite-atlas', contractVersion=1, resourceId=atlas_id,
                     width=image.width, height=image.height, filter='nearest', alpha='straight',
                     srgb=False, slices=slices)
        authoring = dict(type='arp.ui-bitmap-font-authoring', contractVersion=1,
                         resourceId=font_id, atlasResourceId=atlas_id,
                         cookProfile='UiBitmapFontCook/1', glyphPolicy='explicit-static-codepoints',
                         fontToken=token, atlasPage=0, sizePx=size, format='Rgba8Unorm',
                         alpha='straight', filter='nearest', srgb=False, glyphs=glyphs,
                         sourceFontSha256=hashlib.sha256(source_bytes).hexdigest())
        cooked = BitmapFontCook.publish(authoring, atlas, image)
        output.mkdir(parents=True, exist_ok=True)
        image.save(output/'font.png')
        for name, document in [('font.atlas.yaml', atlas), ('font.authoring.yaml', authoring),
                               ('font.yaml', cooked)]:
            (output/name).write_text(yaml.safe_dump(document, sort_keys=False), encoding='utf8')
        return dict(type='arp.ui-font-receipt/1', glyphs=len(codepoints), width=image.width,
                    height=image.height, rgba8Sha256=cooked['rgba8Sha256'],
                    sourceFontSha256=authoring['sourceFontSha256'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('source', 'output'):
        parser.add_argument('--'+name, required=True)
    for name in ('token', 'atlas-id', 'font-id'):
        parser.add_argument('--'+name)
    parser.add_argument('--size', type=int)
    parser.add_argument('--binding', type=Path, help='Reuse token, size and both IDs from a cooked font.yaml')
    repertoire = parser.add_mutually_exclusive_group()
    repertoire.add_argument('--characters', help='Exact text repertoire, including spaces and dynamic digits')
    repertoire.add_argument('--menu-exe', '--text-exe', type=Path, action='append',
                            help='Run a trusted project with --font-characters; repeat to combine repertoires')
    args = parser.parse_args()
    try:
        fields = (args.token, args.size, args.atlas_id, args.font_id)
        if args.binding:
            if any(v is not None for v in fields):
                parser.error('UI-BITMAP-FONT-BINDING: do not override --binding fields')
            fields = StaticBitmapFontRasterizer.binding(yaml.safe_load(args.binding.read_text(encoding='utf-8')))
        elif None in fields:
            parser.error('UI-BITMAP-FONT-BINDING: supply --binding or --token --size --atlas-id --font-id')
        if args.menu_exe:
            texts = []
            for exe in args.menu_exe:
                result = subprocess.run([exe.resolve(), '--font-characters'],
                                        stdout=subprocess.PIPE, timeout=30)
                if result.returncode or not result.stdout:
                    parser.error(f'UI-BITMAP-FONT-MENU-CHARACTERS: {exe}')
                texts.append(result.stdout.decode('utf-8'))
            args.characters = ''.join(texts)
        result = StaticBitmapFontRasterizer().publish(args.source, args.output, *fields, args.characters)
    except (OSError, ValueError, yaml.YAMLError, subprocess.TimeoutExpired) as exc:
        parser.error(str(exc))
    print(json.dumps(result))
