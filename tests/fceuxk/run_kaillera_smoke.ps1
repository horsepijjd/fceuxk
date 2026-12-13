<#
.SYNOPSIS
Win32 Kaillera smoke test with the real kailleraclient.dll (n02) next to the executable.

.DESCRIPTION
1. Netplay > Kaillera... with FCEUXK_KAILLERA_SMOKE set: FCEUXK loads the DLL, calls
   kailleraGetVersion, kailleraInit and kailleraSetInfos with the game list built from the ROM
   catalog, writes a report and unloads the DLL without opening the client window.
2. The same with the client window: it opens and FCEUXK closes it after two seconds (the code
   path of a deferred exit).
3. The client window is open and the main window gets WM_CLOSE: the exit waits for the client
   window, closes it and FCEUXK exits.
Uses an isolated copy of the executable. No network access is needed (the window is closed
before anything is selected). Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-kaillera-smoke')
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'kaillera_common.ps1')
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }

$Exe = (Resolve-Path $Exe).Path
if (-not (Test-Path (Join-Path (Split-Path $Exe) 'kailleraclient.dll'))) { throw 'kailleraclient.dll is not next to the executable (the build copies it from kaillera\).' }
$testExe = New-KailleraTestDir $Exe $OutDir
$game = Join-Path $OutDir 'roms\Smoke Game.nes'
[IO.File]::WriteAllBytes($game, (New-KailleraTestRom 1))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'roms\sub\Second Game.nes'), (New-KailleraTestRom 2))
$loose = Join-Path $OutDir 'Loaded Elsewhere.nes'
[IO.File]::WriteAllBytes($loose, (New-KailleraTestRom 3))
# n02 configuration beside the executable: nickname, last server and the license already accepted.
Set-Content -Encoding ASCII -Path (Join-Path $OutDir 'n02.ini') -Value @(
	'[license]', 'accepted=1', '[kaillera]', 'ip=127.0.0.1:27888', 'connection=1', 'servers_ip_count=0', 'servers_name_count=0', 'nick=SmokeNick')
$cfg = Join-Path $OutDir 'fceux.cfg'

function Run-Client([string]$dialogMode, [int]$seconds) {
	$report = Join-Path $OutDir "report-$dialogMode.txt"
	Remove-Item $report -ErrorAction SilentlyContinue
	$env:FCEUXK_KAILLERA_SMOKE = $report
	$env:FCEUXK_KAILLERA_SMOKE_DIALOG = $dialogMode
	try { $p = Start-Fceuxk $testExe $loose $OutDir } finally { Remove-Item Env:FCEUXK_KAILLERA_SMOKE, Env:FCEUXK_KAILLERA_SMOKE_DIALOG -ErrorAction SilentlyContinue }
	Start-Sleep -Seconds 2
	[void][FkKUser32]::PostMessage($p.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_KAILLERA, [IntPtr]::Zero)
	return @{ Process = $p; Report = $report }
}

# 1. DLL API without the window.
$r = Run-Client '0' 20
$ok = Wait-File $r.Report 'client closed' 60
Check $ok 'report written after kailleraSetInfos'
if ($ok) {
	$text = Get-Content -Raw $r.Report
	Write-Host $text
	$version = if ($text -match '(?m)^version: (.*)$') { $Matches[1].Trim() } else { '' }
	Check ($version.Length -gt 0) "kailleraGetVersion returned '$version'"
	Check ($text -match '(?m)^app: FCEUXK 0\.1\r?$') 'appName is FCEUXK 0.1'
	Check ($text -match '(?m)^game: Smoke Game \[[0-9A-F]{8}\]\r?$') 'ROM folder game listed as "name [CRC32]"'
	Check ($text -match '(?m)^game: Second Game \[[0-9A-F]{8}\]\r?$') 'game in a subfolder listed'
	Check ($text -match '(?m)^game: Loaded Elsewhere \[[0-9A-F]{8}\]\r?$') 'loaded ROM outside the ROM folder listed'
	Check ($text -match '(?m)^game: \*Chat \(not game\)\r?$') 'chat room entry listed'
	Check ($text -match '(?m)^games: 5\r?$') 'game count 5 (3 ROMs, 2 lobby entries)'
	Check ($text -match '(?m)^server label: 127\.0\.0\.1:27888\r?$') 'server label from n02.ini ip='
}
[void][FkKUser32]::PostMessage($r.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
Check ($r.Process.WaitForExit(20000)) 'FCEUXK exits after the list-only run'
if (-not $r.Process.HasExited) { $r.Process.Kill() }
Check ((Test-Path $cfg) -and ((Get-Content -Raw $cfg) -match 'fkKailleraStateTransfer\s+\S*1')) 'fkKailleraStateTransfer saved in fceux.cfg'

# 2. Client window opened and closed by FCEUXK after two seconds.
$r = Run-Client '1' 30
$opened = $false
$end = [DateTime]::Now.AddSeconds(15)
while (-not $opened -and [DateTime]::Now -lt $end) {
	Start-Sleep -Milliseconds 300
	$wins = Get-ProcessWindows $r.Process.Id | Where-Object { $_ -ne $r.Process.MainWindowHandle }
	if ($wins) { $opened = $true; "client windows: " + (($wins | ForEach-Object { "'" + (Get-WindowTitle $_) + "'" }) -join ', ') }
}
Check $opened 'kailleraSelectServerDialog opened a window'
$ok = Wait-File $r.Report 'client closed' 30
Check $ok 'client window closed by FCEUXK (WM_CLOSE to the DLL''s windows)'
if (Test-Path $r.Report) { Get-Content $r.Report | Select-String 'enabled' | ForEach-Object { $_.Line } }
if ($ok) {
	[void][FkKUser32]::PostMessage($r.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	Check ($r.Process.WaitForExit(20000)) 'FCEUXK exits after the client window closed'
}
if (-not $r.Process.HasExited) { $r.Process.Kill() }

# 3. Exit while the client window is open.
$r = Run-Client '2' 30
Start-Sleep -Seconds 4
[void][FkKUser32]::PostMessage($r.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
Check ($r.Process.WaitForExit(30000)) 'exit with the client window open closes it and exits'
Check (Wait-File $r.Report 'client closed' 1) 'client window was closed before the exit'
if (-not $r.Process.HasExited) { $r.Process.Kill() }

if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED'; exit 0 }
