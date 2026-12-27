@echo off
rem BioShock Remastered VR installer. Double click it, or use it from a command line:
rem   "Install BioShock Remastered VR.bat" install     or     uninstall     (optional second word: the game folder)
rem It only adds files next to the game's exe. No game file is changed, and uninstall removes what it added.
setlocal DisableDelayedExpansion
set "BSVR_HERE=%~dp0"
set "BSVR_ARG=%~1"
set "BSVR_GAME=%~2"
set "BSVR_SELF=%~f0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -Command "$t = [IO.File]::ReadAllText($env:BSVR_SELF); $s = $t.Substring($t.IndexOf('#PS' + 'START') + 8); Invoke-Expression $s"
set "BSVR_RESULT=%ERRORLEVEL%"
if "%BSVR_ARG%"=="" pause
exit /b %BSVR_RESULT%

#PSSTART
$ErrorActionPreference = 'Stop'
$name = 'BioShock Remastered VR'
$files = Join-Path $env:BSVR_HERE 'files\Build\Final'
$arg = $env:BSVR_ARG
$exe = 'Build\Final\BioshockHD.exe'

function Fail($text) {
    Write-Host ''
    Write-Host "${name}: $text" -ForegroundColor Red
    exit 1
}

# Steam's own library list and the game's manifest (app 409710) say where the game is.
function Find-Game {
    $roots = @()
    try {
        $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam').SteamPath -replace '/', '\'
        $roots += $steam
        $list = [IO.File]::ReadAllText((Join-Path $steam 'steamapps\libraryfolders.vdf'))
        foreach ($m in [regex]::Matches($list, '"path"\s+"([^"]+)"')) { $roots += ($m.Groups[1].Value -replace '\\\\', '\') }
    } catch { }
    foreach ($r in $roots) {
        $folder = 'BioShock Remastered'
        try {
            $m = [regex]::Match([IO.File]::ReadAllText((Join-Path $r 'steamapps\appmanifest_409710.acf')), '"installdir"\s+"([^"]+)"')
            if ($m.Success) { $folder = $m.Groups[1].Value }
        } catch { }
        try {
            $g = Join-Path $r ('steamapps\common\' + $folder)
            if (Test-Path -LiteralPath (Join-Path $g $exe)) { return $g }
        } catch { }
    }
    return $null
}

# Our DLL names its own log file. Any other xinput1_3.dll belongs to another mod.
function Is-Ours($path) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    return [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($path)).Contains('BioShockVR.log') -or [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($path), 1, [int]((Get-Item -LiteralPath $path).Length - 1)).Contains('BioShockVR.log')
}

function Hash($path) { return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }

function Install-Mod($dir) {
    $proxy = Join-Path $dir 'xinput1_3.dll'
    $chain = Join-Path $dir 'xinput1_3_chain.dll'
    if ((Test-Path -LiteralPath $proxy) -and -not (Is-Ours $proxy)) {
        if (Test-Path -LiteralPath $chain) { Fail 'the game folder holds an xinput1_3.dll from another mod, and an xinput1_3_chain.dll too. Move one of them away, then run this again.' }
        Rename-Item -LiteralPath $proxy -NewName 'xinput1_3_chain.dll'
        Write-Host 'Another mod''s xinput1_3.dll was found. It is now called xinput1_3_chain.dll and still loads.' -ForegroundColor Yellow
    }
    foreach ($f in Get-ChildItem -LiteralPath $files -File) {
        $to = Join-Path $dir $f.Name
        Copy-Item -LiteralPath $f.FullName -Destination $to -Force
        if ((Hash $f.FullName) -ne (Hash $to)) { Fail "$($f.Name) did not copy correctly." }
        # Files from a downloaded zip carry a "came from the internet" mark, which can stop them loading.
        Unblock-File -LiteralPath $to
    }
    Write-Host ''
    Write-Host "$name is installed." -ForegroundColor Green
    Write-Host 'Start SteamVR or connect Virtual Desktop, then start the game from Steam. VR starts by itself.'
    Write-Host 'Hold both sticks in for half a second, or press Insert, to open the VR settings menu.'

    # The game is a 32-bit program, so it needs the 32-bit entry.
    $runtime = $null
    try { $runtime = (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1').ActiveRuntime } catch { }
    Write-Host ''
    if ($runtime) { Write-Host "32-bit OpenXR runtime: $runtime" }
    else {
        Write-Host 'Note: Windows has no 32-bit OpenXR runtime set, and this game is a 32-bit program.' -ForegroundColor Yellow
        Write-Host 'If SteamVR is installed the mod uses that by itself. Otherwise set your runtime in SteamVR (Settings, OpenXR) or in Virtual Desktop.'
    }
    $sac = $null
    try { $sac = (Get-MpComputerStatus).SmartAppControlState } catch { }
    if ($sac -and $sac -ne 'Off') {
        Write-Host ''
        Write-Host "Warning: Windows Smart App Control is $sac on this PC." -ForegroundColor Yellow
        Write-Host 'It can block mod files that are not signed, and this mod is not signed. If the game stays flat, check this first. See README.txt.'
    }
}

function Uninstall-Mod($dir) {
    $proxy = Join-Path $dir 'xinput1_3.dll'
    $chain = Join-Path $dir 'xinput1_3_chain.dll'
    if (Is-Ours $proxy) { Remove-Item -LiteralPath $proxy -Force }
    if ((Test-Path -LiteralPath $chain) -and -not (Test-Path -LiteralPath $proxy)) {
        Rename-Item -LiteralPath $chain -NewName 'xinput1_3.dll'
        Write-Host 'The other mod''s xinput1_3.dll has its own name back.'
    }
    foreach ($n in @('openxr_loader.dll', 'BioShockVR.ini', 'BioShockVR.log', 'BioShockVR_previous.log')) {
        $p = Join-Path $dir $n
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
    }
    Write-Host ''
    Write-Host "$name is uninstalled. The mod's files and settings are gone." -ForegroundColor Green
    if (Test-Path -LiteralPath (Join-Path $dir 'vrlab_snaps')) { Write-Host 'Your snapshots were kept, in Build\Final\vrlab_snaps in the game folder.' }
    Write-Host 'If you pressed Apply in the game''s graphics options while the mod was installed, check those options once.'
}

if (-not (Test-Path -LiteralPath (Join-Path $files 'xinput1_3.dll'))) { Fail 'the files folder is missing. Unzip everything before running this.' }
if (Get-Process -Name BioshockHD -ErrorAction SilentlyContinue) { Fail 'close the game first, then run this again.' }

$game = $env:BSVR_GAME
if (-not $game) { $game = Find-Game }
if (-not $game) {
    if ($arg) { Fail 'the game folder was not found.' }
    Write-Host 'Could not find BioShock Remastered by itself.'
    $game = Read-Host 'Paste the game folder (in Steam: right click the game, Manage, Browse local files)'
}
$game = $game.Trim('"', ' ')
if (-not (Test-Path -LiteralPath (Join-Path $game $exe))) { Fail "$exe is not in $game" }
Write-Host "Game folder: $game"
$dir = Join-Path $game 'Build\Final'

$choice = $arg
if (-not $choice) {
    Write-Host ''
    Write-Host "  1  Install or update $name"
    Write-Host '  2  Uninstall'
    $pick = Read-Host 'Type 1 or 2 and press Enter'
    if ($pick -eq '1') { $choice = 'install' } elseif ($pick -eq '2') { $choice = 'uninstall' } else { Fail 'nothing done.' }
}
try {
    if ($choice -eq 'install') { Install-Mod $dir } elseif ($choice -eq 'uninstall') { Uninstall-Mod $dir } else { Fail "unknown choice $choice" }
} catch { Fail "Windows refused a step: $($_.Exception.Message)" }
exit 0
