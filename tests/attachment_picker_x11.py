"""Exercise direct file and folder selection in the extracted Qt package on X11."""

import os
from pathlib import Path
import subprocess
import sys
import time

import pyatspi

from native_file_drop_x11 import accessibles, mouse, point, read_thread, run, set_geometry, wait_for, window_id


def click_named(label):
    mouse(wait_for(f"visible control {label!r}", lambda: point(label)))
    run("xdotool", "click", "1")


def picker_field(title):
    for item in accessibles(pyatspi.Registry.getDesktop(0)):
        if item.name != title or not item.getState().contains(pyatspi.STATE_SHOWING):
            continue
        for child in accessibles(item, maximum=800):
            state = child.getState()
            if state.contains(pyatspi.STATE_EDITABLE) and state.contains(pyatspi.STATE_SHOWING):
                return child
    return None


def open_picker(shortcut, title):
    run("xdotool", "windowfocus", "--sync", wait_for("Orbite", lambda: window_id("^Orbite$")))
    run("xdotool", "key", "--clearmodifiers", shortcut)
    return wait_for(f"visible {title} picker window", lambda: window_id(f"^{title}$"))


def choose(shortcut, title, local_path):
    dialog = open_picker(shortcut, title)
    field = wait_for(f"filename field in {title}", lambda: picker_field(title))
    box = field.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
    if box.width < 10 or box.height < 10:
        raise RuntimeError(f"Filename field for {title} not on screen")
    run("xdotool", "windowfocus", "--sync", dialog)
    mouse((box.x + box.width // 2, box.y + box.height // 2))
    run("xdotool", "click", "1")
    if not field.queryEditableText().setTextContents(str(local_path)):
        raise RuntimeError(f"Could not enter the synthetic path in {title}")
    if field.queryText().getText(0, -1) != str(local_path):
        raise RuntimeError(f"Incorrect synthetic path in {title}")
    run("xdotool", "key", "--clearmodifiers", "Return")
    wait_for(f"{title} dialog to close", lambda: not window_id(f"^{title}$"))


def main(package, root):
    project = root / "Synthetic project"
    project.mkdir()
    attachment = root / "出発 [QA].txt"
    attachment.write_bytes(b"fixture-file")
    directory = root / "项目 附件"
    directory.mkdir()
    child = directory / "nested.md"
    child.write_bytes(b"fixture-folder")
    profile = root / "profile"
    db = profile / "orbite.sqlite3"
    draft_text = "direct picker unsent draft"
    env = {key: os.environ[key] for key in (
        "DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS", "HOME", "LANG",
        "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME",
        "QT_QPA_PLATFORM", "QT_SCALE_FACTOR", "QT_LINUX_ACCESSIBILITY_ALWAYS_ON",
    ) if key in os.environ}
    env["PATH"] = "/usr/bin:/bin"

    def persisted(expected):
        row = read_thread(db)
        return row and row["draft"] == {"text": draft_text, "files": [str(path) for path in expected]} \
            and row["messages"] == []

    with subprocess.Popen([package, "--profile", profile, project], env=env) as app:
        try:
            window = wait_for("Orbite main window", lambda: window_id("^Orbite$"))
            set_geometry(window, 240, 110, 1040, 730)
            run("xdotool", "windowfocus", "--sync", window)
            click_named("消息输入")
            run("xdotool", "type", "--clearmodifiers", draft_text)
            wait_for("an unsent typed draft", lambda: persisted([]))

            choose("ctrl+shift+a", "添加文件", attachment)
            wait_for("the exact selected file in the local draft", lambda: persisted([attachment]))
            choose("ctrl+shift+o", "添加文件夹", directory)
            expected = [attachment, directory]
            wait_for("both exact selected paths in the local draft", lambda: persisted(expected))

            dialog = open_picker("ctrl+shift+a", "添加文件")
            run("xdotool", "windowfocus", "--sync", dialog)
            run("xdotool", "key", "--clearmodifiers", "Escape")
            wait_for("cancelled picker to close", lambda: not window_id("^添加文件$"))
            # Wait past the controller's debounced SQLite save; cancellation must not change the draft.
            time.sleep(0.6)
            assert persisted(expected), "Cancelling changed the local draft"
            assert attachment.read_bytes() == b"fixture-file"
            assert child.read_bytes() == b"fixture-folder"
            assert not (project / ".orbit-attachments").exists(), "An unsent draft created prepared copies"
            print("Packaged X11 picker: Unicode file and folder selected, cancel kept the unsent draft and originals.",
                  flush=True)
        except Exception:
            for item in pyatspi.Registry.getDesktop(0):
                if item.name.casefold() == "orbite":
                    labels = [(node.getRoleName(), node.name) for node in accessibles(item)
                              if node.name and node.getState().contains(pyatspi.STATE_SHOWING)]
                    print("Visible synthetic Orbite controls:", labels[:100], file=sys.stderr)
            raise
        finally:
            if app.poll() is None:
                app.terminate()
                try:
                    app.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    app.kill()
                    app.wait()


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]).resolve())
