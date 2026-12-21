"""Publish UiBitmapFontCook/1 from the font and sprite atlas descriptors and PNG."""
import argparse
import copy
import hashlib
import math
from pathlib import Path
import uuid

from PIL import Image
import yaml


class BitmapFontCook:
    @staticmethod
    def validate_binding(document, kind):
        profile = dict(type=kind, contractVersion=1, cookProfile='UiBitmapFontCook/1',
                       glyphPolicy='explicit-static-codepoints', format='Rgba8Unorm',
                       alpha='straight', filter='nearest', srgb=False)
        if not isinstance(document, dict) or any(
                type(document.get(key)) is not type(value) or document[key] != value
                for key, value in profile.items()):
            raise ValueError('UI-BITMAP-FONT-COOK-PROFILE')
        for field in ('resourceId', 'atlasResourceId'):
            value = document.get(field)
            try:
                identity = uuid.UUID(value) if isinstance(value, str) else None
            except ValueError:
                identity = None
            if not identity or not identity.int or str(identity) != value:
                raise ValueError('UI-BITMAP-FONT-RESOURCE-ID')
        if document['resourceId'] == document['atlasResourceId']:
            raise ValueError('UI-BITMAP-FONT-RESOURCE-ID')
        if (not isinstance(document.get('fontToken'), str) or not document['fontToken'].strip()
                or type(document.get('sizePx')) is not int or document['sizePx'] <= 0
                or type(document.get('atlasPage')) is not int or document['atlasPage'] < 0):
            raise ValueError('UI-BITMAP-FONT-METRICS')

    @staticmethod
    def publish(authoring, atlas, image):
        BitmapFontCook.validate_binding(authoring, 'arp.ui-bitmap-font-authoring')
        if (atlas['type'] != 'arp.sprite-atlas' or atlas['contractVersion'] != 1
                or atlas['resourceId'] != authoring['atlasResourceId']
                or atlas['alpha'] != 'straight' or atlas['filter'] != 'nearest' or atlas['srgb'] is not False
                or image.mode != 'RGBA' or image.size != (atlas['width'], atlas['height'])):
            raise ValueError('UI-BITMAP-FONT-COOK-PROFILE')
        slices = {s['name']: s for s in atlas['slices']}
        seen = set()
        if not authoring['glyphs']:
            raise ValueError('UI-BITMAP-FONT-GLYPH-BUDGET')
        for glyph in authoring['glyphs']:
            cp = glyph['codepoint']
            if type(cp) is not int or cp < 0 or cp > 0x10ffff or 0xd800 <= cp <= 0xdfff or cp in seen:
                raise ValueError('UI-BITMAP-FONT-CODEPOINT')
            seen.add(cp)
            if glyph['slice'] not in slices:
                raise ValueError('UI-BITMAP-FONT-SLICE-MISSING')
            s = slices[glyph['slice']]
            if (min(s['x'], s['y']) < 0 or min(s['width'], s['height']) <= 0
                    or s['x'] + s['width'] > image.width or s['y'] + s['height'] > image.height):
                raise ValueError('UI-BITMAP-FONT-SLICE-RANGE')
            if (any(type(glyph[k]) not in (int, float) or not math.isfinite(glyph[k])
                    for k in ('advanceX', 'bearingX', 'bearingY')) or glyph['advanceX'] <= 0):
                raise ValueError('UI-BITMAP-FONT-METRICS')
        output = copy.deepcopy(authoring)
        output['type'] = 'arp.ui-bitmap-font'
        output['rgba8Sha256'] = hashlib.sha256(image.tobytes()).hexdigest()
        return output


def main():
    parser = argparse.ArgumentParser()
    for key in ('authoring', 'atlas', 'image', 'output'):
        parser.add_argument('--' + key, required=True, type=Path)
    args = parser.parse_args()
    output = BitmapFontCook.publish(yaml.safe_load(args.authoring.read_text(encoding='utf-8')),
        yaml.safe_load(args.atlas.read_text(encoding='utf-8')), Image.open(args.image))
    args.output.write_text(yaml.safe_dump(output, sort_keys=False), encoding='utf-8')


if __name__ == '__main__':
    main()
