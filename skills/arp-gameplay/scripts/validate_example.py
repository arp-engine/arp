"""Validate the bundled script package and a deliberately invalid variant."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    args = parser.parse_args()
    compiler = args.arp_root.resolve() / "bin/arp_script_aotc.exe"
    source = Path(__file__).resolve().parents[1] / "examples/validate-script"
    with tempfile.TemporaryDirectory(prefix="arp script validation ") as workspace:
        example = Path(workspace) / "example"
        shutil.copytree(source, example)
        manifest = example / "score.package.yaml"
        subprocess.run([compiler, "compile", manifest, "--output", example / "compiled"],
                       cwd=example, check=True, timeout=30)
        (example / "score.arp").write_text("def add_points(\n", encoding="utf-8")
        failed = subprocess.run([compiler, "compile", manifest, "--output", example / "broken"], cwd=example,
                                capture_output=True, text=True, timeout=30)
        assert failed.returncode != 0 and "score.arp" in (failed.stdout + failed.stderr), failed
    print(json.dumps({"status": "ok", "scenario": "script-validation"}))


if __name__ == "__main__":
    main()
