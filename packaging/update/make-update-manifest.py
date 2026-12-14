#!/usr/bin/env python3
"""Writes fks-update.json for a release (see docs/design/v0.1.3-installer-updater.md).

    make-update-manifest.py --version 0.1.3 --tag v0.1.3 --notes "..." \
        --file windows-x64=FrankiesKaraokeStudio-Setup-0.1.3-x64.exe \
        --file macos-arm64=FrankiesKaraokeStudio-0.1.3-macOS-arm64.zip \
        --output fks-update.json

Each file's size and SHA-256 are taken from the file itself; its URL is the
GitHub Release download URL for the tag. The manifest is then signed on the
owner's Mac, exactly as it is written:

    openssl dgst -sha256 -sign release-key.pem -out fks-update.json.sig fks-update.json

and both files are uploaded to the same release as the packages. The private
key never leaves that Mac and never goes into the repository or CI.
"""
import argparse
import hashlib
import json
import os
import re
import sys

DEFAULT_REPOSITORY = "RevolutionNLW/fks-releases"
PLATFORMS = {"windows-x64", "macos-arm64", "macos-x86_64"}


def repository_name(value):
    owner_pattern = r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,37}[A-Za-z0-9])?"
    repository_pattern = r"[A-Za-z0-9._-]{1,100}"
    if not re.fullmatch(rf"{owner_pattern}/{repository_pattern}", value):
        raise argparse.ArgumentTypeError("the repository must be a GitHub owner/name")
    if value.rsplit("/", 1)[1] in {".", ".."}:
        raise argparse.ArgumentTypeError("the repository must be a GitHub owner/name")
    return value


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--notes", default="")
    parser.add_argument("--released", default="")
    parser.add_argument("--file", action="append", required=True, help="platform=path")
    parser.add_argument("--repository", type=repository_name, default=DEFAULT_REPOSITORY)
    parser.add_argument("--output", required=True)
    parser.add_argument("--source-commit", default="",
                        help="the source commit this release was built from (signed with the manifest)")
    args = parser.parse_args()
    if not re.fullmatch(r"(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})", args.version):
        sys.exit("the version must be three whole numbers, such as 0.1.3")
    if args.source_commit and not re.fullmatch(r"[0-9a-f]{40}", args.source_commit):
        sys.exit("--source-commit must be a full 40-character commit id")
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
            "url": f"https://github.com/{args.repository}/releases/download/{args.tag}/{name}",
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
    # Ignored by the program; lets the next release find, from signed data,
    # which keys this version really trusts (a moved source tag cannot lie).
    if args.source_commit:
        manifest["source"] = args.source_commit
    with open(args.output, "w", encoding="utf-8", newline="\n") as stream:
        json.dump(manifest, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    print(f"wrote {args.output}: {', '.join(sorted(downloads))}")


if __name__ == "__main__":
    main()
