param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][string]$Python,
    [Parameter(Mandatory)][string]$TempRoot
)

$ErrorActionPreference = 'Stop'
# Qt appends the application display name to a custom caption on Windows.
$startError = '启动失败 - Orbite'

function Test-Launch([string]$Profile, [string]$ExpectedTitle) {
    $dbPath = Join-Path $Profile 'orbite.sqlite3'
    $process = Start-Process -FilePath $Executable -ArgumentList "--profile `"$Profile`"" -PassThru -WorkingDirectory (Split-Path $Executable)
    try {
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            $process.Refresh()
            if ($process.HasExited) { throw "Orbite exited early: $($process.ExitCode)" }
            $handle = $process.MainWindowHandle
            $title = $process.MainWindowTitle
            if ($handle -ne [IntPtr]::Zero -and $title -ceq $ExpectedTitle) { return }
            if ($title -ceq $startError -and $ExpectedTitle -cne $startError) {
                throw 'Orbite displayed a fatal startup dialog instead of the workbench.'
            }
            Start-Sleep -Milliseconds 250
        } while ($timer.Elapsed.TotalSeconds -lt 10)
        $db = Get-Item -LiteralPath $dbPath -ErrorAction SilentlyContinue
        $size = if ($db) { $db.Length } else { 'absent' }
        throw "Expected window '$ExpectedTitle'; HWND=$handle; title='$title'; profile bytes=$size."
    } finally {
        if (-not $process.HasExited) {
            Stop-Process -Id $process.Id -Force
            $process.WaitForExit()
        }
        $process.Dispose()
    }
}

$root = Join-Path $TempRoot ("orbite-smoke-" + [Guid]::NewGuid().ToString('N'))
$normal = Join-Path $root 'fresh profile'
$future = Join-Path $root 'unsupported profile'
try {
    Test-Launch $normal 'Orbite'

    # Use only the synthetic SQLite databases, and check the committed schema,
    # not the existence of the file created before initialization.
    $verify = @'
from contextlib import closing
from pathlib import Path
import sqlite3
import sys

db = Path(sys.argv[1]) / "orbite.sqlite3"
with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as profile:
    version = profile.execute("PRAGMA user_version").fetchone()[0]
    names = {row[0] for row in profile.execute("SELECT name FROM sqlite_master WHERE type = 'table'")}
if version != 1 or not {"projects", "threads", "settings"}.issubset(names):
    raise SystemExit(f"Fresh profile schema incomplete: version={version}, table count={len(names)}")
'@
    & $Python -I -c $verify $normal
    if ($LASTEXITCODE -ne 0) { throw 'Windows ZIP did not initialize the expected profile schema.' }
    Write-Output 'Windows ZIP opened the Orbite window and initialized the fresh profile.'

    New-Item -ItemType Directory -Path $future | Out-Null
    $create = @'
from contextlib import closing
from pathlib import Path
import sqlite3
import sys

with closing(sqlite3.connect(Path(sys.argv[1]) / "orbite.sqlite3")) as profile:
    with profile:
        profile.execute("PRAGMA user_version = 99")
'@
    & $Python -I -c $create $future
    if ($LASTEXITCODE -ne 0) { throw 'Failed to create the synthetic unsupported profile.' }
    Test-Launch $future $startError
    Write-Output 'Windows ZIP showed the distinct fatal dialog for an unsupported profile.'
} finally {
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
