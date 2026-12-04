Orbite Qt 0.8.0-beta.3 | Windows x64 preview

1. Extract Orbite-0.8.0-beta.3-windows-x64.zip completely. Keep the DLL and plugin folders
   beside Orbite.exe. Do not run it directly from a ZIP viewer.
2. If the Microsoft Visual C++ v14 x64 runtime is missing, run the included
   Microsoft-signed vc_redist.x64.exe once, then open Orbite.exe. You may need
   an administrator's permission to install the runtime. If a newer compatible
   runtime is already installed, skip this step; do not uninstall it.
   Microsoft also provides the latest x64 package:
   https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/#latest-supported-redistributable-version
3. To keep test data separate from your normal Orbite installation, open
   PowerShell in the extracted folder and run:
   .\Orbite.exe --profile (Join-Path $env:TEMP 'Orbite-Qt-08-QA')
4. For model chat, install the official Antigravity CLI and make sure
   agy --version works. Orbite uses the CLI's Google sign-in:
   https://antigravity.google/docs/cli-install
   Open a project and use Connect before sending a message. If browser
   sign-in isn't available, open Login Help for the PowerShell command
   (or run agy acp --login if agy is on PATH), then click Connect again.

Orbite.exe is unsigned. CI verifies the included runtime installer's Microsoft
signature and starts Orbite on a Windows Server 2022 runner with the runtime
already present. The first installation on a clean Windows desktop has not
been checked. Do not disable OS protections to run Orbite.

Qt Base 6.8.3 is dynamically linked and distributed under LGPL-3.0;
see Qt-LGPL-3.0.txt and Qt-GPL-3.0.txt. The GitHub Release (or the same Actions artifact for a development build)
contains the corresponding Qt Base source archive, including upstream build files
and third-party notices (also see https://doc.qt.io/qt-6.8/licenses-used-in-qt.html).
To use a compatible modified Qt, rebuild the shared Qt Base DLLs and plugins
and replace those distributed components in a separate copy, preserving
their relative paths. Orbite itself may be rebuilt from the source commit
identified by the Actions run.
