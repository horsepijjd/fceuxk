<#
.SYNOPSIS
Measures Snes9x++'s Kaillera transfers (startup SRAM, runtime savestate) with the real n02 DLL
it ships, two players through kaillera_delay_proxy.py, for comparison with FCEUXK (tests only).

.DESCRIPTION
Never touches the Snes9x++ installation: copies it to <OutDir>\<Tag>\p1 and p2, writes the
generated test ROM (make_snes_test_rom.ps1, 32 KB SRAM) to Roms\ and a different .srm (24 KB
random) to Saves\ for each player, points snes9x.conf at .\Roms (TransferSRAM on, no
automatic movie, no Away/Chat list entries) and n02.ini at -Server with connection type -Conn.
Starts both, loads kvirt (virtual mouse, build_tools.ps1) and drives the n02 windows like
run_kaillera_realdll.ps1: player 1 creates the room with the test ROM, player 2 joins, player 1
starts. After the startup SRAM transfer player 1 saves to slot 0 and loads it, which sends the
.frz to player 2. The window titles are sent as marks to the relay (-MarkHost/-MarkPort), whose
capture (--log) kaillera_capture_report.py turns into times, call and datagram rates.
Snes9x++ titles: "<rom> - Snes9x++ ..." until the startup transfer ends, then
"Snes9x++ 0.1 - Kaillera P<n>"; during a savestate transfer " - Kaillera savestate send|receive N%"
is appended (player 1 from the load, the others from the first data tick).

.EXAMPLE
.\run_snes9xpp_speed.ps1 -Server 172.30.52.147:27950 -Conn 6 -MarkHost 172.30.52.147 -MarkPort 27999 -Tag s9x-100-c6
#>
param(
	[Parameter(Mandatory = $true)][string]$Server,
	[int]$Conn = 1,
	[string]$MarkHost = '',
	[int]$MarkPort = 0,
	[string]$Snes9x = 'C:\Users\john\snes9x++0.1d-x64',
	[string]$Tag = 's9x',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-s9xspeed'),
	[string]$Tools = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll-tools'),
	[int]$StateAfter = 5,
	[int]$Timeout = 600,
	[int]$WramFill = 2048,
	[switch]$Keep   # leave the emulators running (debugging)
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'title_marks.ps1')
$ui = Join-Path $PSScriptRoot 'n02_ui.ps1'
$exeName = 'snes9xpp-x64.exe'
$ID_KAILLERA_CLIENT = 40189
$ID_FILE_SAVE0 = 44000
$ID_FILE_LOAD0 = 44200
if (-not ('FkS9xUser32' -as [type])) {
	Add-Type @"
using System; using System.Runtime.InteropServices;
public static class FkS9xUser32 { [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l); }
"@
}
function Ui($pl, [string]$cmd, [string]$title, [string]$a = '', [string]$b = '', [string]$c = '') { & $ui $cmd $pl.Process.Id $title $a $b $c | Out-Null }
function Wait-UiWindow($pl, [string]$re, [int]$sec = 30) {
	$end = (Get-Date).AddSeconds($sec)
	while ((Get-Date) -lt $end) { if (& $ui list $pl.Process.Id 2>$null | Where-Object { $_ -match "'$re" }) { return $true }; Start-Sleep -Milliseconds 300 }
	return $false
}
function Wait-Title($pl, [string]$re, [int]$sec) {
	$end = (Get-Date).AddSeconds($sec)
	while ((Get-Date) -lt $end) { if ([FkTitleMarks]::Text($pl.Hwnd) -match $re) { return $true }; Start-Sleep -Milliseconds 100 }
	return $false
}
function Mark([string]$t) { if ($MarkPort) { [FkTitleMarks]::Mark($t) } }

$root = Join-Path $OutDir $Tag
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
$suffix = Get-Random -Maximum 9999
$players = @()
foreach ($i in 1, 2) {
	$dir = Join-Path $root "p$i"
	$null = New-Item -ItemType Directory -Force $dir
	Copy-Item (Join-Path $Snes9x '*') $dir -Recurse -Force
	Remove-Item (Join-Path $dir 'Roms\*'), (Join-Path $dir 'Saves\*'), (Join-Path $dir 'Movies\*'), (Join-Path $dir 'kaillera_*cache.txt'), (Join-Path $dir 'n02.log'), (Join-Path $dir 'stdout.txt') -Recurse -Force -ErrorAction SilentlyContinue
	$rom = Join-Path $dir 'Roms\Kaillera Speed.sfc'
	& (Join-Path $PSScriptRoot 'make_snes_test_rom.ps1') -Rom $rom -Srm (Join-Path $dir 'Saves\Kaillera Speed.srm') -Seed $i -WramFill $WramFill | Out-Null
	$conf = Get-Content (Join-Path $dir 'snes9x.conf')
	$conf = $conf -replace '^(Dir:Roms\s*=\s*)\S.*?(\s+#)', '$1.\Roms$2' -replace '^(Rom:RecentGame\d+\s*=).*$', '$1 ' `
		-replace '^(TransferSRAM\s*=\s*)\S+', '${1}ON' -replace '^(AutoRecordMovie\s*=\s*)\S+', '${1}OFF' `
		-replace '^(CaseSensitiveGameList\s*=\s*)\S+', '${1}ON' -replace '^(DisableStateTransfer\s*=\s*)\S+', '${1}OFF'
	Set-Content -Encoding ASCII (Join-Path $dir 'snes9x.conf') $conf
	$nick = "S$i-$suffix"
	# n02 reads n02.ini from the current directory, which Snes9x sets to the ROM folder.
	foreach ($iniDir in $dir, (Join-Path $dir 'Roms')) {
	Set-Content -Encoding ASCII -Path (Join-Path $iniDir 'n02.ini') -Value @('[license]', 'accepted=1', '[kaillera]', "ip=$Server", "connection=$Conn",
		'servers_ip_count=1', "servers_ip0=$Server", 'servers_name_count=1', 'servers_name0=Speed Test', "nick=$nick", '[transport]', 'active=n02.kaillera')
	}
	$players += @{ Dir = $dir; Rom = $rom; Nick = $nick }
}
if ($MarkPort) { [FkTitleMarks]::Start($MarkHost, $MarkPort) }
Mark "begin $Tag snes9x++ conn $Conn"
Start-Sleep -Milliseconds 100
Mark "begin $Tag snes9x++ conn $Conn"   # a repeat in case the first datagram is lost
try {
	foreach ($pl in $players) {
		$pl.Process = Start-Process -PassThru -WorkingDirectory $pl.Dir (Join-Path $pl.Dir $exeName) -ArgumentList "`"$($pl.Rom)`""
		$end = (Get-Date).AddSeconds(20)
		while ($pl.Process.MainWindowHandle -eq [IntPtr]::Zero -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 200; $pl.Process.Refresh() }
		& (Join-Path $Tools 'kinject64.exe') $pl.Process.Id (Join-Path $Tools 'kvirt64.dll') | Out-Null
		$pl.Hwnd = $pl.Process.MainWindowHandle
		if ($MarkPort) { [FkTitleMarks]::Watch($pl.Hwnd, "p$($players.IndexOf($pl) + 1)") }
	}
	Start-Sleep 2
	foreach ($pl in $players) {
		[void][FkS9xUser32]::PostMessage($pl.Hwnd, 0x0111, [IntPtr]$ID_KAILLERA_CLIENT, [IntPtr]::Zero)
		if (Wait-UiWindow $pl 'License' 8) { Start-Sleep -Milliseconds 600; Ui $pl click 'License' 422 326 }
		if (-not (Wait-UiWindow $pl 'n02.kaillera' 20)) { throw "$($pl.Nick): no n02 window" }
		Start-Sleep -Milliseconds 600
		Ui $pl click 'n02.kaillera' 364 118   # connect
		if (-not (Wait-UiWindow $pl 'Connected' 20)) { throw "$($pl.Nick): not connected to $Server" }
		Start-Sleep 1
	}
	$p1 = $players[0]; $p2 = $players[1]
	Ui $p1 click 'Connected' 501 385   # new game: n02 creates it at once when the list has one game
	if (Wait-UiWindow $p1 'Select game' 4) { Start-Sleep -Milliseconds 500; Ui $p1 click 'Select game' 486 398 }   # Ok: the only game
	Start-Sleep 2
	Ui $p2 click 'Connected' 100 437 double   # join the first room
	Start-Sleep 4
	Mark 'start-click'
	Ui $p1 click 'Connected' 449 380   # start
	$t0 = Get-Date
	$ok = (Wait-Title $p1 'Kaillera P1' $Timeout) -and (Wait-Title $p2 'Kaillera P2' $Timeout)
	"$Tag startup: $(if ($ok) { 'done' } else { 'TIMEOUT' }) after $([int]((Get-Date) - $t0).TotalSeconds) s (script clock)"
	if ($ok) {
		Start-Sleep $StateAfter
		Mark 'save-state'
		[void][FkS9xUser32]::PostMessage($p1.Hwnd, 0x0111, [IntPtr]$ID_FILE_SAVE0, [IntPtr]::Zero)
		Start-Sleep 2
		$frz = Get-ChildItem (Join-Path $p1.Dir 'Saves') -Filter '*.000' -ErrorAction SilentlyContinue | Select-Object -First 1
		"$Tag state file: $(if ($frz) { "$($frz.Name) $($frz.Length) bytes" } else { 'none' })"
		Mark 'load-state'
		[void][FkS9xUser32]::PostMessage($p1.Hwnd, 0x0111, [IntPtr]$ID_FILE_LOAD0, [IntPtr]::Zero)
		$t1 = Get-Date
		$seen = Wait-Title $p1 'savestate send' 10
		$done = $seen -and (Wait-Title $p1 'Kaillera P1$' $Timeout) -and (Wait-Title $p2 'Kaillera P2$' $Timeout)
		"$Tag state: $(if ($done) { 'done' } elseif ($seen) { 'TIMEOUT' } else { 'NOT STARTED' }) after $([int]((Get-Date) - $t1).TotalSeconds) s (script clock)"
		Start-Sleep 2
	}
	Mark "end $Tag"
	$srm = Get-ChildItem (Join-Path $p1.Dir 'Saves') -Filter '*.srm' | Select-Object -First 1
	"$Tag srm $($srm.Length) bytes"
} finally {
	Start-Sleep -Milliseconds 300
	if ($MarkPort) { [FkTitleMarks]::Stop() }
	foreach ($pl in $players) { if (-not $Keep -and $pl.Process -and -not $pl.Process.HasExited) { $pl.Process.Kill(); [void]$pl.Process.WaitForExit(5000) } }
	foreach ($l in [FkTitleMarks]::Seen) { "mark $l" }
	[FkTitleMarks]::Seen.Clear()
}
