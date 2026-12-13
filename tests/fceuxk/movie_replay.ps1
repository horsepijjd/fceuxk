# Offline movie replay for the end-to-end tests (dot-source this file).
# Runs in Windows PowerShell 5.1 and PowerShell 7.
#
# Invoke-MovieReplay plays an .fm2 in a fresh FCEUXK (Win32) instance: its own scratch folder with
# a copy of the executable, the ROM and a different battery save than any player had (the movie
# must bring its own saveram; $files adds more, e.g. disksys.rom and an FDS disk save), started as "fceux -playmovie <movie> <rom>" with
# FCEUXK_MOVIE_TRACE. The instance logs "F <record> <crc32 RAM+battery> <fnv1a RAM> <fnv1a battery>" after every
# movie frame (src/fceuxk/hooks.cpp) and "END <records>" when the movie finished.
# With -lua <movie_trace.lua> any FCEUX build can replay (stock FCEUX 2.8.1): only the RAM hash.
# Returns @{ Frames = @{ record -> @(crc, fnv, fnvBattery) }; Ended = bool; Records = int }.

function Invoke-MovieReplay([string]$exe, [string]$movie, [byte[]]$romBytes, [string]$romName, [string]$dir,
	[byte[]]$sav = $null, [int]$seconds = 120, [hashtable]$files = @{}, [string]$lua = '') {
	if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
	$null = New-Item -ItemType Directory -Path $dir, (Join-Path $dir 'roms'), (Join-Path $dir 'sav'), (Join-Path $dir 'movies')
	Get-ChildItem (Split-Path $exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' -and $_.Name -ne 'kailleraclient.dll' } |
		Copy-Item -Destination $dir
	$testExe = Join-Path $dir (Split-Path $exe -Leaf)
	$rom = Join-Path $dir "roms\$romName"
	[IO.File]::WriteAllBytes($rom, $romBytes)
	foreach ($name in $files.Keys) { [IO.File]::WriteAllBytes((Join-Path $dir $name), [byte[]]$files[$name]) }
	if ($sav) { [IO.File]::WriteAllBytes((Join-Path $dir ('sav\' + [IO.Path]::GetFileNameWithoutExtension($romName) + '.sav')), $sav) }
	$copy = Join-Path $dir 'movies\replay.fm2'
	Copy-Item -LiteralPath $movie -Destination $copy
	$trace = Join-Path $dir 'replay-trace.txt'
	$argList = "-playmovie `"$copy`" `"$rom`""
	if ($lua) {
		# Any FCEUX (stock 2.8.1 too): movie_trace.lua writes the RAM hashes.
		$env:FCEUXK_LUA_TRACE = $trace
		$argList = "-lua `"$lua`" " + $argList
	} else {
		$env:FCEUXK_MOVIE_TRACE = $trace
	}
	try { $p = Start-Process -FilePath $testExe -ArgumentList $argList -WorkingDirectory $dir -PassThru }
	finally { Remove-Item Env:FCEUXK_MOVIE_TRACE, Env:FCEUXK_LUA_TRACE -ErrorAction SilentlyContinue }
	$end = [DateTime]::Now.AddSeconds($seconds)
	$ended = $false
	while ([DateTime]::Now -lt $end -and -not $p.HasExited) {
		if ((Test-Path $trace) -and ((Get-Content -Raw $trace) -match '(?m)^END ')) { $ended = $true; break }
		Start-Sleep -Milliseconds 250
	}
	if (-not $p.HasExited) {
		[void]$p.CloseMainWindow()
		if (-not $p.WaitForExit(10000)) { $p.Kill() }
	}
	$frames = @{}
	$records = -1
	if (Test-Path $trace) {
		foreach ($line in [IO.File]::ReadAllLines($trace)) {
			$f = $line.Split(' ')
			if ($f[0] -eq 'F' -and $f.Count -ge 5) { $frames[[int]$f[1]] = @($f[2], $f[3], $f[4]) }
			elseif ($f[0] -eq 'F' -and $f.Count -eq 3) { $frames[[int]$f[1]] = @('', $f[2], '') }   # movie_trace.lua
			elseif ($f[0] -eq 'END') { $records = [int]$f[1] }
		}
	}
	return @{ Frames = $frames; Ended = $ended; Records = $records }
}

# Movie header facts: savestate / saveram present, RAM init option and seed, record count.
function Get-MovieHeader([string]$path) {
	$text = [IO.File]::ReadAllText($path)
	return @{
		Savestate = $text -match '(?m)^savestate '
		Saveram = $text -match '(?m)^saveram '
		RamInit = if ($text -match '(?m)^RAMInitOption (-?\d+)') { [int]$Matches[1] } else { $null }
		RamSeed = if ($text -match '(?m)^RAMInitSeed (-?\d+)') { [int64]$Matches[1] } else { $null }
		Records = ([regex]::Matches($text, '(?m)^\|\d+\|')).Count
	}
}
