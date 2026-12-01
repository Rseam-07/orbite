"""Check the shipped Qt app from a read-only disk image on a disposable Mac runner."""

import argparse
from contextlib import closing
import hashlib
from pathlib import Path
import platform
import shutil
import sqlite3
import subprocess
import tempfile
import time

from macos_bundle_metadata import verify_mounted_macos_floor


def phase(message):
    print(message, flush=True)


def profile_state(db, workspace=None):
    if not db.is_file():
        return None
    try:
        with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True, timeout=0.1)) as connection:
            version = connection.execute("PRAGMA user_version").fetchone()[0]
            tables = {name for (name,) in connection.execute(
                "SELECT name FROM sqlite_master WHERE type = 'table'"
            )}
            if version != 1 or not {"projects", "threads", "settings"} <= tables:
                return None
            if workspace is None:
                return True
            projects = connection.execute("SELECT id, root FROM projects").fetchall()
            threads = connection.execute("SELECT id, project FROM threads").fetchall()
            if len(projects) != 1 or len(threads) != 1:
                return None
            project_id, saved_path = projects[0]
            thread_id, linked_project = threads[0]
            if linked_project != project_id or not Path(saved_path).is_dir():
                return None
            if not Path(saved_path).samefile(workspace):
                return None
            if connection.execute("PRAGMA quick_check").fetchone() != ("ok",):
                raise RuntimeError("SQLite quick_check failed after packaged project launch")
            return project_id, thread_id
    except sqlite3.OperationalError as exc:
        if exc.sqlite_errorcode in (sqlite3.SQLITE_BUSY, sqlite3.SQLITE_LOCKED, sqlite3.SQLITE_CANTOPEN):
            return None
        raise


def lock_owner(lock):
    try:
        lines = lock.read_text(encoding="utf-8").splitlines()
        return lines[0] if lines else None
    except FileNotFoundError:
        return None


def checked_launch(executable, env, home, profile, workspace=None):
    db = profile / "orbite.sqlite3"
    lock = profile / "workspace.lock"
    command = [str(executable), "--profile", str(profile)]
    if workspace is not None:
        command.append(str(workspace))
    with subprocess.Popen(command, env=env, cwd=home, stdin=subprocess.DEVNULL) as app:
        try:
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline and app.poll() is None:
                # An old database plus an open fatal dialog is not a successful
                # restart. This process must actually own the profile lock.
                state = profile_state(db, workspace) if lock_owner(lock) == str(app.pid) else None
                if state:
                    try:
                        app.wait(timeout=0.5)
                    except subprocess.TimeoutExpired:
                        return state, app.pid
                    break
                time.sleep(0.25)
            raise RuntimeError(f"Mounted app did not own and open the expected profile (exit={app.poll()}, "
                               f"lock owner={lock_owner(lock)})")
        finally:
            # Terminate only this disposable runner's child. A forced exit
            # leaves the real Qt lock behind for the next launch to recover.
            if app.poll() is None:
                app.kill()
                app.wait(timeout=5)


def check_startup(executable, scratch):
    home, temp, profile, workspace = (scratch / name for name in
                                      ("Home", "Temp", "测试资料 Fresh profile", "示例项目 Workspace"))
    for directory in (home, temp, profile, workspace):
        directory.mkdir()
    env = {
        "HOME": str(home),
        "TMPDIR": str(temp),
        "LANG": "en_US.UTF-8",
        "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
        "QT_QPA_PLATFORM": "cocoa",
    }
    phase("Decode an independent JPEG fixture using the mounted Orbite executable")
    subprocess.run([str(executable), "--check-jpeg-decoder"], check=True, timeout=20,
                   cwd=home, env=env, stdin=subprocess.DEVNULL)
    phase("Launch mounted Orbite on Cocoa without Qt SDK paths")
    checked_launch(executable, env, home, profile)
    phase("Mounted executable remained running and initialized SQLite schema v1")
    first, owner = checked_launch(executable, env, home, profile, workspace)
    if lock_owner(profile / "workspace.lock") != str(owner):
        raise RuntimeError("The interrupted process did not leave the expected stale profile lock")
    second, _ = checked_launch(executable, env, home, profile, workspace)
    if second != first:
        raise RuntimeError("Restart did not preserve the exact Unicode project and session")
    phase("Mounted DMG reclaimed a stale lock and reopened the exact Unicode project and session")


def detach_image(mount):
    command = ["/usr/bin/hdiutil", "detach", str(mount)]
    for attempt in range(4):
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, timeout=10)
        if result.returncode == 0:
            if result.stdout:
                phase(result.stdout.rstrip())
            return
        # WindowServer or indexing can briefly hold the read-only image after
        # the smoke process exits. Do not force unmount or hide other failures.
        if attempt == 3 or "resource busy" not in result.stderr.casefold():
            raise subprocess.CalledProcessError(result.returncode, command, result.stdout, result.stderr)
        phase(f"Image still busy; retrying clean detach ({attempt + 1}/3)")
        time.sleep(0.75 * (attempt + 1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dist", type=Path)
    parser.add_argument("arch", choices=("arm64", "x86_64"))
    parser.add_argument("--minimum-macos", required=True, help="Expected deployment floor from this build")
    args = parser.parse_args()
    if platform.system() != "Darwin" or platform.machine() != args.arch:
        raise RuntimeError(f"Expected native macOS {args.arch}, got {platform.system()} {platform.machine()}")
    images = sorted(args.dist.resolve().glob(f"Orbite-*-macOS-{args.arch}.dmg"))
    if len(images) != 1:
        raise RuntimeError(f"Expected exactly one {args.arch} candidate DMG, found {len(images)}")
    image, = images
    with image.open("rb") as stream:
        actual = hashlib.file_digest(stream, "sha256").hexdigest()
    if image.with_suffix(".dmg.sha256").read_text(encoding="ascii").split() != [actual, image.name]:
        raise RuntimeError(f"Checksum does not match {image.name}")

    scratch = Path(tempfile.mkdtemp(prefix="orbite-dmg-smoke-")).resolve()
    mount = scratch / "Mount"
    mount.mkdir()
    attached = False
    try:
        phase(f"Attach {image.name} read-only")
        subprocess.run(["/usr/bin/hdiutil", "attach", str(image), "-readonly", "-nobrowse",
                        "-mountpoint", str(mount)], stdin=subprocess.DEVNULL, check=True, timeout=60)
        attached = True
        app = mount / "Orbite.app"
        executable = app / "Contents/MacOS/Orbite"
        phase("Verify the mounted bundle, plugins and native executable slice")
        for plugin in ("platforms/libqcocoa.dylib", "sqldrivers/libqsqlite.dylib"):
            if not (app / "Contents/PlugIns" / plugin).is_file():
                raise RuntimeError(f"Missing Qt plugin in mounted bundle: {plugin}")
        slices = subprocess.check_output(["/usr/bin/lipo", "-archs", str(executable)],
                                         text=True, timeout=10).split()
        if slices != [args.arch]:
            raise RuntimeError(f"Expected only {args.arch}, got {slices}")
        subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", str(app)],
                       check=True, timeout=30)
        phase(f"Check selected-slice minimum OS metadata against macOS {args.minimum_macos}")
        count = verify_mounted_macos_floor(app, args.arch, args.minimum_macos)
        phase(f"Metadata only: {count} installed images do not exceed macOS {args.minimum_macos}")
        phase(f"Runtime smoke uses native macOS {platform.mac_ver()[0]} ({args.arch}), not the deployment floor")
        check_startup(executable, scratch)
    finally:
        # A failed or timed-out attach can still leave a mounted volume. Never remove it recursively.
        if attached or mount.is_mount():
            phase("Detach the smoke-test image")
            detach_image(mount)
        if mount.is_mount():
            raise RuntimeError(f"Image still mounted at {mount}; leaving temporary directory intact")
        shutil.rmtree(scratch)


if __name__ == "__main__":
    main()
