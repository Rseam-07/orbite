Orbite Qt 0.8.0-beta.3 | Ubuntu 24.04 x64 preview

For a GitHub Release download, compare the full hash with the same filename in
SHA256SUMS:
  sha256sum Orbite-0.8.0-beta.3-ubuntu-24.04-x64.tar.gz
For a GitHub Actions artifact, extract the outer ZIP first, then run:
  sha256sum -c Orbite-0.8.0-beta.3-ubuntu-24.04-x64.tar.gz.sha256

The launcher defaults to Qt's xcb backend. Use an X11 desktop, or a
Wayland desktop with XWayland available (DISPLAY must be set).
The startup check covers Xvfb and Weston with XWayland in CI, not a full
physical desktop. The package does not include a native Wayland plugin.
On a minimal Ubuntu 24.04 system, install these runtime dependencies before
launching Orbite:
  sudo apt install fontconfig fonts-dejavu-core libfreetype6 libglib2.0-0t64 libdbus-1-3 \
    libegl1 libgl1 libopengl0 libx11-xcb1 libxcb-cursor0 \
    libxkbcommon-x11-0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 \
    libxcb-render-util0 libxcb-shape0 libxcb-randr0 libxcb-render0 \
    libxcb-shm0 libxcb-sync1 libxcb-xfixes0 libxcb-xkb1

Extract the Orbite tar.gz archive into a fresh folder:
  mkdir -p Orbite-Qt-08-QA
  tar -xzf Orbite-0.8.0-beta.3-ubuntu-24.04-x64.tar.gz -C Orbite-Qt-08-QA
  cd Orbite-Qt-08-QA
  ./Orbite --profile "$(mktemp -d)"

Use the top-level Orbite launcher, not bin/Orbite. It uses the bundled Qt
and ICU shared libraries. This command makes a fresh profile each time;
reuse the path after --profile if you want to keep a test conversation.

No Qt SDK is needed. Model chat uses the official Antigravity CLI and
its Google sign-in: https://antigravity.google/docs/cli-install
Open a project and use Connect before sending a message. If browser sign-in
isn't available, open Login Help for the terminal command (or run
agy acp --login if agy is on PATH), then click Connect again.

The GitHub Release (or the same Actions artifact for a development build)
contains the matching Qt Base 6.8.3 and ICU4C 73.2 source archives. See Qt-LGPL-3.0.txt, Qt-GPL-3.0.txt and ICU-LICENSE.txt
and the Qt third-party notices at https://doc.qt.io/qt-6.8/licenses-used-in-qt.html.
Compatible rebuilt Qt/ICU shared libraries and Qt plugins can replace the
bundled versions in a separate copy, preserving paths and filenames.
Orbite can be rebuilt from the source commit named on the Actions run.
