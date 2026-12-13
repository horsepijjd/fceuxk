<#
.SYNOPSIS
AVI recording during rollback netplay (Win32): both peers of a rollback game record an AVI
(FCEUXK_NETTEST_AVI=1), the host as OpenDML and the guest as a classic AVI, PCM audio. Rollback
re-runs frames silently; the recordings must hold exactly the presented frames.

.DESCRIPTION
Each peer accepts the video codec dialog with its default (uncompressed). After the game the
AVI is checked with tests/fceuxk-avi/fk_avi_check.exe (built here if missing) and compared with
the self-test's count of presented frames and their sound samples (AUDIO line):
video frames (packets and dwLength) = presented frames, audio dwLength = presented samples,
no output from silent frames, the AVI's PCM data is byte for byte the WAV recorded at the same time
(FCEUXK_NETTEST_WAV=1, which earlier tests checked against the presented frames), and rollbacks
happened while recording.
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-avi'),
	[ValidateSet('tcp', 'udp')][string]$Transport = 'udp',
	[int]$Frames = 600,
	[int]$Port = 4261,
	[string]$VcVars = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvarsall.bat'
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:fails++ } }

# PCM payload of the audio stream (chunks "01wb" in RIFF/LIST containers, AVIX included), in order.
function Get-AviAudio([string]$path) {
	$bytes = [IO.File]::ReadAllBytes($path)
	$out = New-Object IO.MemoryStream
	$stack = New-Object System.Collections.Stack
	$pos = 0; $end = $bytes.Length
	$walk = {
		param([int64]$from, [int64]$to)
		$p = $from
		while ($p + 8 -le $to) {
			$id = [Text.Encoding]::ASCII.GetString($bytes, [int]$p, 4)
			$size = [BitConverter]::ToUInt32($bytes, [int]($p + 4))
			if ($id -eq 'RIFF' -or $id -eq 'LIST') { & $walk ($p + 12) ([Math]::Min($to, $p + 8 + $size)) }
			elseif ($id -eq '01wb') { $out.Write($bytes, [int]($p + 8), [int]$size) }
			$p += 8 + $size + ($size % 2)
		}
	}
	& $walk 0 $end
	return ,$out.ToArray()
}
$arch = if ((Split-Path -Leaf $Exe) -eq 'fceux64.exe') { 'x64' } else { 'x86' }
$aviDir = Join-Path $PSScriptRoot '..\fceuxk-avi'
$checker = Join-Path $aviDir "build\$arch\fk_avi_check.exe"
if (-not (Test-Path $checker)) {
	$null = New-Item -ItemType Directory -Force -Path (Split-Path $checker)
	cmd /c "`"$VcVars`" $arch >nul && cl /nologo /EHsc /O2 /MT /W3 /Fo`"$(Split-Path $checker)\\`" /Fe`"$checker`" `"$(Join-Path $aviDir 'fk_avi_check.cpp')`"" | Out-Null
}
Check (Test-Path $checker) "fk_avi_check.exe ($checker)"

# Base configuration with the AVI options per peer.
$b = Start-FkPeer -Exe $Exe -Dir (Join-Path $OutDir 'base') -NoRom
$null = Wait-FkMainWindow $b.Process; Start-Sleep -Milliseconds 800; $null = Stop-FkPeer $b
$base = @(Get-Content (Join-Path $OutDir 'base\fceux.cfg') | Where-Object { $_ -notmatch '^"?fkAvi(OpenDML|AcmCompression)"?\s' })

$peers = @()
foreach ($def in @(@{ Role = 'host'; Nick = 'Alice'; OpenDml = 1 }, @{ Role = 'guest'; Nick = 'Bob'; OpenDml = 0 })) {
	$pd = Join-Path $OutDir $def.Nick
	$cfg = $base + @("fkAviOpenDML $($def.OpenDml)", 'fkAviAcmCompression 0')
	$envs = @{ FCEUXK_NETTEST = (Join-Path $pd 'netplay.log'); FCEUXK_NETTEST_ROLE = $def.Role; FCEUXK_NETTEST_NICK = $def.Nick
		FCEUXK_NETTEST_TRANSPORT = $Transport; FCEUXK_NETTEST_ROLLBACK = 1; FCEUXK_NETTEST_DELAY = 0; FCEUXK_NETTEST_PORT = $Port
		FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$Port"; FCEUXK_NETTEST_FRAMES = $Frames; FCEUXK_NETTEST_AVI = 1; FCEUXK_NETTEST_WAV = 1 }
	$p = Start-FkPeer -Exe $Exe -Dir $pd -Env $envs -Config $cfg
	$p.Def = $def
	$peers += $p
	Start-Sleep -Milliseconds 300
}
# The video codec dialogs appear when each game starts; accept the default.
foreach ($p in $peers) {
	$vcm = Get-FkWindow $p.Process 'Video Compression' 60000
	Check ($vcm -ne [IntPtr]::Zero) "$($p.Def.Nick): the video codec dialog appeared"
	if ($vcm -ne [IntPtr]::Zero) { [void][FkTestUi]::PostMessage($vcm, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero) }
}
foreach ($p in $peers) { if (-not $p.Process.WaitForExit(180000)) { try { $p.Process.Kill() } catch {}; Write-Host "  (killed $($p.Def.Nick))" } }

$logs = @($peers | ForEach-Object { Read-FkLog $_.Log })
$c = Compare-FkFrames $logs[0] $logs[1] 0 $Frames
Check ($logs[0].Done -and $logs[1].Done -and $c.Different -eq 0 -and $c.Missing -eq 0) "rollback game in sync (exit $($logs[0].Exit)/$($logs[1].Exit))"
$rb = ($logs | ForEach-Object { $_.Rollbacks } | Measure-Object -Sum).Sum
Check ($rb -gt 0 -and ($logs | ForEach-Object { $_.Audio.Silent } | Measure-Object -Sum).Sum -gt 0) "rollbacks re-ran frames silently while recording ($rb rollbacks)"
for ($k = 0; $k -lt $peers.Count; $k++) {
	$n = $peers[$k].Def.Nick; $au = $logs[$k].Audio
	$avi = Join-Path $peers[$k].Dir 'netplay.avi'
	Check ((Test-Path $avi) -and $au) "$n wrote netplay.avi ($(if (Test-Path $avi) { (Get-Item $avi).Length } else { 0 }) bytes; presented $($au.Visible) frames, $($au.Samples) samples, $($au.Silent) silent frames)"
	if (-not (Test-Path $avi) -or -not $au) { continue }
	$out = @(& $checker $avi)
	$out | ForEach-Object { Write-Host "     | $_" }
	Check ($LASTEXITCODE -eq 0) "$n AVI structure is valid"
	$streams = @($out | ForEach-Object { if ($_ -match 'stream (\d+) (\S+) handler \S*: (\d+) packets, dwLength (\d+)') { @{ Type = $Matches[2]; Packets = [int64]$Matches[3]; Length = [int64]$Matches[4] } } })
	$video = $streams | Where-Object { $_.Type -eq 'vids' } | Select-Object -First 1
	$audio = $streams | Where-Object { $_.Type -eq 'auds' } | Select-Object -First 1
	Check ($video -and $video.Packets -eq $au.Visible -and $video.Length -eq $au.Visible) "$n video frames = presented frames ($($video.Packets) packets, dwLength $($video.Length), presented $($au.Visible))"
	Check ($audio -and $audio.Length -eq $au.Samples) "$n audio samples = presented samples (dwLength $($audio.Length), presented $($au.Samples))"
	Check ($au.SilentOutput -eq 0) "$n silent frames produced no picture or sound ($($au.SilentOutput))"
	$pcm = Get-AviAudio $avi
	$wav = Join-Path $peers[$k].Dir 'netplay.wav'
	$wavBytes = if (Test-Path $wav) { [IO.File]::ReadAllBytes($wav) } else { @() }
	$wavPcm = if ($wavBytes.Length -gt 44) { $wavBytes[44..($wavBytes.Length - 1)] } else { @() }
	$same = $pcm.Length -eq $wavPcm.Length -and $pcm.Length -gt 0 -and [Convert]::ToBase64String($pcm) -eq [Convert]::ToBase64String([byte[]]$wavPcm)
	Check $same "$n AVI audio is the WAV recording byte for byte ($($pcm.Length) bytes vs $($wavPcm.Length))"
	Check (((Get-Content $peers[$k].Log) -match '^AVI .*netplay\.avi').Count -eq 1) "$n recording started with the game"
}
Write-Host ''
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
