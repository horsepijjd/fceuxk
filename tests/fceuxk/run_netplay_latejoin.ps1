<#
.SYNOPSIS
Late join end to end on Windows: a host with "Allow joins while playing" starts a game with one
guest; a second player and a spectator join while it runs. TCP and UDP, delay-based and rollback.

.DESCRIPTION
Uses the netplay self-test mode (FCEUXK_NETTEST_*, src/fceuxk/netglue.cpp) and the test ROM of
run_netplay_e2e.ps1. The late peers are started once the host's log shows a running game.
Checks per scenario: every peer exits cleanly; the late peers start at a later frame; from its
first frame on, every peer has the host's RAM hash, pads and port mask for every confirmed frame
and the host's battery RAM hash (W lines), so the state and battery came from the host; the
joining player's port appears in the mask; chat lines arrive at the same frame on everyone
running; every automatic movie lists all players as authors (the host's and the first guest's
movie are updated when the third player joins) and holds the host's input records from the
peer's start frame; only the host writes a .sav. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-latejoin'),
	[string[]]$Only = @(),
	[int]$Frames = 900,
	[int]$TimeoutSeconds = 150
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$romBytes = New-TestRom

$scenarios = @(
	@{ Name = 'tcp-delay-latejoin'; Transport = 'tcp'; Rollback = 0; Port = 4201 },
	@{ Name = 'tcp-rollback-latejoin'; Transport = 'tcp'; Rollback = 1; Port = 4203 },
	@{ Name = 'udp-delay-latejoin'; Transport = 'udp'; Rollback = 0; Port = 4205 },
	@{ Name = 'udp-rollback-latejoin'; Transport = 'udp'; Rollback = 1; Port = 4207 }
)
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Only.Count) { $scenarios = @($scenarios | Where-Object { $Only -contains $_.Name }) }

$total = 0; $failed = 0
function Check([bool]$ok, [string]$what) {
	$script:total++
	if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:failed++ }
}

foreach ($s in $scenarios) {
	Write-Host "== $($s.Name)"
	$dir = Join-Path $OutDir $s.Name
	# Carol joins as player 3 and Dave as a spectator while the game runs.
	$peersDef = @(
		@{ Role = 'host'; Nick = 'Alice'; JoinAt = -1 },
		@{ Role = 'guest'; Nick = 'Bob'; JoinAt = -1 },
		@{ Role = 'guest'; Nick = 'Carol'; JoinAt = 200 },
		@{ Role = 'spectator'; Nick = 'Dave'; JoinAt = 320 }
	)
	$peers = @()
	$i = 0
	foreach ($def in $peersDef) {
		if ($def.JoinAt -ge 0) {
			$hit = Wait-FkLog $peers[0].Log "^F $($def.JoinAt) " 60000
			Check ($null -ne $hit) "host reached frame $($def.JoinAt) before $($def.Nick) joins"
		}
		$envs = @{
			FCEUXK_NETTEST = ''; FCEUXK_NETTEST_ROLE = $def.Role; FCEUXK_NETTEST_NICK = $def.Nick
			FCEUXK_NETTEST_TRANSPORT = $s.Transport; FCEUXK_NETTEST_ROLLBACK = $s.Rollback
			FCEUXK_NETTEST_PORT = $s.Port; FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$($s.Port)"
			FCEUXK_NETTEST_PLAYERS = 2; FCEUXK_NETTEST_SPECTATORS = 0; FCEUXK_NETTEST_MAX_PLAYERS = 3
			FCEUXK_NETTEST_LATE_JOIN = 1; FCEUXK_NETTEST_FRAMES = $Frames; FCEUXK_NETTEST_TIMEOUT = $TimeoutSeconds
			FCEUXK_NETTEST_DELAY = $(if ($s.Rollback) { 0 } else { -1 })
		}
		$pd = Join-Path $dir ("{0}-{1}" -f $i, $def.Nick)
		$envs.FCEUXK_NETTEST = Join-Path $pd 'netplay.log'
		$peer = Start-FkPeer -Exe $Exe -Dir $pd -Env $envs -Rom $romBytes
		$peer.Def = $def
		$peers += $peer
		$i++
		Start-Sleep -Milliseconds 300
	}
	$deadline = [DateTime]::Now.AddSeconds($TimeoutSeconds + 30)
	foreach ($p in $peers) {
		$left = [int][Math]::Max(1000, ($deadline - [DateTime]::Now).TotalMilliseconds)
		if (-not $p.Process.WaitForExit($left)) { try { $p.Process.Kill() } catch {}; Write-Host "  (killed $($p.Def.Nick))" }
	}
	Start-Sleep -Milliseconds 500

	$logs = @(); foreach ($p in $peers) { $logs += ,(Read-FkLog $p.Log) }
	$host_ = $logs[0]
	for ($k = 0; $k -lt $logs.Count; $k++) {
		$n = $peers[$k].Def.Nick
		Check ($logs[$k].Done -and $logs[$k].Exit -eq 0) "$n finished and exited cleanly (exit $($logs[$k].Exit), start frame $($logs[$k].StartFrame))"
		if (-not $logs[$k].Done) { $logs[$k].Lines | Select-Object -Last 6 | ForEach-Object { Write-Host "     | $_" } }
	}
	Check ($logs[0].StartFrame -eq 0 -and $logs[1].StartFrame -eq 0) 'host and first guest start at frame 0'
	Check ($logs[2].StartFrame -gt 200 -and $logs[2].Slot -eq 2) "Carol joined the running game as P3 at frame $($logs[2].StartFrame)"
	Check ($logs[3].StartFrame -gt $logs[2].StartFrame -and $logs[3].Slot -eq 4) "Dave joined as a spectator at frame $($logs[3].StartFrame)"

	# Sync with the host from each peer's first frame.
	for ($k = 1; $k -lt $logs.Count; $k++) {
		$from = [Math]::Max(0, $logs[$k].StartFrame)
		$c = Compare-FkFrames $host_ $logs[$k] $from $Frames
		$detail = if ($c.First -ge 0) { " first at $($c.First): $($host_.Frames[$c.First]) vs $($logs[$k].Frames[$c.First])" } else { '' }
		Check ($c.Missing -eq 0 -and $c.Different -eq 0 -and ($Frames - $from) -gt 200) "$($peers[$k].Def.Nick) has the host's RAM hash, pads and mask for frames $from..$($Frames - 1) (missing $($c.Missing), different $($c.Different)$detail)"
		$saveFrames = @($logs[$k].Saves.Keys | Where-Object { $_ -ge $from } | Sort-Object)
		$saveDiff = @($saveFrames | Where-Object { $host_.Saves[$_] -ne $logs[$k].Saves[$_] })
		Check ($saveFrames.Count -ge 3 -and $saveDiff.Count -eq 0) "$($peers[$k].Def.Nick) has the host's battery RAM ($($saveFrames.Count) samples from frame $from, $($saveDiff.Count) different)"
	}
	$joinMask = @($host_.Frames.Keys | Where-Object { $_ -ge $logs[2].StartFrame -and ($host_.Frames[$_] -split ' ')[2] -eq '07' }).Count
	$before = @($host_.Frames.Keys | Where-Object { $_ -lt $logs[2].StartFrame -and ($host_.Frames[$_] -split ' ')[2] -ne '03' }).Count
	Check ($joinMask -gt 200 -and $before -eq 0) "port mask is 03 before Carol joins and 07 afterwards ($joinMask frames with 07)"
	$carolPads = @($host_.Frames.Keys | Where-Object { $_ -ge $logs[2].StartFrame } | ForEach-Object { ($host_.Frames[$_] -split ' ')[1].Substring(4, 2) } | Sort-Object -Unique).Count
	Check ($carolPads -gt 5) "Carol's input reaches port 3 ($carolPads distinct values)"
	Check (@($logs[0].Roster | Where-Object { $_ -eq '2 Carol' }).Count -eq 1 -and @($logs[1].Roster | Where-Object { $_ -eq '2 Carol' }).Count -eq 1) 'host and Bob are told that Carol joined (ROSTER)'

	# Chat: every player says hello 100 frames after starting; everyone running sees it at one frame.
	$hostChat = @($host_.Chat | Where-Object { $_ -match 'hello from P\d' })
	Check ($hostChat.Count -eq 3) "host saw three hello lines ($($hostChat -join '; '))"
	for ($k = 1; $k -lt $logs.Count; $k++) {
		$from = $logs[$k].StartFrame
		$want = @($hostChat | Where-Object { [int](($_ -split ' ')[0]) -ge $from })
		$got = @($logs[$k].Chat | Where-Object { $_ -match 'hello from P\d' })
		Check ((($got -join '|') -eq ($want -join '|')) -and $got.Count -gt 0) "$($peers[$k].Def.Nick) got the chat lines from its start frame on at the host's frames ($($got -join '; '))"
	}

	# Movies: authors include everyone who played; input records match the host's from the start frame.
	$hostMovie = Get-FkMovies $peers[0].Dir | Select-Object -Last 1
	$hostRecords = if ($hostMovie) { @([regex]::Matches([IO.File]::ReadAllText($hostMovie.FullName), '(?m)^\|.*$') | ForEach-Object { $_.Value.TrimEnd() }) } else { @() }
	for ($k = 0; $k -lt $peers.Count; $k++) {
		$n = $peers[$k].Def.Nick
		$movies = Get-FkMovies $peers[$k].Dir
		Check ($movies.Count -eq 1) "$n has one automatic movie (found $($movies.Count))"
		if (-not $movies.Count) { continue }
		$text = [IO.File]::ReadAllText($movies[0].FullName)
		$authors = if ($text -match '(?m)^comment author (.*?)\r?$') { $Matches[1] } else { '' }
		Check ($authors -eq 'Alice, Bob, Carol') "$n movie: comment author $authors"
		# Players in the game from the start record from the host's power-on (battery as saveram);
		# the late joiner from the host's state.
		if ($logs[$k].StartFrame -eq 0) {
			Check (-not ($text -match '(?m)^savestate ') -and ($text -match '(?m)^saveram ')) "$n movie starts from power-on with saveram"
		} else {
			Check ($text -match '(?m)^savestate ') "$n movie starts from a savestate (late join)"
		}
		$records = @([regex]::Matches($text, '(?m)^\|.*$') | ForEach-Object { $_.Value.TrimEnd() })
		$from = $logs[$k].StartFrame
		$cut = [Math]::Min($records.Count, $hostRecords.Count - $from)
		$same = $cut -gt 200 -and ((($records | Select-Object -First $cut) -join "`n") -eq (($hostRecords | Select-Object -Skip $from -First $cut) -join "`n"))
		Check $same "$n movie holds the host's input records from frame $from ($cut compared)"
		$subs = @([regex]::Matches($text, '(?m)^subtitle \d+ \S+: hello from P\d') | ForEach-Object { $_.Value.Trim() })
		Check ($subs.Count -ge 1) "$n movie: chat subtitles ($($subs -join '; '))"
		$sav = @(Get-ChildItem (Join-Path $peers[$k].Dir 'sav') -Filter '*.sav' -ErrorAction SilentlyContinue)
		if ($k -eq 0) { Check ($sav.Count -eq 1) 'host wrote its .sav' } else { Check ($sav.Count -eq 0) "$n did not write a .sav" }
	}
	if ($s.Rollback) {
		$rb = ($logs | ForEach-Object { $_.Rollbacks } | Measure-Object -Sum).Sum
		Check ($rb -gt 0) "rollback mode rolled back ($rb rollbacks in total)"
	}
}
Write-Host ''
if ($failed) { Write-Host "FAILED: $failed of $total checks"; exit 1 } else { Write-Host "ALL PASSED: $total checks"; exit 0 }
