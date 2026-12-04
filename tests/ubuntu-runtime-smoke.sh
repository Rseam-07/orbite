#!/usr/bin/env bash
# Used in containers without the Qt SDK. The input archive is mounted read-only.
set -euo pipefail
probe=${1:?expected loader, desktop or xwayland}
expected=${2:?expected build fingerprint}
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
export HOME="$home"
export XDG_RUNTIME_DIR="$home/run"
mkdir -m 700 "$XDG_RUNTIME_DIR" "$home/relocated"
unset QT_ROOT_DIR QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH QT_QPA_PLATFORM LD_LIBRARY_PATH QML2_IMPORT_PATH

archive=Orbite-0.8.0-beta.2-ubuntu-24.04-x64.tar.gz
(cd /input && sha256sum -c "$archive.sha256")
tar -xzf "/input/$archive" -C "$home/relocated"
pkg="$home/relocated"

if [[ "$probe" == loader ]]; then
    grep -x 'VERSION_ID="24.04"' /etc/os-release
    test "$(dpkg --print-architecture)" = amd64
    dpkg-query -W | LC_ALL=C sort
    (
        export LD_LIBRARY_PATH="$pkg/lib"
        for elf in "$pkg/bin/Orbite" "$pkg"/plugins/platforms/*.so "$pkg"/plugins/sqldrivers/*.so "$pkg"/plugins/imageformats/libqjpeg.so; do
            echo "Checking ${elf#"$pkg/"}"
            ldd "$elf"
        done
    ) | tee "$home/ldd"
    if grep -F 'not found' "$home/ldd"; then exit 1; fi
    echo "Loader resolved all libraries before desktop tooling was installed"
    exit
fi

if [[ "$probe" == xwayland ]]; then
    unset DISPLAY WAYLAND_DISPLAY XAUTHORITY
    compositor=''
    app_pid=''
    stop_xwayland() {
        local status=$?
        if ((status != 0)); then
            cat "$home/weston.log" "$home/orbite.log" 2>/dev/null || true
        fi
        if [[ -n "$app_pid" ]]; then kill "$app_pid" 2>/dev/null || true; wait "$app_pid" 2>/dev/null || true; fi
        if [[ -n "$compositor" ]]; then kill "$compositor" 2>/dev/null || true; wait "$compositor" 2>/dev/null || true; fi
        rm -rf -- "$home"
    }
    trap stop_xwayland EXIT
    weston --backend=headless-backend.so --use-pixman --no-config --xwayland \
        --width=1440 --height=900 --socket=orbite-wayland > "$home/weston.log" 2>&1 &
    compositor=$!
    for ((i=0; i<50; ++i)); do
        kill -0 "$compositor" 2>/dev/null || exit 1
        DISPLAY="$(sed -nE 's/.*xserver listening on display (:[0-9]+).*/\1/p' "$home/weston.log" | head -n1)"
        if [[ -S "$XDG_RUNTIME_DIR/orbite-wayland" && -n "$DISPLAY" ]]; then break; fi
        sleep 0.2
    done
    test -S "$XDG_RUNTIME_DIR/orbite-wayland" && test -n "$DISPLAY"
    export DISPLAY WAYLAND_DISPLAY=orbite-wayland XDG_SESSION_TYPE=wayland
    test "$("$pkg/Orbite" --build-info --profile "$home/identity-only")" = "$expected"
    test ! -e "$home/identity-only"
    "$pkg/Orbite" --profile "$home/xwayland-profile" > "$home/orbite.log" 2>&1 &
    app_pid=$!
    visible=''
    for ((i=0; i<60; ++i)); do
        kill -0 "$app_pid" 2>/dev/null || exit 1
        visible="$(timeout 2s xdotool search --onlyvisible --pid "$app_pid" --all --name '^Orbite$' 2>/dev/null || true)"
        if [[ -n "$visible" && -s "$home/xwayland-profile/orbite.sqlite3" ]]; then break; fi
        sleep 0.2
    done
    test -n "$visible"
    test "$(sqlite3 -readonly "$home/xwayland-profile/orbite.sqlite3" 'PRAGMA user_version')" = 1
    test "$(sqlite3 -readonly "$home/xwayland-profile/orbite.sqlite3" 'PRAGMA quick_check')" = ok
    grep -F 'xserver listening on display' "$home/weston.log"
    echo 'Weston XWayland: visible packaged Orbite window and valid fresh profile without overriding the Qt platform.'
    exit 0
fi

if [[ "$probe" != desktop ]]; then exit 2; fi
xvfb-run -a -e /dev/stderr -s '-screen 0 1440x900x24' bash -euo pipefail -s -- "$pkg/Orbite" "$expected" <<'DESKTOP'
app="$1"
test "$("$app" --check-jpeg-decoder --profile "$HOME/check-jpeg-no-profile")" = 'JPEG decoder OK'
test ! -e "$HOME/check-jpeg-no-profile"
echo 'Decoded the JPEG fixture using the extracted archive without the Qt SDK.'
actual=$("$app" --build-info --profile "$HOME/identity-only")
test "$actual" = "$2"
test ! -e "$HOME/identity-only"
printf 'Packaged build fingerprint: %s\n' "$actual"
pid=''
wm=''
cleanup() {
    if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
    if [[ -n "$wm" ]]; then kill "$wm" 2>/dev/null || true; wait "$wm" 2>/dev/null || true; fi
}
trap cleanup EXIT
openbox > "$HOME/wm.log" 2>&1 &
wm=$!
for ((i=0; i<50; ++i)); do
    if xprop -root _NET_SUPPORTING_WM_CHECK | grep -q 'window id #'; then break; fi
    sleep 0.1
done
xprop -root _NET_SUPPORTING_WM_CHECK | grep 'window id #'

profile="$HOME/profile"
report_startup_failure() {
    local reason="$1" database=missing named_window=no pid_window=not-checked
    if [[ -s "$profile/orbite.sqlite3" ]]; then database=nonempty
    elif [[ -e "$profile/orbite.sqlite3" ]]; then database=empty
    fi
    if [[ -n "$ids" ]]; then named_window=yes; fi
    if [[ "$reason" == readiness-timeout ]]; then
        # Log only whether this synthetic process owns a visible window,
        # not window titles, profile contents or broad desktop state.
        if timeout 1s xdotool search --onlyvisible --pid "$pid" >/dev/null 2>&1; then
            pid_window=yes
        else
            pid_window=not-confirmed
        fi
    fi
    printf 'Orbite X11 startup failed: phase=%s reason=%s last_named_window=%s pid_window=%s profile_db=%s\n' \
        "$phase" "$reason" "$named_window" "$pid_window" "$database" >&2
    cat "$HOME/$phase.log" >&2
}
verify_schema() {
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" 'PRAGMA user_version')" = 1
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" "SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('projects','threads','settings')")" = 3
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" 'PRAGMA quick_check')" = ok
}
for phase in first-start reopen; do
    "$app" --profile "$profile" > "$HOME/$phase.log" 2>&1 &
    pid=$!
    id=''
    ids=''
    for ((i=0; i<60; ++i)); do
        if ! kill -0 "$pid" 2>/dev/null; then report_startup_failure process-exited; exit 1; fi
        ids=$(xdotool search --onlyvisible --pid "$pid" --all --name '^Orbite$' 2>/dev/null || true)
        if [[ -n "$ids" && -s "$profile/orbite.sqlite3" ]]; then
            id="${ids%%$'\n'*}"
            break
        fi
        sleep 0.2
    done
    if [[ -z "$id" ]]; then report_startup_failure readiness-timeout; exit 1; fi
    verify_schema
    timeout 5s xdotool windowactivate --sync "$id"
    xdotool key alt+F4
    for ((i=0; i<50; ++i)); do
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        sleep 0.1
    done
    if kill -0 "$pid" 2>/dev/null; then echo 'Window did not close' >&2; exit 1; fi
    wait "$pid"
    pid=''
    echo "$phase: visible X11 window, valid schema, normal window close"
done
DESKTOP
