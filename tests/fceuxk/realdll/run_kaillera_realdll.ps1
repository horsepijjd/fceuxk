<#
.SYNOPSIS
Win32 FCEUXK Kaillera games with the REAL n02 v0.18 kailleraclient.dll (kaillera\x64, kaillera\x86)
against a real Kaillera server, optionally with Qt FCEUXK players (native n02) from WSL.

.DESCRIPTION
Drives n02's JUCE windows without the real mouse or focus: kvirt.dll (build_tools.ps1) is loaded
into every FCEUXK and gives kailleraclient.dll a virtual cursor; n02_ui.ps1 posts the clicks.
Window positions are n02 v0.18's defaults. Player 1 (first Win32 player) creates the room (or hosts
the peer-to-peer game), starts it, saves and loads a state; the last Win32 player chats; Qt players
join the room through FCEUXK_KAILLERA_AUTO, chat and leave at frame 1800. Uses the 32 KB-battery
test ROM of kaillera_speed_e2e.py (24-27 KB startup and savestate).
Checks: startup and savestate synchronization, per-frame RAM+battery CRCs identical on every
player (Win32 and Qt) outside the transfer, same marks, movie authors and "kaillera server"
comment, chat lines as subtitles, guests' .sav untouched, every FCEUXK exits.
Prints "RESULT <tag> <nick> startup|state <ticks> <seconds> <bytes>" (FCEUXK_KAILLERA_TIMING).

.EXAMPLE
# EmuLinker-K in WSL on port 27889 (Windows reaches WSL at its eth0 address):
.\build_tools.ps1
.\run_kaillera_realdll.ps1 -Server 172.30.52.147:27889 -Archs x64,x86
.\run_kaillera_realdll.ps1 -Server 172.30.52.147:27889 -Archs x64 -Qt 1 -QtExe ~/fkbuild/src/fceux -QtPort 27889
.\run_kaillera_realdll.ps1 -Archs x64,x86 -P2P
#>
param(
	[string]$Server = '127.0.0.1:27888',
	[string[]]$Archs = @('x64', 'x86'),
	[int]$Conn = 1,
	[int]$Qt = 0,
	[string]$QtExe = '',
	[int]$QtPort = 27888,
	# bash commands run before the Qt players: the default loads ~/fkdeps/env.sh (Qt and the
	# libraries of a Qt build outside the system paths) when it exists
	[string]$QtEnv = '[ -f ~/fkdeps/env.sh ] && . ~/fkdeps/env.sh;',
	[switch]$P2P,
	[string]$PeerAddr = '127.0.0.1:27886',
	[string]$Tag = 'realdll',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll'),
	[string]$Tools = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll-tools'),
	[string]$ServerName = 'Kaillera Test Server',
	[int]$StateAfter = 5,
	[int]$Timeout = 400,
	# kaillera_delay_proxy.py --mark-port: window titles and "begin <tag> fceuxk conn <n>" are sent
	# there as marks (kaillera_capture_report.py)
	[string]$MarkHost = '',
	[int]$MarkPort = 0
)
$ErrorActionPreference = 'Stop'
$Archs = @($Archs | ForEach-Object { $_ -split ',' } | Where-Object { $_ })   # powershell -File passes "x64,x86" as one string
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
. (Join-Path $PSScriptRoot '..\kaillera_common.ps1')
$ui = Join-Path $PSScriptRoot 'n02_ui.ps1'
. (Join-Path $PSScriptRoot 'title_marks.ps1')
if ($MarkPort) { [FkTitleMarks]::Start($MarkHost, $MarkPort); [FkTitleMarks]::Mark("begin $Tag fceuxk conn $Conn"); Start-Sleep -Milliseconds 100; [FkTitleMarks]::Mark("begin $Tag fceuxk conn $Conn") }
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }

function New-BigRom { $rom = New-KailleraTestRom 7; $rom[7] = 0x08; $rom[10] = 0x90; return ,$rom }   # kaillera_speed_e2e.py big_rom()
function New-BigSav([int]$i) {
	$out = New-Object byte[] 32768
	$x = [uint64](($i * [uint64]2654435761 + 12345) % 4294967296)
	for ($k = 0; $k -lt 24576; $k++) { $x = ($x * 1664525 + 1013904223) % 4294967296; $out[$k] = [byte]($x -shr 24) }
	return ,$out
}
function Ui($pl, [string]$cmd, [string]$title, [string]$a = '', [string]$b = '', [string]$c = '') { & $ui $cmd $pl.Process.Id $title $a $b $c | Out-Null }
function Wait-UiWindow($pl, [string]$re, [int]$sec = 30) {
	$end = (Get-Date).AddSeconds($sec)
	while ((Get-Date) -lt $end) { if (& $ui list $pl.Process.Id 2>$null | Where-Object { $_ -match "'$re" }) { return $true }; Start-Sleep -Milliseconds 300 }
	return $false
}
function To-Wsl([string]$p) { (wsl -e wslpath -a ($p -replace '\\', '/')).Trim() }

$root = Join-Path $OutDir $Tag
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
$suffix = Get-Random -Maximum 9999
$players = @()
for ($i = 1; $i -le $Archs.Count; $i++) {
	$a = $Archs[$i - 1]
	$bits = if ($a -eq 'x64') { '64' } else { '32' }
	$exe = if ($a -eq 'x64') { Join-Path $repo 'vc\x64\Release\fceux64.exe' } else { Join-Path $repo 'output\fceux.exe' }
	$dir = Join-Path $root "p$i"
	$testExe = New-KailleraTestDir $exe $dir
	Copy-Item (Join-Path $repo "kaillera\$a\kailleraclient.dll") $dir -Force
	Copy-Item (Join-Path $Tools "kvirt$bits.dll") $dir -Force
	$rom = Join-Path $dir 'roms\Kaillera Test.nes'
	[IO.File]::WriteAllBytes($rom, (New-BigRom))
	$sav = New-BigSav $i
	[IO.File]::WriteAllBytes((Join-Path $dir 'sav\Kaillera Test.sav'), $sav)
	$nick = "W$i$a-$suffix"
	Set-Content -Encoding ASCII -Path (Join-Path $dir 'n02.ini') -Value @('[license]', 'accepted=1', '[kaillera]', "ip=$Server", "connection=$Conn",
		'servers_ip_count=1', "servers_ip0=$Server", 'servers_name_count=1', "servers_name0=$ServerName", "nick=$nick",
		'[transport]', $(if ($P2P) { 'active=n02.p2p' } else { 'active=n02.kaillera' }), '[p2p]', "nick=$nick", "ip=$PeerAddr", 'port=27886', 'ips_count=0', 'names_count=0')
	$label = if (-not $P2P) { "$ServerName ($Server)" } elseif ($i -eq 1) { 'p2p UDP port 27886' } else { "p2p $PeerAddr" }
	$players += @{ Exe = $testExe; Rom = $rom; Dir = $dir; Sav = $sav; Bits = $bits; Nick = $nick; Trace = (Join-Path $dir 'trace.txt'); Label = $label }
}
foreach ($pl in $players) {
	$env:FCEUXK_KAILLERA_TIMING = Join-Path $pl.Dir 'timing.txt'; $env:FCEUXK_KAILLERA_TRACE = $pl.Trace
	$env:FCEUXK_KAILLERA_TEST_INPUT = "$(7919 * ($players.IndexOf($pl) + 1))"
	try { $pl.Process = Start-Fceuxk $pl.Exe $pl.Rom $pl.Dir }
	finally { Remove-Item Env:FCEUXK_KAILLERA_TRACE, Env:FCEUXK_KAILLERA_TEST_INPUT, Env:FCEUXK_KAILLERA_TIMING -ErrorAction SilentlyContinue }
	& (Join-Path $Tools "kinject$($pl.Bits).exe") $pl.Process.Id (Join-Path $pl.Dir "kvirt$($pl.Bits).dll") | Out-Host
	if ($MarkPort) { [FkTitleMarks]::Watch($pl.Process.MainWindowHandle, "p$($players.IndexOf($pl) + 1)") }
}
Start-Sleep 2
$p1 = $players[0]
$room = if ($P2P) { '^(P2P|Connected to|Kaillera Test)' } else { 'Connected' }
foreach ($pl in $players) {
	[void][FkKUser32]::PostMessage($pl.Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_KAILLERA, [IntPtr]::Zero)
	if (Wait-UiWindow $pl 'License' 20) { Start-Sleep -Milliseconds 600; Ui $pl click 'License' 422 326 }   # Accept
	$main = if ($P2P) { 'n02.p2p' } else { 'n02.kaillera' }
	if (-not (Wait-UiWindow $pl $main 20)) { Check $false "$($pl.Nick): n02 window"; continue }
	Start-Sleep -Milliseconds 600
	if ($P2P) {
		Ui $pl click $main $(if ($pl -eq $p1) { 514 } else { 422 }) 118   # Host / Connect
		Check (Wait-UiWindow $pl '(P2P|Connected to)' 15) "$($pl.Nick): peer-to-peer window"
	} else {
		Ui $pl click $main 364 118   # connect
		Check (Wait-UiWindow $pl 'Connected' 20) "$($pl.Nick): connected to $Server"
	}
	Start-Sleep 1
}
if ($P2P) {
	Start-Sleep 3
	Ui $p1 click $room 480 118   # select game
	if (Wait-UiWindow $p1 'Select game' 10) { Start-Sleep -Milliseconds 500; Ui $p1 click 'Select game' 486 398 }   # Ok
	Start-Sleep 2
	foreach ($pl in $players) { Ui $pl click $room 404 46; Start-Sleep 1 }   # ready
} else {
	Ui $p1 click 'Connected' 501 385   # new game
	if (Wait-UiWindow $p1 'Select game' 10) { Start-Sleep -Milliseconds 500; Ui $p1 click 'Select game' 486 398 }
	Start-Sleep 2
	for ($k = 1; $k -lt $players.Count; $k++) { Ui $players[$k] click 'Connected' 100 437 double; Start-Sleep 2 }   # join the first room
}
$qtDirs = @()
for ($q = 1; $q -le $Qt; $q++) {
	$wd = "/tmp/fceuxk-realdll-$Tag-q$q"
	wsl -e bash -c "rm -rf $wd"
	$chat = if ($q -eq $Qt) { "'300:hello from qt$q'" } else { "''" }
	$py = To-Wsl (Join-Path $PSScriptRoot 'qt_player.py')
	$cmd = "$QtEnv unset WAYLAND_DISPLAY; xvfb-run -a -s '-screen 0 1200x900x24' python3 $py $QtExe $wd server-join Q$q-$suffix $Conn 1800 $QtPort $chat -1 2 $(10 + $q) > $wd.log 2>&1"
	Start-Process -WindowStyle Hidden -FilePath wsl.exe -ArgumentList '-e', 'bash', '-c', ('"' + $cmd + '"') | Out-Null
	$qtDirs += $wd
}
if ($Qt) {
	if (-not $QtExe) { throw '-QtExe (the Qt FCEUXK in WSL) is required with -Qt' }
	# The room owner starts the game once every Qt player is in the room (a Qt player that is
	# not in the room yet at the start misses the game).
	foreach ($wd in $qtDirs) {
		$end = (Get-Date).AddSeconds(120)
		$in = $false
		while (-not $in -and (Get-Date) -lt $end) {
			$in = [int]((wsl -e bash -c "grep -c 'FCEUXK_KAILLERA_AUTO: in the room' $wd/stdout.log 2>/dev/null || echo 0") | Select-Object -Last 1) -gt 0
			if (-not $in) { Start-Sleep 1 }
		}
		Check $in "${Tag}: Qt player $wd is in the room"
		if (-not $in) { wsl -e bash -c "tail -n 15 $wd.log $wd/stdout.log 2>/dev/null" }
	}
	Start-Sleep 2
} else { Start-Sleep 4 }
if (-not $P2P) { Ui $p1 click 'Connected' 449 380 }   # start
$t0 = Get-Date
$started = $true
foreach ($pl in $players) { $started = $started -and (Wait-File $pl.Trace '(?m)^P ' $Timeout) }
Check $started "${Tag}: startup synchronization finished on every Win32 player ($([int]((Get-Date) - $t0).TotalSeconds) s)"
if ($started) {
	Start-Sleep $StateAfter
	$h = $p1.Process.MainWindowHandle
	[void][FkKUser32]::PostMessage($h, $WM_COMMAND, [IntPtr]$MENU_SAVESTATE, [IntPtr]::Zero)
	Start-Sleep 1
	[void][FkKUser32]::PostMessage($h, $WM_COMMAND, [IntPtr]$MENU_LOADSTATE, [IntPtr]::Zero)
	$t1 = Get-Date
	$transferred = $true
	foreach ($pl in $players) { $transferred = $transferred -and (Wait-File $pl.Trace '(?ms)^P .*^S .*^P ' $Timeout) }
	Check $transferred "${Tag}: savestate transfer finished on every Win32 player ($([int]((Get-Date) - $t1).TotalSeconds) s)"
	Start-Sleep 2
	$talker = $players[$players.Count - 1].Process.MainWindowHandle
	[void][FkKUser32]::PostMessage($talker, $WM_COMMAND, [IntPtr]$ID_FK_SEND_CHAT, [IntPtr]::Zero)
	Start-Sleep -Milliseconds 400
	foreach ($ch in [char[]]'hello from win') { [void][FkKUser32]::PostMessage($talker, $WM_CHAR, [IntPtr][int]$ch, [IntPtr]0x00010001) }
	[void][FkKUser32]::PostMessage($talker, $WM_KEYDOWN, [IntPtr]0x0D, [IntPtr]0x001C0001)
	Start-Sleep 4
	# n02's room chat (every line FCEUXK sent is visible there; there must be no sync sentinel)
	foreach ($pl in $players) { & (Join-Path $PSScriptRoot 'window_shot.ps1') $pl.Process.Id $(if ($P2P) { '^(P2P|Connected to|Kaillera Test)' } else { '^Connected' }) (Join-Path $root "n02-room-$($pl.Nick).png") | Out-Null }
	if ($Qt) {
		$end = (Get-Date).AddSeconds(90)
		# [f]: the pattern must not match the pgrep command line itself.
		while ((Get-Date) -lt $end -and [int]((wsl -e bash -c "pgrep -f '[f]ceuxk-realdll-$Tag-q' | wc -l") | Select-Object -Last 1) -gt 0) { Start-Sleep 2 }
	}
	for ($k = $players.Count - 1; $k -ge 0; $k--) {
		[void][FkKUser32]::PostMessage($players[$k].Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_DISCONNECT, [IntPtr]::Zero)
		Start-Sleep 2
	}
}
# n02 ignores WM_CLOSE while a room is open; FCEUXK's exit leaves the room (it clicks the room's
# close button) and closes the client windows itself, so the script only closes FCEUXK.
$tc = Get-Date
foreach ($pl in $players) { [void][FkKUser32]::PostMessage($pl.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }
$exited = $true
foreach ($pl in $players) { if (-not $pl.Process.WaitForExit(40000)) { $exited = $false; $pl.Process.Kill() } }
Check $exited "${Tag}: every Win32 FCEUXK closed by itself, leaving the n02 room ($([int]((Get-Date) - $tc).TotalSeconds) s)"
if ($MarkPort) { [FkTitleMarks]::Mark("end $Tag"); [FkTitleMarks]::Stop() }

$all = @($players | ForEach-Object { @{ Name = $_.Nick; Trace = $_.Trace; Dir = $_.Dir; Label = $_.Label } })
# Qt players still running (they missed the game or hang): stop them; xvfb-run then stops its X server.
foreach ($wd in $qtDirs) {
	wsl -e bash -c "for p in `$(pgrep -f '[f]ceux'); do [ x`$(readlink /proc/`$p/cwd 2>/dev/null) = x$wd ] && kill `$p; done; true"
}
for ($q = 1; $q -le $Qt; $q++) {
	$dst = Join-Path $root "q$q"
	$null = New-Item -ItemType Directory -Force $dst
	wsl -e bash -c "cp -r $($qtDirs[$q - 1])/trace.txt $($qtDirs[$q - 1])/timing.txt $($qtDirs[$q - 1])/movies $(To-Wsl $dst)/ 2>/dev/null"
	$all += @{ Name = "Q$q-$suffix"; Trace = (Join-Path $dst 'trace.txt'); Dir = $dst; Label = "FCEUXK Test Server (127.0.0.1:$QtPort)" }
}
foreach ($c in $all) {
	$timing = Join-Path $c.Dir 'timing.txt'
	if (Test-Path $timing) { foreach ($l in Get-Content $timing) { if (($l -split ' ').Count -eq 4) { "RESULT $Tag $($c.Name) $l" } } }
}
if (-not $started) { "FAILED ($fails)"; exit 1 }
function Read-T([string]$p) {
	$fr = @{}; $mk = @()
	if (Test-Path $p) { foreach ($l in [IO.File]::ReadAllLines($p)) { $f = $l.Split(' '); if ($f[0] -eq 'F') { $fr[[int]$f[1]] = $f[2] } else { $mk += "$($f[0])$($f[1])" } } }
	@{ F = $fr; M = $mk }
}
$tr = @($all | ForEach-Object { Read-T $_.Trace })
for ($k = 0; $k -lt $all.Count; $k++) { "$Tag marks $($all[$k].Name): $($tr[$k].M -join ' ')" }
$m0 = @($tr[0].M | Where-Object { $_ -notlike 'E*' })
$same = $true
for ($k = 1; $k -lt $all.Count; $k++) {
	$mk = @($tr[$k].M | Where-Object { $_ -notlike 'E*' })
	$n = [Math]::Min($m0.Count, $mk.Count)
	if ($n -lt 4 -or (($m0[0..($n - 1)] -join ' ') -ne ($mk[0..($n - 1)] -join ' '))) { $same = $false }
}
Check $same "${Tag}: startup and transfer at the same frames on every player"
$transferAt = $m0 | Where-Object { $_ -like 'S*' } | ForEach-Object { [int]$_.Substring(1) } | Where-Object { $_ -gt 0 } | Select-Object -First 1
$compared = 0; $bad = 0; $window = 0
foreach ($f in $tr[0].F.Keys) {
	for ($k = 1; $k -lt $all.Count; $k++) {
		$v = $tr[$k].F[$f]
		if (-not $v) { continue }
		$compared++
		if ($v -ne $tr[0].F[$f]) { if ($transferAt -and $f -ge $transferAt - 40 -and $f -le $transferAt + 2) { $window++ } else { $bad++ } }
	}
}
"${Tag}: $compared frame comparisons, $window differences while the state was in flight"
Check ($compared -gt 300) "${Tag}: frames compared across players"
Check ($bad -eq 0) "${Tag}: RAM and battery identical on every player for every frame"
$authors = ($all | ForEach-Object { $_.Name }) -join ', '
foreach ($c in $all) {
	$movies = @(Get-ChildItem -Recurse -Path $c.Dir -Filter '*kaillera*.fm2' -ErrorAction SilentlyContinue | Sort-Object Name)
	Check ($movies.Count -ge 2) "$Tag $($c.Name): $($movies.Count) Kaillera movie segments"
	if (-not $movies.Count) { continue }
	$first = Get-Content -Raw -LiteralPath $movies[0].FullName
	$text = ($movies | ForEach-Object { Get-Content -Raw -LiteralPath $_.FullName }) -join "`n"
	Check ($first -match "(?m)^comment author $([regex]::Escape($authors))\r?$") "$Tag $($c.Name): movie authors '$authors'"
	Check ($first -match "(?m)^comment kaillera server $([regex]::Escape($c.Label))\r?$") "$Tag $($c.Name): movie server comment '$($c.Label)'"
	Check ($text -match "(?m)^subtitle \d+ $([regex]::Escape($players[-1].Nick)): hello from win\r?$") "$Tag $($c.Name): Win32 chat line as a subtitle"
	if ($Qt) { Check ($text -match "(?m)^subtitle \d+ Q$Qt-$($suffix): hello from qt$Qt\r?$") "$Tag $($c.Name): Qt chat line as a subtitle" }
}
for ($k = 1; $k -lt $players.Count; $k++) {
	$now = [IO.File]::ReadAllBytes((Join-Path $players[$k].Dir 'sav\Kaillera Test.sav'))
	Check ([Linq.Enumerable]::SequenceEqual([byte[]]$now, [byte[]]$players[$k].Sav)) "$Tag $($players[$k].Nick): own .sav untouched"
}
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED' }
