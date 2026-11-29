#!/usr/bin/env bash
# Used in containers without the Qt SDK. The input archive is mounted read-only.
set -euo pipefail
probe=${1:?expected loader or desktop}
expected=${2:?expected build fingerprint}
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
export HOME="$home"
export XDG_RUNTIME_DIR="$home/run"
mkdir -m 700 "$XDG_RUNTIME_DIR" "$home/relocated"
unset QT_ROOT_DIR QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH LD_LIBRARY_PATH QML2_IMPORT_PATH

archive=Orbite-0.8.0-beta.2-ubuntu-24.04-x64.tar.gz
(cd /input && sha256sum -c "$archive.sha256")
tar -xzf "/input/$archive" -C "$home/relocated"
pkg="$home/relocated"
export QT_QPA_PLATFORM=xcb

if [[ "$probe" == loader ]]; then
    grep -x 'VERSION_ID="24.04"' /etc/os-release
    test "$(dpkg --print-architecture)" = amd64
    dpkg-query -W | LC_ALL=C sort
    (
        export LD_LIBRARY_PATH="$pkg/lib"
        for elf in "$pkg/bin/Orbite" "$pkg"/plugins/platforms/*.so "$pkg"/plugins/sqldrivers/*.so; do
            echo "Checking ${elf#"$pkg/"}"
            ldd "$elf"
        done
    ) | tee "$home/ldd"
    if grep -F 'not found' "$home/ldd"; then exit 1; fi
    echo "Loader resolved all libraries before desktop tooling was installed"
    exit
fi

if [[ "$probe" != desktop ]]; then exit 2; fi
xvfb-run -a -e /dev/stderr -s '-screen 0 1440x900x24' bash -euo pipefail -s -- "$pkg/Orbite" "$expected" <<'DESKTOP'
app="$1"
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
verify_schema() {
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" 'PRAGMA user_version')" = 1
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" "SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('projects','threads','settings')")" = 3
    test "$(sqlite3 -readonly "$profile/orbite.sqlite3" 'PRAGMA quick_check')" = ok
}
for phase in first-start reopen; do
    "$app" --profile "$profile" > "$HOME/$phase.log" 2>&1 &
    pid=$!
    id=''
    for ((i=0; i<60; ++i)); do
        if ! kill -0 "$pid" 2>/dev/null; then cat "$HOME/$phase.log"; exit 1; fi
        ids=$(xdotool search --onlyvisible --pid "$pid" --all --name '^Orbite$' 2>/dev/null || true)
        if [[ -n "$ids" && -s "$profile/orbite.sqlite3" ]]; then
            id="${ids%%$'\n'*}"
            break
        fi
        sleep 0.2
    done
    if [[ -z "$id" ]]; then cat "$HOME/$phase.log"; exit 1; fi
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
