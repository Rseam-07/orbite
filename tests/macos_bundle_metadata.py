"""Audit the selected slice of binaries actually shipped inside Orbite.app."""

import plistlib
import re
import subprocess


MACH_O_MAGICS = {
    bytes.fromhex(magic) for magic in (
        "feedface", "cefaedfe", "feedfacf", "cffaedfe",
        "cafebabe", "bebafeca", "cafebabf", "bfbafeca",
    )
}


def version_tuple(value):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9]+(?:\.[0-9]+){0,2}", value):
        raise ValueError(f"Invalid macOS version: {value!r}")
    parts = tuple(map(int, value.split(".")))
    return parts + (0,) * (3 - len(parts))


def binary_macos_minimum(load_commands):
    versions = []
    for block in re.split(r"(?m)^\s*Load command \d+\s*$", load_commands):
        fields = dict(line.strip().split(None, 1) for line in block.splitlines()
                      if len(line.strip().split(None, 1)) == 2)
        if fields.get("cmd") == "LC_VERSION_MIN_MACOSX":
            versions.append(version_tuple(fields.get("version")))
        elif fields.get("cmd") == "LC_BUILD_VERSION" and fields.get("platform", "").upper() in {"MACOS", "MACOSX", "1"}:
            versions.append(version_tuple(fields.get("minos")))
    if not versions:
        raise ValueError("No macOS minimum load command in the selected slice")
    return max(versions)


def plist_minimums(info, arch):
    key = "LSMinimumSystemVersion"
    if key in info:
        yield key, version_tuple(info[key])
    key = "LSMinimumSystemVersionByArchitecture"
    if key in info:
        overrides = info[key]
        if not isinstance(overrides, dict):
            raise ValueError(f"Invalid {key}: expected a dictionary")
        if arch in overrides:
            yield f"{key}.{arch}", version_tuple(overrides[arch])


def verify_mounted_macos_floor(app, arch, target):
    floor = version_tuple(target)
    contents = app / "Contents"
    plist = contents / "Info.plist"
    with plist.open("rb") as stream:
        info = plistlib.load(stream)

    def check(component, version):
        display = ".".join(map(str, version))
        print(f"  {component} [{arch}]: {display}", flush=True)
        if version > floor:
            raise RuntimeError(f"{component} [{arch}] requires macOS {display}, above {target}")

    for key, version in plist_minimums(info, arch):
        check(f"Info.plist {key}", version)

    # Framework aliases are symlinks; walk the installed physical Versions tree.
    # Non-code resources (including translations and metadata) are not Mach-O.
    audited = set()
    for dirname in ("MacOS", "Frameworks", "PlugIns"):
        for path in sorted((contents / dirname).rglob("*")):
            if path.is_symlink() or not path.is_file():
                continue
            with path.open("rb") as stream:
                if stream.read(4) not in MACH_O_MAGICS:
                    continue
            component = path.relative_to(contents).as_posix()
            try:
                output = subprocess.check_output(
                    ["/usr/bin/otool", "-arch", arch, "-l", str(path)], text=True, timeout=10,
                )
                version = binary_macos_minimum(output)
            except (subprocess.SubprocessError, ValueError) as exc:
                raise RuntimeError(f"Cannot read minimum for {component} [{arch}]: {exc}") from exc
            check(component, version)
            audited.add(component)

    required = {"MacOS/Orbite", "PlugIns/platforms/libqcocoa.dylib",
                "PlugIns/sqldrivers/libqsqlite.dylib", "PlugIns/imageformats/libqjpeg.dylib"}
    if not required <= audited or not any(p.startswith("Frameworks/") for p in audited):
        raise RuntimeError(f"Incomplete Mach-O audit: missing {sorted(required - audited)} "
                           f"or no physical framework binary")
    return len(audited)
