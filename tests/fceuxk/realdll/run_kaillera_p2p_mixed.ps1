<#
.SYNOPSIS
n02 peer-to-peer game between Win32 FCEUXK with the REAL n02 v0.18 kailleraclient.dll and Qt
FCEUXK (native client, WSL), with either side hosting.

.DESCRIPTION
-QtRole host: Qt FCEUXK hosts on -Port (player 1, loads a savestate at frame 300); the Win32
player connects to the WSL address. -QtRole join: the Win32 player hosts on -Port (player 1,
selects the game, loads a savestate); Qt FCEUXK connects to the Windows address seen from WSL.
Both players chat. Checks: startup and savestate synchronization, per-frame RAM+battery CRCs,
movie authors, the "kaillera server" comment (p2p labels), chat lines as subtitles, the
guest's .sav untouched, the Win32 FCEUXK exits by itself. Needs build_tools.ps1 and a Qt build.
With -QtRole join, Windows Firewall must let UDP from WSL reach the test fceux64.exe: its rule is
per exe path (the first run shows the prompt; an unanswered prompt leaves a Block rule and the
Qt guest times out). Use a -Tag whose path is allowed, or allow it when asked.

.EXAMPLE
.\run_kaillera_p2p_mixed.ps1 -QtRole host -QtExe /home/john/fceux-g1b
.\run_kaillera_p2p_mixed.ps1 -QtRole join -QtExe /home/john/fceux-g1b
#>
param(
	[ValidateSet('host', 'join')][string]$QtRole = 'host',
	[string]$Arch = 'x64',
	[int]$Port = 27986,
	[Parameter(Mandatory = $true)][string]$QtExe,
	[string]$QtEnv = '[ -f ~/fkdeps/env.sh ] && . ~/fkdeps/env.sh;',
	[string]$Tag = '',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll'),
	[string]$Tools = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll-tools'),
	[int]$StateAfter = 5,
	[int]$Timeout = 300
)
$ErrorActionPreference = 'Stop'
if (-not $Tag) { $Tag = "p2pmix-qt$QtRole-$Arch" }
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
. (Join-Path $PSScriptRoot '..\kaillera_common.ps1')
$ui = Join-Path $PSScriptRoot 'n02_ui.ps1'
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }
function Ui([string]$cmd, [string]$title, [string]$a = '', [string]$b = '', [string]$c = '') { & $ui $cmd $win.Process.Id $title $a $b $c | Out-Null }
function Wait-UiWindow([string]$re, [int]$sec = 30) {
	$end = (Get-Date).AddSeconds($sec)
	while ((Get-Date) -lt $end) { if (& $ui list $win.Process.Id 2>$null | Where-Object { $_ -match "'$re" }) { return $true }; Start-Sleep -Milliseconds 300 }
	return $false
}
function To-Wsl([string]$p) { (wsl -e wslpath -a ($p -replace '\\', '/')).Trim() }
function New-BigRom { $rom = New-KailleraTestRom 7; $rom[7] = 0x08; $rom[10] = 0x90; return ,$rom }
function New-BigSav([int]$i) {
	$out = New-Object byte[] 32768
	$x = [uint64](($i * [uint64]2654435761 + 12345) % 4294967296)
	for ($k = 0; $k -lt 24576; $k++) { $x = ($x * 1664525 + 1013904223) % 4294967296; $out[$k] = [byte]($x -shr 24) }
	return ,$out
}

$wslIp = ((wsl -e bash -c "ip -4 -o addr show eth0 | awk '{print `$4}' | cut -d/ -f1") | Select-Object -Last 1).Trim()
$winIp = ((wsl -e bash -c "ip route | awk '/^default/ {print `$3}'") | Select-Object -Last 1).Trim()
$root = Join-Path $OutDir $Tag
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
$suffix = Get-Random -Maximum 9999
$winNo = if ($QtRole -eq 'host') { 2 } else { 1 }
$qtNo = 3 - $winNo
$bits = if ($Arch -eq 'x64') { '64' } else { '32' }
$exe = if ($Arch -eq 'x64') { Join-Path $repo 'vc\x64\Release\fceux64.exe' } else { Join-Path $repo 'output\fceux.exe' }
$dir = Join-Path $root "p$winNo"
$testExe = New-KailleraTestDir $exe $dir
Copy-Item (Join-Path $repo "kaillera\$Arch\kailleraclient.dll") $dir -Force
Copy-Item (Join-Path $Tools "kvirt$bits.dll") $dir -Force
$rom = Join-Path $dir 'roms\Kaillera Test.nes'
[IO.File]::WriteAllBytes($rom, (New-BigRom))
$sav = New-BigSav $winNo
[IO.File]::WriteAllBytes((Join-Path $dir 'sav\Kaillera Test.sav'), $sav)
$winNick = "W$winNo$Arch-$suffix"; $qtNick = "Q$qtNo-$suffix"
$peer = "${wslIp}:$Port"
Set-Content -Encoding ASCII -Path (Join-Path $dir 'n02.ini') -Value @('[license]', 'accepted=1', '[kaillera]', 'ip=127.0.0.1:27888', 'connection=1',
	'servers_ip_count=0', 'servers_name_count=0', "nick=$winNick", '[transport]', 'active=n02.p2p', '[p2p]', "nick=$winNick", "ip=$peer", "port=$Port", 'ips_count=0', 'names_count=0')
$win = @{ Dir = $dir; Trace = (Join-Path $dir 'trace.txt'); Nick = $winNick; Sav = $sav }

# Qt player (WSL)
$wd = "/tmp/fceuxk-realdll-$Tag-q"
wsl -e bash -c "rm -rf $wd $wd.log"
$py = To-Wsl (Join-Path $PSScriptRoot 'qt_player.py')
function Start-Qt {
	$qtArgs = if ($QtRole -eq 'host') { "host $qtNick 1 1500 $Port '600:hello from qt' 300 2 1" } else { "join $qtNick 1 1800 $Port '600:hello from qt' -1 2 2 $winIp" }
	$parts = $qtArgs -split ' ', 2
	$cmd = "$QtEnv unset WAYLAND_DISPLAY; xvfb-run -a -s '-screen 0 1200x900x24' python3 $py $QtExe $wd $($parts[0]) $($parts[1]) > $wd.log 2>&1"
	Start-Process -WindowStyle Hidden -FilePath wsl.exe -ArgumentList '-e', 'bash', '-c', ('"' + $cmd + '"') | Out-Null
}
if ($QtRole -eq 'host') {
	Start-Qt
	# wait until the Qt host listens on its UDP port
	$end = (Get-Date).AddSeconds(90)
	while ((Get-Date) -lt $end -and -not ((wsl -e bash -c "ss -uln | grep -c ': '") | Select-Object -Last 1 | Where-Object { [int]$_ -gt 0 })) { Start-Sleep 1 }
	Start-Sleep 2
}

$env:FCEUXK_KAILLERA_TIMING = Join-Path $dir 'timing.txt'; $env:FCEUXK_KAILLERA_TRACE = $win.Trace; $env:FCEUXK_KAILLERA_TEST_INPUT = '15838'
try { $win.Process = Start-Fceuxk $testExe $rom $dir }
finally { Remove-Item Env:FCEUXK_KAILLERA_TRACE, Env:FCEUXK_KAILLERA_TEST_INPUT, Env:FCEUXK_KAILLERA_TIMING -ErrorAction SilentlyContinue }
& (Join-Path $Tools "kinject$bits.exe") $win.Process.Id (Join-Path $dir "kvirt$bits.dll") | Out-Host
Start-Sleep 2
[void][FkKUser32]::PostMessage($win.Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_KAILLERA, [IntPtr]::Zero)
if (Wait-UiWindow 'License' 20) { Start-Sleep -Milliseconds 600; Ui click 'License' 422 326 }
Check (Wait-UiWindow 'n02.p2p' 20) 'Win32 client in peer-to-peer mode'
Start-Sleep 1
$room = '^(P2P|Connected to|Kaillera Test)'
if ($QtRole -eq 'host') {
	$ok = $false
	for ($try = 0; $try -lt 3 -and -not $ok; $try++) {
		Ui click 'n02.p2p' 422 118   # Connect to [p2p] ip=
		$ok = Wait-UiWindow '(Connected to|Kaillera Test)' 20
	}
	Check $ok "Win32 guest connected to the Qt host $peer"
	Start-Sleep 3
	Ui click $room 404 46   # ready
} else {
	Ui click 'n02.p2p' 514 118   # Host on [p2p] port=
	Check (Wait-UiWindow '(P2P|Connected to)' 15) "Win32 host listening on UDP $Port"
	Start-Qt
	Check (Wait-UiWindow 'Connected to' 60) "Qt guest connected to the Win32 host ${winIp}:$Port"
	Start-Sleep 2
	Ui click $room 480 118   # select game
	if (Wait-UiWindow 'Select game' 10) { Start-Sleep -Milliseconds 500; Ui click 'Select game' 486 398 }
	Start-Sleep 3
	Ui click $room 404 46   # ready (the Qt guest is ready by itself)
}
$t0 = Get-Date
$started = Wait-File $win.Trace '(?m)^P ' $Timeout
Check $started "${Tag}: startup synchronization finished on the Win32 player ($([int]((Get-Date) - $t0).TotalSeconds) s)"
if ($started) {
	if ($QtRole -eq 'join') {
		Start-Sleep $StateAfter
		[void][FkKUser32]::PostMessage($win.Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$MENU_SAVESTATE, [IntPtr]::Zero)
		Start-Sleep 1
		[void][FkKUser32]::PostMessage($win.Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$MENU_LOADSTATE, [IntPtr]::Zero)
	}
	$t1 = Get-Date
	Check (Wait-File $win.Trace '(?ms)^P .*^S .*^P ' $Timeout) "${Tag}: player 1's savestate synchronized on the Win32 player ($([int]((Get-Date) - $t1).TotalSeconds) s)"
	Start-Sleep 2
	$h = $win.Process.MainWindowHandle
	[void][FkKUser32]::PostMessage($h, $WM_COMMAND, [IntPtr]$ID_FK_SEND_CHAT, [IntPtr]::Zero)
	Start-Sleep -Milliseconds 400
	foreach ($ch in [char[]]'hello from win') { [void][FkKUser32]::PostMessage($h, $WM_CHAR, [IntPtr][int]$ch, [IntPtr]0x00010001) }
	[void][FkKUser32]::PostMessage($h, $WM_KEYDOWN, [IntPtr]0x0D, [IntPtr]0x001C0001)
	Start-Sleep 4
	& (Join-Path $PSScriptRoot 'window_shot.ps1') $win.Process.Id $room (Join-Path $root 'n02-p2p-room.png') | Out-Null
	$end = (Get-Date).AddSeconds(120)
	while ((Get-Date) -lt $end -and [int]((wsl -e bash -c "pgrep -f '[f]ceuxk-realdll-$Tag-q' | wc -l") | Select-Object -Last 1) -gt 0) { Start-Sleep 2 }
	[void][FkKUser32]::PostMessage($h, $WM_COMMAND, [IntPtr]$ID_FK_DISCONNECT, [IntPtr]::Zero)
	Start-Sleep 2
}
$tc = Get-Date
[void][FkKUser32]::PostMessage($win.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
$exited = $win.Process.WaitForExit(40000)
if (-not $exited) { $win.Process.Kill() }
Check $exited "${Tag}: Win32 FCEUXK closed by itself ($([int]((Get-Date) - $tc).TotalSeconds) s)"
wsl -e bash -c "for p in `$(pgrep -f '[f]ceux'); do [ x`$(readlink /proc/`$p/cwd 2>/dev/null) = x$wd ] && kill `$p; done; true"
$qd = Join-Path $root "p$qtNo"
$null = New-Item -ItemType Directory -Force $qd
wsl -e bash -c "cp -r $wd/trace.txt $wd/timing.txt $wd/movies $wd/stdout.log $(To-Wsl $qd)/ 2>/dev/null"
foreach ($d in $qd, $dir) { if (Test-Path "$d\timing.txt") { Get-Content "$d\timing.txt" | ForEach-Object { "RESULT $Tag $(Split-Path $d -Leaf) $_" } } }
if (-not $started) { wsl -e bash -c "tail -n 20 $wd.log $wd/stdout.log 2>/dev/null"; "FAILED ($fails)"; exit 1 }
function Read-T([string]$p) {
	$fr = @{}; $mk = @()
	if (Test-Path $p) { foreach ($l in [IO.File]::ReadAllLines($p)) { $f = $l.Split(' '); if ($f[0] -eq 'F') { $fr[[int]$f[1]] = $f[2] } else { $mk += "$($f[0])$($f[1])" } } }
	@{ F = $fr; M = $mk }
}
$a = Read-T (Join-Path $qd 'trace.txt'); $b = Read-T $win.Trace
"$Tag marks: qt $($a.M -join ' ') | win $($b.M -join ' ')"
$ma = @($a.M | Where-Object { $_ -notlike 'E*' }); $mb = @($b.M | Where-Object { $_ -notlike 'E*' })
$n = [Math]::Min($ma.Count, $mb.Count)
Check ($n -ge 4 -and ($ma[0..($n - 1)] -join ' ') -eq ($mb[0..($n - 1)] -join ' ')) "${Tag}: startup and transfer at the same frames on both players"
$tAt = $ma | Where-Object { $_ -like 'S*' } | ForEach-Object { [int]$_.Substring(1) } | Where-Object { $_ -gt 0 } | Select-Object -First 1
$cmp = 0; $bad = 0
foreach ($f in $a.F.Keys) { $v = $b.F[$f]; if (-not $v) { continue }; $cmp++; if ($v -ne $a.F[$f] -and -not ($tAt -and $f -ge $tAt - 40 -and $f -le $tAt + 2)) { $bad++ } }
"${Tag}: $cmp frame comparisons, $bad differences outside the transfer"
Check ($cmp -gt 300 -and $bad -eq 0) "${Tag}: RAM and battery identical on both players for every frame"
$authors = if ($QtRole -eq 'host') { "$qtNick, $winNick" } else { "$winNick, $qtNick" }
$qtLabel = if ($QtRole -eq 'host') { "p2p UDP port $Port" } else { "p2p ${winIp}:$Port" }
$winLabel = if ($QtRole -eq 'host') { "p2p $peer" } else { "p2p UDP port $Port" }
foreach ($x in @(@{ D = $qd; L = $qtLabel; N = 'Qt' }, @{ D = $dir; L = $winLabel; N = 'Win32' })) {
	$movies = @(Get-ChildItem -Recurse -Path $x.D -Filter '*kaillera*.fm2' -ErrorAction SilentlyContinue | Sort-Object Name)
	$text = ($movies | ForEach-Object { Get-Content -Raw -LiteralPath $_.FullName }) -join "`n"
	Check ($movies.Count -ge 2) "$Tag $($x.N): $($movies.Count) movie segments"
	Check ($text -match "(?m)^comment author $([regex]::Escape($authors))\r?$") "$Tag $($x.N): movie authors '$authors'"
	Check ($text -match "(?m)^comment kaillera server $([regex]::Escape($x.L))\r?$") "$Tag $($x.N): movie server comment '$($x.L)'"
	Check ($text -match "(?m)^subtitle \d+ $([regex]::Escape($winNick)): hello from win\r?$" -and $text -match "(?m)^subtitle \d+ $([regex]::Escape($qtNick)): hello from qt\r?$") "$Tag $($x.N): both chat lines as subtitles"
}
if ($QtRole -eq 'host') {
	$now = [IO.File]::ReadAllBytes((Join-Path $dir 'sav\Kaillera Test.sav'))
	Check ([Linq.Enumerable]::SequenceEqual([byte[]]$now, [byte[]]$sav)) "$Tag Win32 guest: own .sav untouched"
}
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED' }
