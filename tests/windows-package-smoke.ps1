param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][string]$Python,
    [Parameter(Mandatory)][string]$TempRoot
)

$ErrorActionPreference = 'Stop'
# Qt appends the application display name to a custom caption on Windows.
$startError = '启动失败 - Orbite'

function Test-Launch([string]$Profile, [string]$ExpectedTitle, [scriptblock]$WhileOpen = $null) {
    $dbPath = Join-Path $Profile 'orbite.sqlite3'
    $process = Start-Process -FilePath $Executable -ArgumentList "--profile `"$Profile`"" -PassThru -WorkingDirectory (Split-Path $Executable)
    try {
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            $process.Refresh()
            if ($process.HasExited) { throw "Orbite exited early: $($process.ExitCode)" }
            $handle = $process.MainWindowHandle
            $title = $process.MainWindowTitle
            if ($handle -ne [IntPtr]::Zero -and $title -ceq $ExpectedTitle) {
                Write-Output ("Windows ZIP saw '{0}' (PID {1}, {2} ms)." -f $ExpectedTitle, $process.Id, $timer.ElapsedMilliseconds)
                if ($null -ne $WhileOpen) { & $WhileOpen $process }
                $process.Refresh()
                if (-not $process.CloseMainWindow() -or -not $process.WaitForExit(5000)) {
                    throw "Window '$ExpectedTitle' did not close cleanly."
                }
                $exit = if ($ExpectedTitle -ceq $startError) { 1 } else { 0 }
                if ($process.ExitCode -ne $exit) {
                    throw "Window '$ExpectedTitle' returned $($process.ExitCode); expected $exit."
                }
                return
            }
            if ($title -ceq $startError -and $ExpectedTitle -cne $startError) {
                throw 'Orbite displayed a fatal startup dialog instead of the workbench.'
            }
            Start-Sleep -Milliseconds 250
        # Cold boot on hosted Windows can finish creating SQLite before the
        # native window becomes discoverable. Keep the exact title/close gates.
        } while ($timer.Elapsed.TotalSeconds -lt 20)
        $db = Get-Item -LiteralPath $dbPath -ErrorAction SilentlyContinue
        $size = if ($db) { $db.Length } else { 'absent' }
        $cpu = [Math]::Round($process.TotalProcessorTime.TotalMilliseconds)
        throw "Expected window '$ExpectedTitle'; PID=$($process.Id); waited=$($timer.ElapsedMilliseconds) ms; CPU=$cpu ms; HWND=$handle; title='$title'; profile bytes=$size."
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
    $codec = Start-Process -FilePath $Executable -ArgumentList '--check-jpeg-decoder' -PassThru -WorkingDirectory (Split-Path $Executable)
    try {
        if (-not $codec.WaitForExit(20000)) {
            $codec.Kill()
            throw 'Windows ZIP JPEG decoder probe timed out.'
        }
        if ($codec.ExitCode -ne 0) { throw "Windows ZIP could not decode the JPEG fixture (exit $($codec.ExitCode))." }
        Write-Output 'Windows ZIP decoded the JPEG fixture without Qt SDK paths.'
    } finally {
        $codec.Dispose()
    }
    $lock = Join-Path $normal 'workspace.lock'
    Test-Launch $normal 'Orbite' {
        param($first)
        $before = Get-Content -LiteralPath $lock -TotalCount 1
        if ($before -cne [string]$first.Id) { throw 'The first instance does not own the profile lock.' }
        Test-Launch $normal $startError
        $first.Refresh()
        $after = Get-Content -LiteralPath $lock -TotalCount 1
        if ($first.HasExited -or $first.MainWindowTitle -cne 'Orbite' -or $after -cne $before) {
            throw 'An overlapping launch displaced the original profile owner.'
        }
        Write-Output 'Windows ZIP refused a second instance for the same profile without displacing the first.'
    }
    if (Test-Path -LiteralPath $lock) { throw 'Normal exit did not release the profile lock.' }
    Test-Launch $normal 'Orbite'
    if (Test-Path -LiteralPath $lock) { throw 'Reopened instance did not release the profile lock.' }
    Write-Output 'Windows ZIP reopened the same profile successfully after a normal exit.'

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
