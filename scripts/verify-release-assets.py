"""Rehearse the files that would accompany a Qt release, without publishing."""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path

QT_SOURCE = "qtbase-everywhere-src-6.8.3.tar.xz"
ICU_SOURCE = "icu4c-73_2-src.tgz"
SOURCE_HASHES = {
    QT_SOURCE: "56001b905601bb9023d399f3ba780d7fa940f3e4861e496a7c490331f49e0b80",
    ICU_SOURCE: "818a80712ed3caacd9b652305e01afc7fa167e6f2e94996da44b90c2ab604ce1",
}


def sha256(path):
    if path.is_symlink() or not path.is_file() or not path.stat().st_size:
        raise ValueError(f"Missing or empty artifact file: {path.name}")
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify(root, version):
    prefix = f"Orbite-{version}"
    groups = {
        f"{prefix}-macOS-arm64-CI-test": (f"{prefix}-macOS-arm64.dmg", ()),
        f"{prefix}-macOS-x86_64-CI-test": (f"{prefix}-macOS-x86_64.dmg", ()),
        f"{prefix}-Ubuntu-24.04-x64-CI-test": (
            f"{prefix}-ubuntu-24.04-x64.tar.gz", (QT_SOURCE, ICU_SOURCE)
        ),
        f"{prefix}-Windows-x64-CI-test": (f"{prefix}-windows-x64.zip", (QT_SOURCE,)),
    }
    if {entry.name for entry in root.iterdir()} != set(groups):
        raise ValueError("Expected exactly the four platform build artifacts")
    assets = {}
    for group, (package, sources) in groups.items():
        directory = root / group
        if directory.is_symlink() or not directory.is_dir():
            raise ValueError(f"Expected an artifact directory: {group}")
        checksum = package + ".sha256"
        expected_files = {package, checksum, *sources}
        if {entry.name for entry in directory.iterdir()} != expected_files:
            raise ValueError(f"Unexpected file list in {group}")
        digest = sha256(directory / package)
        record = directory / checksum
        if record.is_symlink() or not record.is_file() or record.stat().st_size > 512:
            raise ValueError(f"Invalid checksum file for {package}")
        pattern = r"[0-9a-f]{64}  " + re.escape(package)
        line = record.read_text(encoding="ascii").rstrip("\r\n")
        if not re.fullmatch(pattern, line) or line != f"{digest}  {package}":
            raise ValueError(f"SHA-256 mismatch or wrong filename for {package}")
        assets[package] = (digest, directory / package)
        for source in sources:
            source_path = directory / source
            digest = sha256(source_path)
            if digest != SOURCE_HASHES[source]:
                raise ValueError(f"Wrong corresponding source archive in {group}: {source}")
            assets.setdefault(source, (digest, source_path))
    return {
        name: {"sha256": digest, "bytes": path.stat().st_size}
        for name, (digest, path) in sorted(assets.items())
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifact_directory", type=Path)
    parser.add_argument("output_directory", type=Path)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    sha, run, attempt = (os.environ[key] for key in ("GITHUB_SHA", "GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT"))
    if not re.fullmatch(r"[0-9a-f]{40}", sha) or not all(re.fullmatch(r"[1-9][0-9]*", v) for v in (run, attempt)):
        raise ValueError("Valid source SHA, workflow run and attempt are required")
    assets = verify(args.artifact_directory, args.version)
    args.output_directory.mkdir(parents=True, exist_ok=False)
    manifest = {
        "stage": "rehearsal-only",
        "version": args.version,
        "checked_out_source": sha,
        "verification_workflow_run": int(run),
        "verification_workflow_attempt": int(attempt),
        "assets": assets,
    }
    (args.output_directory / "release-rehearsal.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    (args.output_directory / "SHA256SUMS").write_text(
        "".join(f"{entry['sha256']}  {name}\n" for name, entry in assets.items()), encoding="ascii"
    )
    for name, entry in assets.items():
        print(f"Verified {name}: {entry['bytes']} bytes, SHA-256 {entry['sha256']}")


if __name__ == "__main__":
    main()
