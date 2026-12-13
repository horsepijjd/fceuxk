<#
.SYNOPSIS
End-to-end test of FCEUXK native netplay on Windows: starts several fceux instances on 127.0.0.1
(each in its own scratch folder with its own fceux.cfg, saves and movies) and checks that they stay
in sync.

.DESCRIPTION
Each instance runs the netplay self-test mode of src/fceuxk/netglue.cpp (FCEUXK_NETTEST_*
environment variables): the host waits for the expected players, starts the game, every peer
feeds generated controller input, logs a RAM hash per confirmed frame, sends a chat line, and the
host ends the session after the checked frames. The test ROM (MMC1 with battery RAM) reads all
four controllers every frame and folds the bits into RAM and battery RAM, so any input or timing
difference changes the hashes.

Checks per scenario: identical RAM hashes and pads for every checked frame on every peer, chat
lines at the same frame everywhere, an automatic movie per peer with "comment author" names,
"comment netplay <address>", the chat subtitles and identical input records, the host's .sav
written and no guest/spectator .sav, and the scenario's extras (ROM transfer, encryption, host
state load). Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-e2e'),
	[string[]]$Only = @(),
	[int]$Frames = 600,
	[int]$TimeoutSeconds = 150,
	# Optional stock FCEUX (e.g. 2.8.1 win64 fceux64.exe): movie segments are also replayed there
	# (tests/fceuxk/movie_trace.lua) and must match the live RAM hashes.
	[string]$StockExe = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'movie_replay.ps1')
$Exe = (Resolve-Path $Exe).Path
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir

function New-TestRom {
	# iNES mapper 1 (MMC1) with battery, 32 KiB PRG, 8 KiB CHR. Code at $C000 (see below).
	$rom = New-Object byte[] (16 + 32768 + 8192)
	[byte[]]$header = 0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0
	[Array]::Copy($header, $rom, 16)
	# reset: SEI CLD LDX #$FF TXS
	# loop:  BIT $2002 / BPL loop                      wait for vblank
	#        LDA #1 STA $4016 LDA #0 STA $4016          strobe
	#        LDY #24 / r1: LDA $4016 AND #3 STA $02     24 reads of port 1 (Four Score: P1, P3, id)
	#              LDA $00 ASL A CLC ADC $00 CLC ADC $02 CLC ADC $01 STA $00 CLC ADC $01 STA $01
	#              DEY BNE r1
	#        the same for $4017 (P2, P4)
	#        INC $03 LDX $03 LDA $00 STA $0200,X STA $6000 LDA $01 STA $6001 STA $6100,X
	#        JMP loop
	[byte[]]$code = @(
		0x78, 0xD8, 0xA2, 0xFF, 0x9A,
		0x2C, 0x02, 0x20, 0x10, 0xFB,
		0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40,
		0xA0, 0x18,
		0xAD, 0x16, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
		0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
		0xA0, 0x18,
		0xAD, 0x17, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
		0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
		0xE6, 0x03, 0xA6, 0x03, 0xA5, 0x00, 0x9D, 0x00, 0x02, 0x8D, 0x00, 0x60,
		0xA5, 0x01, 0x8D, 0x01, 0x60, 0x9D, 0x00, 0x61,
		0x4C, 0x05, 0xC0)
	$prg = 16
	[Array]::Copy($code, 0, $rom, $prg + 0x4000, $code.Length)
	foreach ($v in 0x7FFA, 0x7FFC, 0x7FFE) { $rom[$prg + $v] = 0x00; $rom[$prg + $v + 1] = 0xC0 }
	return ,$rom
}

$romBytes = New-TestRom
$exeFiles = Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' }

$scenarios = @(
	@{ Name = 'tcp-delay-spectator'; Transport = 'tcp'; Rollback = 0; Port = 4161
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }, @{ Role = 'spectator'; Nick = 'Dave' }) },
	@{ Name = 'tcp-rollback-stateload'; Transport = 'tcp'; Rollback = 1; Delay = 0; Port = 4163; StateLoad = 300
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }) },
	@{ Name = 'udp-delay'; Transport = 'udp'; Rollback = 0; Port = 4165
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }) },
	@{ Name = 'udp-rollback-3p-spectator'; Transport = 'udp'; Rollback = 1; Delay = 0; Port = 4167
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }, @{ Role = 'guest'; Nick = 'Carol' }, @{ Role = 'spectator'; Nick = 'Dave' }) },
	@{ Name = 'tcp-romtransfer'; Transport = 'tcp'; Rollback = 0; Port = 4169; RomTransfer = 1
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob'; NoRom = $true }) },
	@{ Name = 'tcp-encryption-data'; Transport = 'tcp'; Rollback = 1; Port = 4171; Encryption = 'data'
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }) },
	@{ Name = 'udp-encryption-all'; Transport = 'udp'; Rollback = 0; Port = 4173; Encryption = 'all'
	   Peers = @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' }) }
)
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Only.Count) { $scenarios = @($scenarios | Where-Object { $Only -contains $_.Name }) }

$total = 0; $failed = 0
function Check([bool]$ok, [string]$what) {
	$script:total++
	if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:failed++ }
}

function Read-Log([string]$path) {
	$r = @{ Frames = @{}; Saves = @{}; Chat = @(); Lines = @(); Done = $false; Rollbacks = 0; Exit = $null; StateLoads = @(); Connections = @(); Audio = $null }
	if (-not (Test-Path $path)) { return $r }
	$r.Lines = @(Get-Content $path)
	foreach ($l in $r.Lines) {
		if ($l -match '^F (\d+) (\S+) (\S+) (\S+)$') { $r.Frames[[int]$Matches[1]] = "$($Matches[2]) $($Matches[3]) $($Matches[4])" }
		elseif ($l -match '^W (\d+) (\S+)$') { $r.Saves[[int]$Matches[1]] = $Matches[2] }
		elseif ($l -match '^CHAT (\d+) (.*)$') { $r.Chat += "$($Matches[1]) $($Matches[2])" }
		elseif ($l -match '^DONE') { $r.Done = $true; if ($l -match 'rollbacks=(\d+)') { $r.Rollbacks = [int]$Matches[1] } }
		elseif ($l -match '^EXIT (-?\d+)') { $r.Exit = [int]$Matches[1] }
		elseif ($l -match '^STATELOAD (\d+)') { $r.StateLoads += [int]$Matches[1] }
		elseif ($l -match '^AUDIO samples=(\d+) visible=(\d+) silent=(\d+) silentOutput=(\d+)') { $r.Audio = @{ Samples = [int64]$Matches[1]; Visible = [int]$Matches[2]; Silent = [int]$Matches[3]; SilentOutput = [int]$Matches[4] } }
		elseif ($l -match '^GAMECONNECTION (.*)$') { $r.Connections += $Matches[1] }
	}
	return $r
}

foreach ($s in $scenarios) {
	Write-Host "== $($s.Name)"
	$dir = Join-Path $OutDir $s.Name
	$null = New-Item -ItemType Directory -Path $dir
	$players = @($s.Peers | Where-Object { $_.Role -ne 'spectator' }).Count
	$spectators = @($s.Peers | Where-Object { $_.Role -eq 'spectator' }).Count
	$procs = @(); $peerDirs = @()
	$i = 0
	foreach ($peer in $s.Peers) {
		$pd = Join-Path $dir ("{0}-{1}" -f $i, $peer.Nick)
		$null = New-Item -ItemType Directory -Path $pd
		$exeFiles | Copy-Item -Destination $pd
		$rom = Join-Path $pd 'netplay-test.nes'
		$argList = @()
		if (-not $peer.NoRom) { [IO.File]::WriteAllBytes($rom, $romBytes); $argList = @("`"$rom`"") }
		$envs = @{
			FCEUXK_NETTEST = (Join-Path $pd 'netplay.log'); FCEUXK_NETTEST_ROLE = $peer.Role; FCEUXK_NETTEST_NICK = $peer.Nick
			FCEUXK_NETTEST_TRANSPORT = $s.Transport; FCEUXK_NETTEST_ROLLBACK = [string]$s.Rollback
			FCEUXK_NETTEST_PORT = [string]$s.Port; FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$($s.Port)"
			FCEUXK_NETTEST_PLAYERS = [string]$players; FCEUXK_NETTEST_SPECTATORS = [string]$spectators
			FCEUXK_NETTEST_FRAMES = [string]$Frames; FCEUXK_NETTEST_TIMEOUT = [string]$TimeoutSeconds
			FCEUXK_NETTEST_ROM_TRANSFER = [string]$(if ($s.RomTransfer) { 1 } else { 0 })
			FCEUXK_NETTEST_ENCRYPTION = $(if ($s.Encryption) { $s.Encryption } else { 'none' })
			FCEUXK_NETTEST_DELAY = [string]$(if ($null -ne $s.Delay) { $s.Delay } else { -1 })
			FCEUXK_NETTEST_WAV = [string]$(if ($s.Rollback) { 1 } else { 0 })
			FCEUXK_NETTEST_STATE_LOAD = [string]$(if ($s.StateLoad) { $s.StateLoad } else { 0 })
		}
		foreach ($k in $envs.Keys) { Set-Item -Path "Env:$k" -Value $envs[$k] }
		try {
			$exe = Join-Path $pd (Split-Path $Exe -Leaf)
			if ($argList.Count) { $p = Start-Process -FilePath $exe -ArgumentList $argList -WorkingDirectory $pd -PassThru }
			else { $p = Start-Process -FilePath $exe -WorkingDirectory $pd -PassThru }
		} finally {
			foreach ($k in $envs.Keys) { Remove-Item -Path "Env:$k" -ErrorAction SilentlyContinue }
		}
		$procs += $p; $peerDirs += $pd
		$i++
		Start-Sleep -Milliseconds 300
	}
	$deadline = [DateTime]::Now.AddSeconds($TimeoutSeconds + 30)
	foreach ($p in $procs) {
		$left = [int][Math]::Max(1000, ($deadline - [DateTime]::Now).TotalMilliseconds)
		if (-not $p.WaitForExit($left)) { try { $p.Kill() } catch {} ; Write-Host "  (killed pid $($p.Id))" }
	}
	Start-Sleep -Milliseconds 500

	$logs = @(); foreach ($pd in $peerDirs) { $logs += ,(Read-Log (Join-Path $pd 'netplay.log')) }
	for ($k = 0; $k -lt $logs.Count; $k++) {
		$n = $s.Peers[$k].Nick
		Check ($logs[$k].Done -and $logs[$k].Exit -eq 0) "$n finished $Frames frames and exited cleanly (exit $($logs[$k].Exit))"
		if (-not $logs[$k].Done) { $logs[$k].Lines | Select-Object -Last 6 | ForEach-Object { Write-Host "     | $_" } }
	}
	# Sync: identical hash, pads and mask for every frame on every peer.
	$ref = $logs[0]
	for ($k = 1; $k -lt $logs.Count; $k++) {
		$missing = 0; $diff = 0; $first = -1
		for ($f = 0; $f -lt $Frames; $f++) {
			if (-not $logs[$k].Frames.ContainsKey($f) -or -not $ref.Frames.ContainsKey($f)) { $missing++; continue }
			if ($logs[$k].Frames[$f] -ne $ref.Frames[$f]) { $diff++; if ($first -lt 0) { $first = $f } }
		}
		$detail = if ($first -ge 0) { " first at frame ${first}: $($ref.Frames[$first]) vs $($logs[$k].Frames[$first])" } else { '' }
		Check ($missing -eq 0 -and $diff -eq 0) "$($s.Peers[$k].Nick) in sync with the host for $Frames frames (missing $missing, different $diff$detail)"
	}
	$distinct = @($ref.Frames.Values | ForEach-Object { ($_ -split ' ')[0] } | Sort-Object -Unique).Count
	Check ($distinct -gt $Frames / 2) "RAM hashes change from frame to frame ($distinct distinct)"
	$padsSeen = @($ref.Frames.Values | ForEach-Object { ($_ -split ' ')[1] } | Sort-Object -Unique).Count
	Check ($padsSeen -gt 10) "controller input varies ($padsSeen distinct pad sets)"
	# Chat: one line per player, at the same frame everywhere.
	$wantChat = $players
	for ($k = 0; $k -lt $logs.Count; $k++) {
		$c = @($logs[$k].Chat | Where-Object { $_ -match 'hello from P\d' })
		Check ($c.Count -eq $wantChat -and (($c -join '|') -eq ((@($ref.Chat | Where-Object { $_ -match 'hello from P\d' })) -join '|'))) "$($s.Peers[$k].Nick) got every chat line at the same frame ($($c -join '; '))"
	}
	# Movies.
	$names = (@($s.Peers | Where-Object { $_.Role -ne 'spectator' }) | ForEach-Object { $_.Nick }) -join ', '
	$records = @()
	for ($k = 0; $k -lt $peerDirs.Count; $k++) {
		$n = $s.Peers[$k].Nick
		$movies = @(Get-ChildItem (Join-Path $peerDirs[$k] 'movies') -Filter '* netplay*.fm2' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime)
		$wantMovies = if ($s.StateLoad) { 2 } else { 1 }
		Check ($movies.Count -eq $wantMovies) "$n has $wantMovies automatic netplay movie(s) (found $($movies.Count))"
		if (-not $movies.Count) { $records += ,@(); continue }
		$text = [IO.File]::ReadAllText($movies[0].FullName)
		$label = if ($s.Peers[$k].Role -eq 'host') { "\(host\) port $($s.Port)" } else { [regex]::Escape("127.0.0.1:$($s.Port)") }
		Check ($text -match "(?m)^comment author $([regex]::Escape($names))\r?$") "$n movie: comment author $names"
		Check ($text -match "(?m)^comment netplay $label\r?$") "$n movie: comment netplay <address>"
		$subs = @([regex]::Matches(($movies | ForEach-Object { [IO.File]::ReadAllText($_.FullName) }) -join "`n", '(?m)^subtitle \d+ \S+: hello from P\d') | ForEach-Object { $_.Value.Trim() })
		Check ($subs.Count -eq $wantChat) "$n movie: chat subtitles ($($subs -join '; '))"
		# The game started from the host's power-on (settings, RAM seed, battery): so does the movie,
		# with the host's battery RAM (MMC1 + battery) as saveram.
		Check (-not ($text -match '(?m)^savestate ') -and ($text -match '(?m)^saveram ')) "$n movie starts from power-on with saveram (no savestate)"
		# Every segment replayed offline in a fresh instance (with a .sav none of the peers had)
		# hashes like the live game: RAM per frame, battery every 60 frames.
		$otherSav = New-Object byte[] 8192
		for ($b = 0; $b -lt $otherSav.Length; $b++) { $otherSav[$b] = [byte](0x3C -bxor ($b -band 0xFF)) }
		for ($m = 0; $m -lt $movies.Count -and $m -lt 2; $m++) {
			$offset = if ($m -eq 0) { 0 } elseif ($logs[$k].StateLoads.Count) { $logs[$k].StateLoads[0] } else { -1 }
			$header = Get-MovieHeader $movies[$m].FullName
			$rp = Invoke-MovieReplay $Exe $movies[$m].FullName $romBytes 'netplay-test.nes' (Join-Path $dir "replay-$k-$m") $otherSav
			$same = 0; $diff = 0; $saves = 0; $savesDiff = 0
			for ($f = 0; $f -lt $header.Records -and $offset + $f -lt $Frames; $f++) {
				$v = $rp.Frames[$f]
				$live = $logs[$k].Frames[$offset + $f]
				if ($v -and $live -and $v[1] -eq ($live -split ' ')[0]) { $same++ } else { $diff++; if ($diff -le 3) { Write-Host "     | segment $($m + 1) record $f (live $($offset + $f)): replay $($v -join '/') live $live" } }
				$w = $logs[$k].Saves[$offset + $f]
				if ($w) { $saves++; if (-not $v -or $v[2] -ne $w) { $savesDiff++ } }
			}
			Check ($rp.Ended -and $rp.Records -eq $header.Records -and $offset -ge 0 -and $same -gt 100 -and $diff -eq 0 -and $saves -gt 0 -and $savesDiff -eq 0) `
				"$n movie segment $($m + 1) replayed offline in sync ($same frames equal, $diff different; battery equal at $($saves - $savesDiff) of $saves checks)"
			if ($StockExe) {
				$st = Invoke-MovieReplay $StockExe $movies[$m].FullName $romBytes 'netplay-test.nes' (Join-Path $dir "stock-$k-$m") $otherSav 120 @{} (Join-Path $PSScriptRoot 'movie_trace.lua')
				$ok = 0; $cmp = 0
				for ($f = 0; $f -lt $header.Records -and $offset + $f -lt $Frames; $f++) {
					$cmp++
					$live = $logs[$k].Frames[$offset + $f]
					if ($st.Frames[$f] -and $live -and $st.Frames[$f][1] -eq ($live -split ' ')[0]) { $ok++ }
				}
				Check ($st.Ended -and $st.Records -eq $header.Records -and $cmp -gt 100 -and $ok -eq $cmp) "$n movie segment $($m + 1) plays in sync in stock FCEUX ($ok of $cmp frames)"
			}
		}
		$recs = @([regex]::Matches($text, '(?m)^\|.*$') | ForEach-Object { $_.Value.TrimEnd() })
		$records += ,$recs
		if ($s.StateLoad) {
			$seg = [IO.File]::ReadAllText($movies[1].FullName)
			Check (($seg -match '(?m)^savestate ') -and ($seg -match "(?m)^comment author $([regex]::Escape($names))\r?$")) "$n second movie segment after the host state load"
		}
	}
	if ($records.Count -gt 1 -and $records[0].Count) {
		$cut = $records[0].Count; foreach ($r in $records) { if ($r.Count -lt $cut) { $cut = $r.Count } }
		$same = $true
		for ($k = 1; $k -lt $records.Count; $k++) { if ((($records[$k] | Select-Object -First $cut) -join "`n") -ne (($records[0] | Select-Object -First $cut) -join "`n")) { $same = $false } }
		Check ($same -and $cut -gt 100) "movie input records identical on every peer ($cut frames compared)"
	}
	# Battery saves: only the host writes one.
	for ($k = 0; $k -lt $peerDirs.Count; $k++) {
		$sav = @(Get-ChildItem (Join-Path $peerDirs[$k] 'sav') -Filter '*.sav' -ErrorAction SilentlyContinue)
		if ($s.Peers[$k].Role -eq 'host') { Check ($sav.Count -eq 1) "host wrote its .sav" }
		else { Check ($sav.Count -eq 0) "$($s.Peers[$k].Nick) did not write a .sav" }
	}
	if ($s.RomTransfer) {
		for ($k = 0; $k -lt $peerDirs.Count; $k++) {
			if (-not $s.Peers[$k].NoRom) { continue }
			$got = @(Get-ChildItem (Join-Path $peerDirs[$k] 'received') -File -ErrorAction SilentlyContinue)
			$ok = $got.Count -eq 1 -and ([Convert]::ToBase64String([IO.File]::ReadAllBytes($got[0].FullName)) -eq [Convert]::ToBase64String($romBytes))
			Check $ok "$($s.Peers[$k].Nick) received the ROM into received\ ($($got | ForEach-Object { $_.Name }))"
		}
	}
	if ($s.Rollback) {
		for ($k = 0; $k -lt $logs.Count; $k++) {
			$au = $logs[$k].Audio; $n = $s.Peers[$k].Nick
			$wav = Join-Path $peerDirs[$k] 'netplay.wav'
			$wavSamples = if (Test-Path $wav) { [int64](((Get-Item $wav).Length - 44) / 2) } else { -1 }
			Check ($null -ne $au -and $au.Samples -gt 0 -and $wavSamples -eq $au.Samples -and $au.SilentOutput -eq 0) `
				"$n WAV holds only presented frames' sound ($wavSamples samples, $($au.Samples) presented over $($au.Visible) frames; $($au.Silent) silent frames, $($au.SilentOutput) with output)"
		}
		$rb = ($logs | ForEach-Object { $_.Rollbacks } | Measure-Object -Sum).Sum
		Check ($rb -gt 0) "rollback mode rolled back on mispredicted input ($rb rollbacks in total)"
	}
	if ($s.Encryption) {
		$conn = (($logs | ForEach-Object { $_.Connections }) -join ' | ')
		$tls = $conn -match 'TLS'
		$plainGame = $conn -match 'plaintext gameplay'
		if ($s.Encryption -eq 'data') { Check ($tls -and $plainGame) "Data encryption: TLS lobby, plaintext gameplay ($conn)" }
		else { Check ($tls -and -not $plainGame) "All encryption: everything over (D)TLS ($conn)" }
	} else {
		$conn = (($logs | ForEach-Object { $_.Connections }) -join ' | ')
		Check (($conn -match 'Plaintext') -and -not ($conn -match 'TLS')) "no encryption: plaintext game connections ($conn)"
	}
	if ($s.StateLoad) {
		$loads = @($logs | ForEach-Object { ($_.StateLoads | Select-Object -First 1) })
		Check (($loads | Sort-Object -Unique).Count -eq 1 -and $loads[0] -ge $s.StateLoad) "host state load applied at the same frame everywhere ($($loads -join ', '))"
	}
}
Write-Host ''
if ($failed) { Write-Host "FAILED: $failed of $total checks"; exit 1 } else { Write-Host "ALL PASSED: $total checks"; exit 0 }
