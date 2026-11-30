#!/usr/bin/env python3
"""Writes fks-update.json for a release (see docs/design/v0.1.3-installer-updater.md).

    make-update-manifest.py --version 0.1.3 --tag v0.1.3 --notes "..." \
        --file windows-x64=FrankiesKaraokeStudio-Setup-0.1.3-x64.exe \
        --file macos-arm64=FrankiesKaraokeStudio-0.1.3-macOS-arm64.zip \
        --output fks-update.json

Each file's size and SHA-256 are taken from the file itself; its URL is the
GitHub Release download URL for the tag. The manifest is then signed, on the
owner's machine or in CI with the release key, exactly as it is written:

    openssl dgst -sha256 -sign release-key.pem -out fks-update.json.sig fks-update.json

and both files are uploaded to the same release as the packages. The private
key never goes into the repository.
"""
import argparse
import hashlib
import json
import os
import re
import sys

REPOSITORY = "RevolutionNLW/granda-karaoke"
PLATFORMS = {"windows-x64", "macos-arm64", "macos-x86_64"}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--notes", default="")
    parser.add_argument("--released", default="")
    parser.add_argument("--file", action="append", required=True, help="platform=path")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})", args.version):
        sys.exit("the version must be three whole numbers, such as 0.1.3")
    downloads = {}
    for item in args.file:
        platform, _, path = item.partition("=")
        if platform not in PLATFORMS or not os.path.isfile(path):
            sys.exit(f"bad --file {item}")
        name = os.path.basename(path)
        if not re.fullmatch(r"[A-Za-z0-9._-]+", name):
            sys.exit(f"the file name {name} has characters a release asset cannot keep")
        digest = hashlib.sha256()
        with open(path, "rb") as stream:
            for chunk in iter(lambda: stream.read(1 << 20), b""):
                digest.update(chunk)
        downloads[platform] = {
            "url": f"https://github.com/{REPOSITORY}/releases/download/{args.tag}/{name}",
            "size": os.path.getsize(path),
            "sha256": digest.hexdigest(),
        }
    manifest = {
        "format": 1,
        "product": "FrankiesKaraokeStudio",
        "version": args.version,
        "released": args.released,
        "notes": args.notes,
        "downloads": downloads,
    }
    with open(args.output, "w", encoding="utf-8", newline="\n") as stream:
        json.dump(manifest, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    print(f"wrote {args.output}: {', '.join(sorted(downloads))}")


if __name__ == "__main__":
    main()
