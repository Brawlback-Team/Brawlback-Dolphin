#!/usr/bin/env python3
"""Writes SHA256SUMS and the dolphin.json manifest the matchmaking server hands to clients.

Usage: dolphin-manifest.py OUT_DIR TAG COMMIT CONTRACT MIN_CLIENT ARCHIVE...

MIN_CLIENT can be empty. Each .zip's platform comes from its name,
Brawlback-Dolphin-<OS>-<arch>.zip.
"""

import hashlib
import json
import os
import re
import sys

ASSET_NAME = re.compile(r"^Brawlback-Dolphin-(Windows|Linux|macOS)-([A-Za-z0-9_]+)\.zip$")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def manifest(tag, commit, contract, min_client, zips):
    assets = {}
    for path in zips:
        name = os.path.basename(path)
        match = ASSET_NAME.match(name)
        if not match:
            raise ValueError(f"{name} isn't named Brawlback-Dolphin-<OS>-<arch>.zip")
        platform = f"{match.group(1).lower()}-{match.group(2)}"
        if platform in assets:
            raise ValueError(f"two .zip files for {platform}")
        assets[platform] = {"name": name, "size": os.path.getsize(path), "sha256": sha256(path)}
    result = {"tag": tag, "commit": commit, "contract": contract}
    if min_client:
        result["min_client"] = min_client
    result["assets"] = dict(sorted(assets.items()))
    return result


def main(argv):
    if len(argv) < 7:
        print(__doc__, file=sys.stderr)
        return 2
    out_dir, tag, commit, contract, min_client, *zips = argv[1:]
    data = manifest(tag, commit, int(contract), min_client, zips)
    with open(os.path.join(out_dir, "dolphin.json"), "w", encoding="utf-8") as file:
        json.dump(data, file, indent=2)
        file.write("\n")
    with open(os.path.join(out_dir, "SHA256SUMS"), "w", encoding="utf-8") as file:
        for asset in data["assets"].values():
            file.write(f"{asset['sha256']}  {asset['name']}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
