<#
.SYNOPSIS
End-to-end Kaillera test: 1-4 FCEUXK processes play one game through a fake kailleraclient.dll.

.DESCRIPTION
Builds tests/fceuxk/kaillera_fixture.cpp as kailleraclient.dll (MSVC from Visual Studio 2019),
then for each player count makes one scratch folder per player (copy of the executable, the
fixture DLL, the same test ROM, a different battery save and n02.ini nick per player) and runs:
  1. Netplay > Kaillera... in every process: the fixture starts the game (players 1..N).
  2. Startup sync: names, player 1's settings and battery, power cycle, automatic movie.
  3. Pseudo-random input on every player for a few seconds (FCEUXK_KAILLERA_TEST_INPUT).
  4. Player 1 saves and loads a state: runtime savestate transfer, new movie segment.
  5. The last player types a chat line through the >_ prompt.
  6. Player 1 leaves (Netplay > Disconnect), the others continue; then every window is closed
     while the client window is still open (deferred exit).
Checks: per-frame RAM+battery CRCs (FCEUXK_KAILLERA_TRACE) are identical on every player except
while a savestate is in flight; movie headers carry "author Name1, ..." and
"kaillera server <n02.ini ip>"; the chat line is a subtitle in every player's movie; every port
has input in the movie; players 2..N never wrote player 1's save to their .sav file.
Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[ValidateSet('x64', 'x86')]
	[string]$Arch = 'x64',
	[int[]]$Players = @(1, 2, 3, 4),
	# Player counts for the FDS game (generated disk image and BIOS stub, modified disk saves).
	[int[]]$FdsPlayers = @(2),
	# Optional stock FCEUX (e.g. 2.8.1 win64 fceux64.exe): every movie segment is also replayed there
	# (tests/fceuxk/movie_trace.lua logs the RAM hash) and must match the FCEUXK replay.
	[string]$StockExe = '',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-kaillera-e2e'),
	[string]$VS2019 = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'kaillera_common.ps1')
. (Join-Path $PSScriptRoot 'movie_replay.ps1')
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }

$Exe = (Resolve-Path $Exe).Path
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path (Join-Path $OutDir 'fixture')

# ---- build the fixture DLL -----------------------------------------------------------------
$fixtureDll = Join-Path $OutDir 'fixture\kailleraclient.dll'
$src = (Resolve-Path (Join-Path $PSScriptRoot 'kaillera_fixture.cpp')).Path
$vcvars = Join-Path $VS2019 'VC\Auxiliary\Build\vcvarsall.bat'
$cmd = "`"$vcvars`" $Arch >nul 2>nul && cl /nologo /EHsc /O2 /LD /MT `"$src`" /Fe`"$fixtureDll`" /Fo`"$OutDir\fixture\\`" user32.lib"
cmd /c $cmd | Out-Host
if (-not (Test-Path $fixtureDll)) { throw 'Could not build the Kaillera fixture DLL.' }

$serverIp = '10.0.0.1:27888'

function Read-Trace([string]$path) {
	$frames = @{}
	$marks = New-Object System.Collections.Generic.List[object]
	foreach ($line in [IO.File]::ReadAllLines($path)) {
		$f = $line.Split(' ')
		if ($f[0] -eq 'F') { $frames[[int]$f[1]] = $f[2] } else { $marks.Add(@($f[0], [int]$f[1])) }
	}
	return @{ Frames = $frames; Marks = $marks }
}

function Movie-Ports([string]$text) {
	# Input lines: |commands|port0|port1|port2|port3|
	$seen = @(0, 0, 0, 0)
	foreach ($m in [regex]::Matches($text, '(?m)^\|\d+\|([^|\r\n]*)\|([^|\r\n]*)\|([^|\r\n]*)\|?([^|\r\n]*)')) {
		for ($i = 0; $i -lt 4; $i++) { if ($m.Groups[$i + 1].Value -match '[A-Z]') { $seen[$i]++ } }
	}
	return $seen
}

# FDS fixture: the Kaillera test program as a BIOS stub at $E000 (disksys.rom, without the battery
# read at reset), and a 2-side disk image: "*NINTENDO-HVC*" headers, 40 KB of pseudo-random files
# per side, the rest zero. The per-frame trace CRC covers RAM and every disk side.
function New-KailleraTestBios {
	$bios = New-Object byte[] 8192
	$prg = (New-KailleraTestRom 7)
	[Array]::Copy($prg, 16 + 0x4000, $bios, 0, 0x100)                  # $C000-$C0FF -> $E000
	for ($k = 15; $k -lt 20; $k++) { $bios[$k] = 0xEA }                 # no battery byte
	$bios[27] = 0xE0                                                     # JMP $E019
	$bios[0x1FFA] = 0x20; $bios[0x1FFB] = 0xE0                           # NMI   $E020
	$bios[0x1FFC] = 0x00; $bios[0x1FFD] = 0xE0                           # RESET $E000
	$bios[0x1FFE] = 0x5E; $bios[0x1FFF] = 0xE0                           # IRQ   $E05E (RTI)
	return ,$bios
}
function New-KailleraTestDisk {
	$disk = New-Object byte[] 131000
	$x = [uint32]12345
	foreach ($side in 0, 65500) {
		$disk[$side] = 1
		[Array]::Copy([Text.Encoding]::ASCII.GetBytes('*NINTENDO-HVC*'), 0, $disk, $side + 1, 14)
		for ($k = 64; $k -lt 40960; $k++) { $x = [uint32](($x * [uint64]1664525 + 1013904223) % 4294967296); $disk[$side + $k] = [byte]($x -shr 24) }
	}
	return ,$disk
}
# A disk save (sav\<name>.fds): the image with one 2 KB "file" rewritten (different per player).
function New-KailleraDiskSave([byte[]]$disk, [int]$player) {
	$save = [byte[]]$disk.Clone()
	$x = [uint32](($player * 40503) % 4294967296)
	for ($k = 30000; $k -lt 32048; $k++) { $x = [uint32](($x * [uint64]1664525 + 1013904223) % 4294967296); $save[$k] = [byte]($x -shr 24) }
	return ,$save
}

function Run-Game([int]$n, [switch]$Fds) {
	$tag = "$n player" + $(if ($n -gt 1) { 's' } else { '' }) + $(if ($Fds) { ', FDS' } else { '' }) + ': '
	$gameName = if ($Fds) { 'Kaillera Disk' } else { 'Kaillera Test' }
	$romFile = if ($Fds) { 'Kaillera Disk.fds' } else { 'Kaillera Test.nes' }
	$romBytes = if ($Fds) { New-KailleraTestDisk } else { New-KailleraTestRom 7 }
	$saveFile = if ($Fds) { 'sav\Kaillera Disk.fds' } else { 'sav\Kaillera Test.sav' }
	$bios = if ($Fds) { New-KailleraTestBios } else { $null }
	$fdsTag = if ($Fds) { 'f' } else { '' }
	$session = "fk$n" + [Guid]::NewGuid().ToString('N').Substring(0, 8)
	$clients = @()
	for ($i = 1; $i -le $n; $i++) {
		$dir = Join-Path $OutDir "n$n$fdsTag\p$i"
		$testExe = New-KailleraTestDir $Exe $dir
		Copy-Item $fixtureDll (Join-Path $dir 'kailleraclient.dll') -Force
		$rom = Join-Path $dir "roms\$romFile"
		[IO.File]::WriteAllBytes($rom, $romBytes)
		if ($Fds) {
			[IO.File]::WriteAllBytes((Join-Path $dir 'disksys.rom'), $bios)
			$sav = New-KailleraDiskSave $romBytes $i
		} else {
			$sav = New-Object byte[] 8192
			# Pseudo-random (incompressible): the slowest 8 KB battery save to transfer.
			$x = [uint32]($i * 2654435761 % 4294967296)
			for ($k = 0; $k -lt $sav.Length; $k++) { $x = [uint32](($x * [uint64]1664525 + 1013904223) % 4294967296); $sav[$k] = [byte]($x -shr 24) }
		}
		[IO.File]::WriteAllBytes((Join-Path $dir $saveFile), $sav)
		Set-Content -Encoding ASCII -Path (Join-Path $dir 'n02.ini') -Value @('[kaillera]', "ip=$serverIp", "nick=Name$i")
		$env:FKFIX_SESSION = $session; $env:FKFIX_PLAYER = "$i"; $env:FKFIX_PLAYERS = "$n"; $env:FKFIX_DELAY = '3'
		$env:FKFIX_GAME = $gameName; $env:FKFIX_LOG = Join-Path $dir 'fixture.log'
		$env:FCEUXK_KAILLERA_TIMING = Join-Path $dir 'timing.txt'
		$env:FCEUXK_KAILLERA_TRACE = Join-Path $dir 'trace.txt'; $env:FCEUXK_KAILLERA_TEST_INPUT = "$($i * 7919 + $n)"
		try { $p = Start-Fceuxk $testExe $rom $dir }
		finally { Remove-Item Env:FKFIX_*, Env:FCEUXK_KAILLERA_TRACE, Env:FCEUXK_KAILLERA_TEST_INPUT, Env:FCEUXK_KAILLERA_TIMING -ErrorAction SilentlyContinue }
		$clients += @{ Dir = $dir; Process = $p; Sav = $sav; Trace = (Join-Path $dir 'trace.txt'); Player = $i }
	}
	Start-Sleep -Seconds 2
	foreach ($c in $clients) { [void][FkKUser32]::PostMessage($c.Process.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_KAILLERA, [IntPtr]::Zero) }

	$started = $true
	foreach ($c in $clients) { $started = $started -and (Wait-File $c.Trace '(?m)^P ' 60) }
	Check $started ($tag + 'startup synchronization finished on every player')
	if ($started) {
		Start-Sleep -Seconds 4
		# Runtime savestate transfer from player 1.
		$host1 = $clients[0].Process.MainWindowHandle
		[void][FkKUser32]::PostMessage($host1, $WM_COMMAND, [IntPtr]$MENU_SAVESTATE, [IntPtr]::Zero)
		Start-Sleep -Seconds 1
		[void][FkKUser32]::PostMessage($host1, $WM_COMMAND, [IntPtr]$MENU_LOADSTATE, [IntPtr]::Zero)
		$transferred = $true
		foreach ($c in $clients) { $transferred = $transferred -and (Wait-File $c.Trace '(?ms)^P .*^S .*^P ' 60) }
		Check $transferred ($tag + 'savestate transfer finished on every player')
		Start-Sleep -Seconds 2
		# Chat from the last player through the prompt.
		$talker = $clients[$n - 1].Process.MainWindowHandle
		[void][FkKUser32]::PostMessage($talker, $WM_COMMAND, [IntPtr]$ID_FK_SEND_CHAT, [IntPtr]::Zero)
		Start-Sleep -Milliseconds 400
		foreach ($ch in [char[]]"hello from p$n") { [void][FkKUser32]::PostMessage($talker, $WM_CHAR, [IntPtr][int]$ch, [IntPtr]0x00010001) }
		[void][FkKUser32]::PostMessage($talker, $WM_KEYDOWN, [IntPtr]0x0D, [IntPtr]0x001C0001)
		Start-Sleep -Seconds 4
		# Player 1 leaves; the others keep playing.
		[void][FkKUser32]::PostMessage($host1, $WM_COMMAND, [IntPtr]$ID_FK_DISCONNECT, [IntPtr]::Zero)
		Start-Sleep -Seconds 3
	}
	foreach ($c in $clients) { [void][FkKUser32]::PostMessage($c.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }
	$exited = $true
	foreach ($c in $clients) {
		if (-not $c.Process.WaitForExit(40000)) { $exited = $false; $c.Process.Kill() }
	}
	Check $exited ($tag + 'every FCEUXK exited (the client window closed first)')
	if (-not $started) { return }

	# ---- traces: emulation identical on every player ----
	$traces = @($clients | ForEach-Object { Read-Trace $_.Trace })
	$marks = $traces[0].Marks
	"$tag" + 'player 1 marks: ' + (($marks | ForEach-Object { $_[0] + $_[1] }) -join ' ')
	$transfer = $marks | Where-Object { $_[0] -eq 'S' -and $_[1] -gt 0 } | Select-Object -First 1
	$resume = if ($transfer) { $marks | Where-Object { $_[0] -eq 'P' -and $_[1] -ge $transfer[1] } | Select-Object -First 1 } else { $null }
	$sameMarks = $true
	for ($k = 1; $k -lt $n; $k++) {
		$a = ($traces[0].Marks | Where-Object { $_[0] -ne 'E' } | ForEach-Object { $_[0] + $_[1] }) -join ' '
		$b = ($traces[$k].Marks | Where-Object { $_[0] -ne 'E' } | Select-Object -First ($traces[0].Marks.Count - 1) | ForEach-Object { $_[0] + $_[1] }) -join ' '
		if ($a -ne $b) { $sameMarks = $false; "player $($k + 1) marks: $b" }
	}
	Check $sameMarks ($tag + 'startup and transfer happen at the same frame on every player')
	$compared = 0; $bad = 0; $window = 0
	$last = ($traces[0].Frames.Keys | Measure-Object -Maximum).Maximum
	for ($f = 0; $f -le $last; $f++) {
		$ref = $traces[0].Frames[$f]
		if (-not $ref) { continue }
		for ($k = 1; $k -lt $n; $k++) {
			$v = $traces[$k].Frames[$f]
			if (-not $v) { continue }
			$compared++
			if ($v -ne $ref) {
				if ($transfer -and $resume -and $f -ge $transfer[1] - 12 -and $f -le $resume[1]) { $window++ } else { $bad++; if ($bad -le 5) { "mismatch at frame $f player $($k + 1): $v vs $ref" } }
			}
		}
	}
	"$tag$compared frame comparisons, $window differences while player 1's state was in flight"
	Check ($last -gt 300) ($tag + "player 1 emulated $last frames")
	Check ($n -eq 1 -or $compared -gt 300) ($tag + 'frames compared across players')
	Check ($bad -eq 0) ($tag + 'RAM and battery identical on every player for every frame')

	# ---- movies ----
	$authors = (1..$n | ForEach-Object { "Name$_" }) -join ', '
	foreach ($c in $clients) {
		$who = $tag + "player $($c.Player) "
		$movies = @(Get-ChildItem (Join-Path $c.Dir 'movies') -Filter '*kaillera*.fm2' | Sort-Object Name)
		Check ($movies.Count -ge 2) ($who + "recorded $($movies.Count) Kaillera movie segments")
		$all = ($movies | ForEach-Object { [IO.File]::ReadAllText($_.FullName) }) -join "`n"
		if ($movies.Count -ge 1) {
			$first = [IO.File]::ReadAllText($movies[0].FullName)
			Check ($first -match "(?m)^comment author $([regex]::Escape($authors))\r?$") ($who + "movie authors '$authors'")
			Check ($first -match "(?m)^comment kaillera server $([regex]::Escape($serverIp))\r?$") ($who + 'movie server comment')
		}
		Check ($all -match "(?m)^subtitle \d+ Name$n`: hello from p$n\r?$") ($who + 'chat line recorded as a subtitle')
		$ports = Movie-Ports $all
		$expect = $true
		for ($k = 0; $k -lt $n; $k++) { if ($ports[$k] -eq 0) { $expect = $false } }
		Check $expect ($who + 'input of every player in the movie (' + ($ports[0..($n - 1)] -join '/') + ' frames with buttons)')
		# Each movie segment replayed offline in a fresh instance (another .sav than any player's):
		# the RAM+battery CRC of every frame equals the live game's. The first segment starts from
		# the synchronized power-on (player 1's battery as saveram, no savestate), the one after the
		# state transfer from that state.
		$live = Read-Trace $c.Trace
		$resumeAt = $live.Marks | Where-Object { $_[0] -eq 'P' -and $_[1] -gt 0 } | Select-Object -First 1
		$segments = @(Get-ChildItem (Join-Path $c.Dir 'movies') -Filter '*kaillera*.fm2' | Sort-Object CreationTime, Name)
		$otherSav = New-Object byte[] 8192
		for ($k = 0; $k -lt $otherSav.Length; $k++) { $otherSav[$k] = [byte](0xA5 -bxor ($k -band 0xFF)) }
		$replayFiles = @{}
		if ($Fds) { $otherSav = $null; $replayFiles = @{ 'disksys.rom' = $bios; $saveFile = (New-KailleraDiskSave $romBytes 9) } }
		for ($s = 0; $s -lt [math]::Min(2, $segments.Count); $s++) {
			$what = $who + "movie segment $($s + 1) "
			$header = Get-MovieHeader $segments[$s].FullName
			if ($s -eq 0 -and $Fds) {
				# Only a savestate carries FDS disk contents in an fm2 (taken at the power-on).
				Check ($header.Savestate -and -not $header.Saveram) ($what + 'starts from a savestate at the power-on (FDS)')
			} elseif ($s -eq 0) {
				Check (-not $header.Savestate -and $header.Saveram) ($what + 'starts from power-on with saveram (no savestate)')
			} else {
				Check ($header.Savestate -and -not $header.Saveram) ($what + 'starts from the transferred savestate')
			}
			$offset = if ($s -eq 0) { 0 } elseif ($resumeAt) { $resumeAt[1] } else { -1 }
			$r = Invoke-MovieReplay $Exe $segments[$s].FullName $romBytes $romFile (Join-Path $OutDir "n$n$fdsTag\replay-p$($c.Player)-s$($s + 1)") $otherSav 120 $replayFiles
			$same = 0; $diff = 0
			for ($f = 0; $f -lt $header.Records; $f++) {
				$v = $r.Frames[$f]
				$ref = $live.Frames[$offset + $f]
				if ($v -and $ref -and $v[0] -eq $ref) { $same++ } else { $diff++; if ($diff -le 3) { "$what" + "frame $f (live $($offset + $f)): replay $($v -join '/') live $ref" } }
			}
			"$what$($header.Records) records, replay ended: $($r.Ended) after $($r.Records), $same equal, $diff different"
			Check ($r.Ended -and $r.Records -eq $header.Records -and $header.Records -gt 100) ($what + 'plays to its end offline')
			Check ($offset -ge 0 -and $diff -eq 0) ($what + 'replays in sync with the live game (RAM+battery CRC per frame)')
			if ($StockExe) {
				$st = Invoke-MovieReplay $StockExe $segments[$s].FullName $romBytes $romFile (Join-Path $OutDir "n$n$fdsTag\stock-p$($c.Player)-s$($s + 1)") $otherSav 120 $replayFiles (Join-Path $PSScriptRoot 'movie_trace.lua')
				$ok = 0
				for ($f = 0; $f -lt $header.Records; $f++) { if ($st.Frames[$f] -and $r.Frames[$f] -and $st.Frames[$f][1] -eq $r.Frames[$f][1]) { $ok++ } }
				Check ($st.Ended -and $st.Records -eq $header.Records -and $ok -eq $header.Records) ($what + "plays in sync in stock FCEUX ($ok of $($header.Records) frames with the same RAM)")
			}
		}		if ($c.Player -gt 1) {
			$now = [IO.File]::ReadAllBytes((Join-Path $c.Dir $saveFile))
			Check ([Convert]::ToBase64String($now) -eq [Convert]::ToBase64String($c.Sav)) ($who + 'own .sav untouched (player 1''s save stayed in memory)')
		}
		# Synchronization timing (FCEUXK_KAILLERA_TIMING): startup (hellos with player 1's battery) and the state.
		$timing = Join-Path $c.Dir 'timing.txt'
		$lines = if (Test-Path $timing) { @(Get-Content $timing) } else { @() }
		foreach ($l in $lines) {
			$f = $l.Split(' ')
			if ($f.Count -eq 4) { $who + ('{0}: {1} bytes in {2} ticks, {3} s ({4:0.000} s per KB)' -f $f[0], $f[3], $f[1], $f[2], ([double]$f[2] * 1024 / [math]::Max(1, [double]$f[3]))) }
		}
		Check (($lines -match '^startup ').Count -eq 1 -and ($lines -match '^state ').Count -eq 1) ($who + 'timing of the startup and the savestate transfer logged')
		$log = Get-Content -Raw (Join-Path $c.Dir 'fixture.log')
		Check ($log -match '(?m)^app: FCEUXK 0\.1\r?$') ($who + 'appName FCEUXK 0.1 given to the client')
		Check ($log -match 'gameCallback returned') ($who + 'gameCallback returned')
		if ($c.Player -gt 1) { Check ($log -match 'player 1 dropped') ($who + 'saw player 1 leave') }
	}
}

foreach ($n in $Players) { Run-Game $n }
foreach ($n in $FdsPlayers) { Run-Game $n -Fds }
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED'; exit 0 }
