# Checks the Windows download as a player gets it (CI, on Windows, under
# Windows PowerShell 5.1):
#   powershell -File tools/player-kit/check-windows.ps1 -Zip <download.zip> -Place <empty folder>
#
# Unpacks it into a folder whose name has spaces, brackets and letters
# outside the ANSI code page, then: kit\files.txt (both ways); its own
# qilin.exe answers the identify contract for a file in a folder named that
# way; and its own compiler builds each game as the launcher does (build.cpp:
# build-flags.txt's flags, $kit as ..\kit from work\, -march=native), with
# link_check.cpp standing in for the lifted code, and the game starts and
# stops at its usage. (check-windows.sh has checked the layout and game.txt.)
# The exit codes are tools/game.conf's.
param([Parameter(Mandatory)][string]$Zip, [Parameter(Mandatory)][string]$Place)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
function Fail([string]$why) { throw "check-windows: $why" }

# name=value lines, the last of a name counting.
function Read-Values([string]$file) {
    $values = @{}
    foreach ($line in [System.IO.File]::ReadAllLines($file)) {
        if ($line -match '^\s*([A-Za-z0-9_.]+)\s*=\s*(.*?)\s*$') { $values[$Matches[1]] = $Matches[2] }
    }
    return $values
}
# (Set at a line's start, or inside game_details: `    USAGE_EXIT=3   # why`.)
$conf = [System.IO.File]::ReadAllText((Join-Path $here "..\game.conf"))
function Get-ExitCode([string]$name, [int]$default) {
    if ($conf -match "(?m)^\s*$name=(\d+)") { return [int]$Matches[1] }
    return $default   # (games.sh's)
}
$usageExit = Get-ExitCode "USAGE_EXIT" 1
$standinExit = Get-ExitCode "IDENTIFY_STANDIN_EXIT" 2

$place = Join-Path $Place ("Kit [check] " + [char]0x00e9 + [char]0x0142)
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (-not [System.IO.File]::Exists($Zip)) { Fail "no $Zip" }
[System.IO.Compression.ZipFile]::ExtractToDirectory($Zip, $place)   # not Expand-Archive: its destination is a wildcard pattern
$folders = @(Get-ChildItem -LiteralPath $place -Directory)
if ($folders.Count -ne 1) { Fail "the zip holds $($folders.Count) folders, not one" }
$top = $folders[0].FullName
$kit = Join-Path $top "kit"

# files.txt names every file, and only those.
$listed = @([System.IO.File]::ReadAllLines((Join-Path $kit "files.txt")) | Where-Object { $_ } | Sort-Object)
$present = @(Get-ChildItem -LiteralPath $top -Recurse -File -Force | ForEach-Object { $_.FullName.Substring($top.Length + 1).Replace('\', '/') } | Sort-Object)
$difference = Compare-Object $listed $present
if ($difference) { $difference | Format-Table | Out-String | Write-Host; Fail "kit\files.txt doesn't match the files" }
Write-Host "files: ok ($($listed.Count))"

# The recompiler: a file that isn't a disc, in a folder named outside the
# ANSI code page, answered as the identify contract's JSON.
$qilin = Join-Path $kit "qilin.exe"
& $qilin --version
if ($LASTEXITCODE -ne 0) { Fail "qilin --version failed" }
$discs = Join-Path $place ("Discs " + [char]0x0142)
New-Item -ItemType Directory -Path $discs | Out-Null
$standin = Join-Path $discs "standin.bin"
[System.IO.File]::WriteAllBytes($standin, [byte[]](9, 0))
# (What it says on the error stream is no failure of this script's.)
$ErrorActionPreference = "Continue"
$answer = (& $qilin identify $standin --json 2>$null) -join "`n"
$code = $LASTEXITCODE
$ErrorActionPreference = "Stop"
Write-Host $answer
if ($code -ne $standinExit -or $answer -notmatch '"ok": false') { Fail "qilin identify said $code" }
Write-Host "recompiler: ok"

# The games' build, as the launcher does it, in work\.
$work = Join-Path $top "work"
New-Item -ItemType Directory -Path (Join-Path $work "gen"), (Join-Path $work "obj") | Out-Null
Copy-Item -LiteralPath (Join-Path $here "link_check.cpp") -Destination (Join-Path $work "gen\link_check.cpp")
$flags = Read-Values (Join-Path $kit "build-flags.txt")
function Split-Flags([string]$name, [string]$game) {
    if (-not $flags.ContainsKey($name)) { return @() }
    return @($flags[$name] -split '\s+' | Where-Object { $_ } | ForEach-Object { $_.Replace('$kit', '../kit').Replace('$game', $game) })
}
$native = if ($flags.ContainsKey("native")) { Split-Flags "native" "" } else { @("-march=native") }
$main = Read-Values (Join-Path $kit "game.txt")
$compiler = Join-Path $kit $main["compiler"].Replace('/', '\')
function Invoke-Compiler([string[]]$arguments) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $compiler
    $info.Arguments = ($arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join " "
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    Write-Host "> clang++ $($info.Arguments)"
    $process = [System.Diagnostics.Process]::Start($info)
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) { Fail "the compiler said $($process.ExitCode)" }
}
# One game (game.txt has its exe), or several (kit\games\<game>.txt each).
$games = @(if ($main.ContainsKey("games")) { $main["games"] -split ';' | ForEach-Object { $_.Trim() } | Where-Object { $_ } } else { $main["game"] })
Invoke-Compiler (@(Split-Flags "cxxflags" $games[0]) + $native + @("-c", "gen/link_check.cpp", "-o", "obj/link_check.o"))
foreach ($game in $games) {
    $details = $main
    if ($main.ContainsKey("games")) { $details = Read-Values (Join-Path $kit "games\$game.txt") }
    $exe = $details["exe"]
    if (-not $exe) { Fail "no exe for $game" }
    Invoke-Compiler (@(Split-Flags "ldflags" $game) + @("-o", "obj/$exe", "obj/link_check.o") + @(Split-Flags "libs" $game))
    $built = Get-Item -LiteralPath (Join-Path $work "obj\$exe")
    if ($built.Length -lt 1MB) { Fail "$exe is too small: $($built.Length) bytes" }
    Write-Host "Built $($built.FullName), $($built.Length) bytes"

    # Started with no disc, it stops at once with its usage, having loaded
    # every library it links.
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $built.FullName
    $info.WorkingDirectory = $top
    $info.UseShellExecute = $false
    $info.RedirectStandardError = $true
    $info.RedirectStandardOutput = $true
    $process = [System.Diagnostics.Process]::Start($info)
    $stderr = $process.StandardError.ReadToEndAsync()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    if (-not $process.WaitForExit(60000)) { $process.Kill(); Fail "the stand-in game didn't stop" }
    Write-Host $stdout.Result $stderr.Result
    if ($process.ExitCode -ne $usageExit -or $stderr.Result -notmatch "usage: ") { Fail "$exe ended with $($process.ExitCode), not its usage" }
}
Write-Host "check-windows: the download is good"
