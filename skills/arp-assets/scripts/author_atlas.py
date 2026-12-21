"""Build one nearest-filtered sprite atlas and publish only the Resource-admitted pair."""
import argparse
import io
import json
import math
from pathlib import Path
import subprocess
import tempfile
import uuid


def unique_keys(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("ARP-FRAMES-DUPLICATE-KEY")
    return result


class AtlasAuthor:
    # Same encoded source and decoded RGBA limits as arp_atlas_import.
    budget = 16 * 1024 * 1024

    def __init__(self, path):
        self.root = path.resolve().parent
        data = json.loads(self.read(path).decode("utf-8"), object_pairs_hook=unique_keys)
        if (not isinstance(data, dict)
                or set(data) != {"type", "contractVersion", "resourceId", "srgb", "columns", "frames"}
                or data["type"] != "arp.sprite-frames" or type(data["contractVersion"]) is not int
                or data["contractVersion"] != 1 or type(data["srgb"]) is not bool
                or not isinstance(data["frames"], list) or type(data["columns"]) is not int
                or not 1 <= data["columns"] <= len(data["frames"])):
            raise ValueError("ARP-FRAMES-CONTRACT")
        self.resource_id = data["resourceId"]
        try:
            identity = uuid.UUID(str(self.resource_id))
        except ValueError:
            raise ValueError("ARP-FRAMES-ID") from None
        if not identity.int or str(identity) != self.resource_id:
            raise ValueError("ARP-FRAMES-ID")
        self.srgb = data["srgb"]
        self.columns = data["columns"]
        self.frames = []
        names = set()
        for index, frame in enumerate(data["frames"]):
            if not isinstance(frame, dict) or set(frame) != {"name", "file", "pivot", "pixelsPerUnit"}:
                raise ValueError(f"ARP-FRAMES-FIELDS {index}")
            name, pivot, ppu = frame["name"], frame["pivot"], frame["pixelsPerUnit"]
            if (not isinstance(name, str) or not name.strip() or name in names
                    or any(c in name for c in "/\\\0\r\n")):
                raise ValueError(f"ARP-FRAMES-NAME {index}")
            names.add(name)
            if (not isinstance(pivot, list) or len(pivot) != 2
                    or not all(type(v) in (float, int) and 0 <= v <= 1 for v in pivot)
                    or type(ppu) not in (float, int) or ppu <= 0 or not math.isfinite(ppu)):
                raise ValueError(f"ARP-FRAMES-GEOMETRY {name}")
            file = frame["file"]
            if not isinstance(file, str) or not file or Path(file).anchor:
                raise ValueError(f"ARP-FRAMES-FILE {name}")
            source = (self.root / file).resolve()
            if not source.is_relative_to(self.root) or not source.is_file():
                raise ValueError(f"ARP-FRAMES-FILE {name}")
            self.frames.append((source, dict(name=name, pivotX=pivot[0], pivotY=pivot[1], pixelsPerUnit=ppu)))

    @classmethod
    def read(cls, path):
        with path.open("rb") as stream:
            payload = stream.read(cls.budget + 1)
        if len(payload) > cls.budget:
            raise ValueError(f"ARP-FRAMES-BUDGET {path.name}")
        return payload

    def compose(self):
        from PIL import Image

        width = height = x = y = 0
        images, slices = [], []
        for index, (path, binding) in enumerate(self.frames):
            if index % self.columns == 0:
                x, y = 0, height
            payload = self.read(path)
            # Pillow also presents RGBA16 as RGBA. Check IHDR bit depth and color type first.
            if payload[:16] != b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" or payload[24:26] != b"\x08\x06":
                raise ValueError(f"ARP-FRAMES-RGBA8 {path.name}")
            try:
                with Image.open(io.BytesIO(payload), formats=["PNG"]) as image:
                    w, h = image.size
                    width, height = max(width, x + w), max(height, y + h)
                    if width * height * 4 > self.budget:
                        raise ValueError(f"ARP-FRAMES-BUDGET {path.name}")
                    if image.mode != "RGBA" or image.is_animated:
                        raise ValueError(f"ARP-FRAMES-RGBA8 {path.name}")
                    image.verify()
                with Image.open(io.BytesIO(payload), formats=["PNG"]) as image:
                    image.load()
                    if ({"icc_profile", "gamma", "chromaticity", "exif"} & image.info.keys()
                            or ("srgb" in image.info and not self.srgb)):
                        raise ValueError(f"ARP-FRAMES-METADATA {path.name}")
                    images.append(image.copy())
            except (Image.DecompressionBombError, OSError, SyntaxError) as error:
                raise ValueError(f"ARP-FRAMES-PNG {path.name}") from error
            slices.append(dict(binding, x=x, y=y, width=w, height=h))
            x += w
        atlas = Image.new("RGBA", (width, height))
        for image, entry in zip(images, slices):
            atlas.paste(image, (entry["x"], entry["y"]))
        return atlas, dict(type="arp.sprite-atlas", contractVersion=1, resourceId=self.resource_id,
                           width=width, height=height, filter="nearest", alpha="straight", srgb=self.srgb,
                           slices=slices)

    def publish(self, output):
        import yaml

        tool = Path(__file__).resolve().parents[1] / "tools/arp_atlas_import.exe"
        if not tool.is_file():
            raise ValueError("ARP-FRAMES-IMPORTER")
        atlas, document = self.compose()
        with tempfile.TemporaryDirectory() as tmp:
            png, meta = Path(tmp) / "atlas.png", Path(tmp) / "atlas.yaml"
            atlas.save(png)
            meta.write_text(yaml.safe_dump(document, allow_unicode=True, sort_keys=False), encoding="utf-8")
            result = subprocess.run([tool, meta, png, output], capture_output=True, timeout=45)
            if result.returncode:
                raise ValueError("ARP-FRAMES-IMPORT " + result.stderr.decode(errors="replace").strip())
            return json.loads(result.stdout)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(AtlasAuthor(args.manifest).publish(args.output)))
    except ImportError as error:
        raise SystemExit("ARP-FRAMES-DEPENDENCIES: install Pillow and PyYAML") from error
    except (OSError, ValueError, OverflowError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"ARP-FRAMES-FAILED {error}") from error
