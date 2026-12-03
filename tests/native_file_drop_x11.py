"""Exercise real Thunar -> packaged Orbite Xdnd in an isolated X11 session."""

from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import time

import pyatspi


def run(*args):
    return subprocess.check_output(args, text=True, timeout=5).strip()


def wait_for(description, predicate, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            result = predicate()
            if result:
                return result
        except (sqlite3.OperationalError, LookupError, RuntimeError):
            pass
        time.sleep(0.15)
    raise RuntimeError(f"Timed out waiting for {description}")


def window_id(name):
    try:
        return run("xdotool", "search", "--onlyvisible", "--name", name).splitlines()[0]
    except (subprocess.CalledProcessError, IndexError):
        return None


def accessibles(root, maximum=4000):
    stack = [root]
    for _ in range(maximum):
        if not stack:
            return
        item = stack.pop()
        if item is None:
            continue
        yield item
        stack.extend(reversed(list(item)))


def point(name):
    for item in accessibles(pyatspi.Registry.getDesktop(0)):
        if item.name != name or not item.getState().contains(pyatspi.STATE_SHOWING):
            continue
        box = item.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
        if box.width > 4 and box.height > 4 and box.x >= 0 and box.y >= 0:
            # The accessible cell in a details view may fill a wide column.
            return (box.x + min(box.width // 2, 50), box.y + box.height // 2)
    return None


def set_geometry(window, x, y, width, height):
    run("xdotool", "windowsize", "--sync", window, str(width), str(height))
    run("xdotool", "windowmove", "--sync", window, str(x), str(y))


def mouse(destination):
    run("xdotool", "mousemove", str(destination[0]), str(destination[1]))


def drag(source, target):
    if source[0] >= 420 or target[0] < 430:
        raise RuntimeError(f"Window layout overlapped: {source} -> {target}")
    mouse(source)
    run("xdotool", "mousedown", "1")
    try:
        # Leave Thunar's file list to the right first. A diagonal through the
        # list can hover other directory rows and trigger Thunar's auto-navigation.
        start = source
        for destination in ((450, source[1]), target):
            for step in range(1, 16):
                mouse(tuple(a + (b - a) * step // 15 for a, b in zip(start, destination)))
                time.sleep(0.03)
            start = destination
        time.sleep(0.3)
    finally:
        run("xdotool", "mouseup", "1")


def read_project_threads(db):
    if not db.is_file():
        return None
    with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True, timeout=0.2)) as connection:
        projects = connection.execute("SELECT root FROM projects").fetchall()
        rows = connection.execute(
            "SELECT threads.id, projects.root, threads.data FROM threads "
            "LEFT JOIN projects ON threads.project = projects.id"
        ).fetchall()
    return projects, [(thread_id, root, json.loads(data)) for thread_id, root, data in rows]


def read_thread(db):
    # Shared by the standalone native attachment picker test.
    state = read_project_threads(db)
    return state[1][0][2] if state and len(state[1]) == 1 else None

def main(package, root):
    file_source = root / "Native file fixture"
    file_source.mkdir()
    folder_source = root / "Native folder fixture"
    folder_source.mkdir()
    project_source = root / "Native project fixture"
    project_source.mkdir()
    project = project_source / "项目 [QA]"
    project.mkdir()
    file = file_source / "说明 [QA].txt"
    folder = folder_source / "测试 文件夹"
    file.write_text("Synthetic native file marker", encoding="utf-8")
    folder.mkdir()
    nested = folder / "nested"
    nested.mkdir()
    child = nested / "README.txt"
    child.write_text("Synthetic nested folder marker", encoding="utf-8")
    profile = root / "profile"
    db = profile / "orbite.sqlite3"
    message = "unsent native drop draft"
    run("xfconf-query", "-c", "thunar", "-p", "/last-view", "-n", "-t", "string", "-s", "ThunarDetailsView")
    processes = []
    try:
        # No real CLI or inherited provider environment; notification reads only the synthetic profile.
        app_env = {key: os.environ[key] for key in (
            "DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS", "HOME",
            "LANG", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME",
            "QT_QPA_PLATFORM", "QT_SCALE_FACTOR", "QT_LINUX_ACCESSIBILITY_ALWAYS_ON",
        ) if key in os.environ}
        app_env["PATH"] = "/usr/bin:/bin"
        app_env["HOME"] = str(root)
        processes.append(subprocess.Popen([package, "--profile", profile], env=app_env))
        app = wait_for("Orbite window", lambda: window_id("^Orbite$"))
        set_geometry(app, 440, 30, 1100, 870)
        wait_for("empty Orbite Workbench", lambda: point("从项目开始"))
        wait_for("empty synthetic profile", lambda: read_project_threads(db) == ([], []))
        processes.append(subprocess.Popen(["thunar", project_source]))
        browser = wait_for("Thunar file-manager window", lambda: window_id(project_source.name))
        set_geometry(browser, 0, 0, 410, 670)

        origin = wait_for("visible Thunar project folder", lambda: point(project.name))
        destination = wait_for("visible first-run folder drop target",
                               lambda: point("或将本地文件夹拖到这里"))
        print(f"Native project drop {project.name}: {origin} -> {destination}", flush=True)
        drag(origin, destination)

        def matching_thread(text="", files=None, expected_id=None):
            state = read_project_threads(db)
            canonical_project = str(project.resolve())
            if not state or state[0] != [(canonical_project,)] or len(state[1]) != 1:
                return None
            thread_id, project_root, thread = state[1][0]
            if project_root != canonical_project or (expected_id is not None and thread_id != expected_id):
                return None
            draft = {"text": text, "files": [] if files is None else files}
            if thread["draft"] == draft and thread["messages"] == [] and thread["remote"] == "":
                return thread_id
            return None

        thread_id = wait_for("one new offline session at the dropped project root", matching_thread)
        assert project.is_dir(), "The native project drag moved the original folder."
        print("Thunar Xdnd: local folder opened as a project without sending or staging it.", flush=True)
        composer = wait_for("accessible Orbite composer", lambda: point("消息输入"))
        run("xdotool", "windowfocus", "--sync", app)
        mouse(composer)
        run("xdotool", "click", "1", "type", "--clearmodifiers", message)
        expected = []

        def matches():
            return matching_thread(message, expected, thread_id)

        wait_for("typed local draft before dragging", matches)
        for item in (file, folder, file):
            run("xdotool", "windowfocus", "--sync", browser)
            if item.parent.name not in run("xdotool", "getwindowname", browser):
                # Use distinct folders so GTK cannot spring-load another fixture row
                # while the pointer is still inside the source window.
                run("xdotool", "key", "--clearmodifiers", "ctrl+l")
                run("xdotool", "type", "--clearmodifiers", str(item.parent))
                run("xdotool", "key", "Return")
                wait_for(f"Thunar directory {item.parent.name}",
                         lambda: item.parent.name in run("xdotool", "getwindowname", browser))
            origin = wait_for(f"visible Thunar row {item.name}", lambda: point(item.name))
            target = wait_for("visible Orbite composer", lambda: point("消息输入"))
            print(f"Native drop {item.name}: {origin} -> {target}; source: "
                  f"{run('xdotool', 'getwindowname', browser)}", flush=True)
            drag(origin, target)
            print(f"Thunar after drop: {run('xdotool', 'getwindowname', browser)}", flush=True)
            if str(item) not in expected:
                expected.append(str(item))
                wait_for(f"persisted attachment {item.name} and unsent draft", matches)
            else:
                time.sleep(1.0)
                assert matches(), "Repeated native drag duplicated or altered the draft."
            assert file.is_file() and child.is_file(), "The native drag moved an original."
        print("Thunar Xdnd: one Unicode file and one nested folder staged once, originals and unsent draft intact.")
    except Exception:
        print("Visible X11 windows:", subprocess.run(
            ["xwininfo", "-root", "-tree"], capture_output=True, text=True, timeout=5
        ).stdout[-4000:], file=sys.stderr)
        print("Synthetic project state:", read_project_threads(db), file=sys.stderr)
        for app in pyatspi.Registry.getDesktop(0):
            if app.name.casefold() == "thunar":
                labels = [(item.getRoleName(), item.name) for item in accessibles(app)
                          if item.name and item.getState().contains(pyatspi.STATE_SHOWING)]
                print("Visible Thunar accessibility labels:", labels[:100], file=sys.stderr)
        raise
    finally:
        for process in reversed(processes):
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
