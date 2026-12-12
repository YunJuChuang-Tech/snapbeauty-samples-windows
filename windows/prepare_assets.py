"""Install the SDK assets and one host-owned makeup style into a new directory."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zlib

import numpy as np
from PIL import Image


def prepare_host_images(source, host, images):
    # Windows FileResources reads raw buffers. SDK tools may output zlib for mobile.
    for image in images.values():
        for record in (image, image.get("argb", {})):
            if record.get("encoding") != "zlib":
                continue
            path = host / record["file"]
            data = zlib.decompress(path.read_bytes())
            if len(data) != record["bytes"] or hashlib.sha256(data).hexdigest() != record["rawSha256"]:
                raise ValueError("Invalid host texture: " + record["file"])
            target = path.with_suffix("")
            target.write_bytes(data)
            record["file"] = target.relative_to(host).as_posix()
            record["sha256"] = record.pop("rawSha256")
            del record["encoding"]

    # The minimal dawn package only includes eyebrow_01. Supply the other
    # presets using the same premultiplied WebP conversion as the SDK.
    for path in sorted((source / "makeup/eyebrow").glob("eyebrow_*.webp")):
        name = path.relative_to(source).as_posix()
        if name in images:
            continue
        with Image.open(path) as image:
            rgba = np.array(image.convert("RGBA"), dtype=np.uint8)
        rgba[:, :, :3] = rgba[:, :, :3].astype(np.uint16) * rgba[:, :, 3:4] // 255
        data = rgba.tobytes()
        digest = hashlib.sha256(data).hexdigest()
        relative = "decoded/host-makeup/" + digest + ".rgba"
        (host / relative).write_bytes(data)
        images[name] = dict(width=rgba.shape[1], height=rgba.shape[0], premultiplied=True,
                            file=relative, sha256=digest, bytes=len(data))


def prepare(sdk, source, output):
    shutil.copytree(sdk / "Assets", output)
    with tempfile.TemporaryDirectory() as temporary:
        host = Path(temporary) / "host"
        subprocess.run(
            [sys.executable, str(sdk / "tools" / "prepare_host_makeup.py"),
             "--source", str(source), "--out", str(host)],
            check=True,
        )
        index = output / "resources.json"
        resources = json.loads(index.read_text(encoding="utf-8"))
        host_resources = json.loads((host / index.name).read_text(encoding="utf-8"))
        prepare_host_images(source, host, host_resources["images"])
        for directory in ("decoded", "makeup"):
            shutil.copytree(host / directory, output / directory, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("*.zlib"))
        overlap = resources["images"].keys() & host_resources["images"].keys()
        if overlap:
            raise ValueError(f"Makeup entries already present in SDK: {sorted(overlap)}")
        resources["images"].update(host_resources["images"])
        index.write_text(json.dumps(resources, indent=2) + "\n", encoding="utf-8")

        manifest = output / "asset-manifest.json"
        engine_manifest = json.loads(manifest.read_text(encoding="utf-8"))
        index_bytes = index.read_bytes()
        entry = next(item for item in engine_manifest["files"] if item["path"] == index.name)
        entry.update(bytes=len(index_bytes), sha256=hashlib.sha256(index_bytes).hexdigest())
        for directory in ("decoded", "makeup"):
            for path in sorted((host / directory).rglob("*")):
                if path.is_file() and path.suffix != ".zlib":
                    engine_manifest["files"].append(dict(path=path.relative_to(host).as_posix(),
                        bytes=path.stat().st_size, sha256=hashlib.sha256(path.read_bytes()).hexdigest()))
        manifest.write_text(json.dumps(engine_manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    prepare(args.sdk.resolve(), args.source.resolve(), args.output.resolve())
