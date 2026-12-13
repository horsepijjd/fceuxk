<#
.SYNOPSIS
  End-to-end AVI recording check against a built fceux.exe / fceux64.exe.

.DESCRIPTION
  1. Opens File > AVI/Wav > Advanced AVI Options... through its menu command,
     checks the defaults (all on), turns OpenDML and ACM compression off,
     exits, restarts and checks that the settings were saved in fceux.cfg.
  2. Records with -avi/-avicapture in that mode (classic AVI, PCM: only the
     video compressor dialog appears and is accepted with its default).
  3. Restores all options to on, records again (OpenDML, ACM dialog accepted
     with its default PCM format).
  4. For each -AudioTags format tag, records with that ACM codec chosen without
     the selector (FCEUXK_AVI_TEST_AUDIO_TAG picks the highest bitrate the
     codec offers for the sound rate), dwStart on and off, and checks the
     format tag, the codec delay compensation (video dwStart, or the held
     frames) and that the audio decodes through ACM to the header's length.
     -AcmDriver loads an .acm file for the emulator process only
     (FCEUXK_AVI_TEST_ACM_DRIVER), for codecs not installed system-wide.
  5. Rate lock: during a recording, opens Config > Sound, checks the sample
     rate list is disabled, forces a rate change through the dialog and
     checks it is refused; after the recording the list is enabled again.
  Each recording is validated with fk_avi_check.exe (build it with
  run-tests.ps1 first). The emulator's fceux.cfg is backed up and restored.

.EXAMPLE
  .\e2e-fceux.ps1 -Exe ..\..\vc\x64\Release\fceux64.exe -Rom C:\roms\test.nes -AudioTags 2000 -AcmDriver C:\codecs\x64\AC3ACM.acm
  .\e2e-fceux.ps1 -Exe ..\..\vc\Win32\Release\fceux.exe -Rom C:\roms\test.nes -AudioTags 0055,2000 -AcmDriver C:\codecs\x86\AC3ACM.acm
#>
param(
	[Parameter(Mandatory = $true)] [string] $Exe,
	[Parameter(Mandatory = $true)] [string] $Rom,
	[int] $Frames = 600,
	[string] $OutDir = '',
	[string] $Checker = '',
	[string[]] $AudioTags = @(),
	[string] $AcmDriver = '',
	[switch] $SkipBasic
)

$ErrorActionPreference = 'Stop'
# -File passes '0055,2000' as one string.
$AudioTags = @($AudioTags | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { $_.Trim().PadLeft(4, '0') })
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Rom = (Resolve-Path -LiteralPath $Rom).Path
if (-not $OutDir) { $OutDir = Join-Path $here 'out' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
if (-not $Checker) {
	$arch = if ((Split-Path -Leaf $Exe) -eq 'fceux64.exe') { 'x64' } else { 'x86' }
	$Checker = Join-Path $here "build\$arch\fk_avi_check.exe"
}
if (-not (Test-Path -LiteralPath $Checker)) { throw "fk_avi_check.exe not found: $Checker (run run-tests.ps1)" }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class FkWin {
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
	[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr dlg, int id);
	[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
	[DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr hwnd, System.Text.StringBuilder text, int max);
}
'@

$WM_COMMAND = 0x0111; $WM_CLOSE = 0x0010; $BM_GETCHECK = 0x00F0; $BM_SETCHECK = 0x00F1
$IDOK = 1; $ID_FK_AVI_ADVANCED = 46020
$IDC = @{ OpenDML = 46401; Acm = 46402; DwStart = 46403 }
$failures = 0
function Fail([string] $m) { Write-Host "  FAIL $m"; $script:failures++ }

function Wait-Window([string] $title, [System.Diagnostics.Process] $proc, [int] $ms = 15000) {
	$sw = [Diagnostics.Stopwatch]::StartNew()
	while ($sw.ElapsedMilliseconds -lt $ms) {
		$h = [FkWin]::FindWindow([NullString]::Value, $title)
		if ($h -ne [IntPtr]::Zero) {
			$procId = 0; [void][FkWin]::GetWindowThreadProcessId($h, [ref]$procId)
			if ($procId -eq $proc.Id) { return $h }
		}
		if ($proc.HasExited) { return [IntPtr]::Zero }
		Start-Sleep -Milliseconds 100
	}
	return [IntPtr]::Zero
}

function Wait-Main([System.Diagnostics.Process] $proc) {
	$sw = [Diagnostics.Stopwatch]::StartNew()
	while ($sw.ElapsedMilliseconds -lt 15000) {
		$proc.Refresh()
		if ($proc.MainWindowHandle -ne [IntPtr]::Zero) { return $proc.MainWindowHandle }
		Start-Sleep -Milliseconds 100
	}
	throw 'FCEUX main window did not appear'
}

function Stop-Fceux([System.Diagnostics.Process] $proc, [IntPtr] $main) {
	[void][FkWin]::PostMessage($main, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	if (-not $proc.WaitForExit(15000)) { $proc.Kill(); Fail 'FCEUX did not exit on WM_CLOSE' }
}

# Opens the dialog, returns the current states and optionally applies new ones.
function Use-AdvancedDialog([hashtable] $set) {
	$proc = Start-Process -FilePath $Exe -ArgumentList "`"$Rom`"" -PassThru
	$main = Wait-Main $proc
	Start-Sleep -Milliseconds 500
	[void][FkWin]::PostMessage($main, $WM_COMMAND, [IntPtr]$ID_FK_AVI_ADVANCED, [IntPtr]::Zero)
	$dlg = Wait-Window 'Advanced AVI Options' $proc
	if ($dlg -eq [IntPtr]::Zero) { Fail 'Advanced AVI Options dialog did not open'; Stop-Fceux $proc $main; return $null }
	$state = @{}
	foreach ($k in $IDC.Keys) {
		$state[$k] = [int][FkWin]::SendMessage([FkWin]::GetDlgItem($dlg, $IDC[$k]), $BM_GETCHECK, [IntPtr]::Zero, [IntPtr]::Zero) -eq 1
	}
	if ($set) {
		foreach ($k in $set.Keys) {
			[void][FkWin]::SendMessage([FkWin]::GetDlgItem($dlg, $IDC[$k]), $BM_SETCHECK, [IntPtr]([int]$set[$k]), [IntPtr]::Zero)
		}
	}
	[void][FkWin]::SendMessage($dlg, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
	Start-Sleep -Milliseconds 300
	Stop-Fceux $proc $main
	return $state
}

function Format-State($s) { ($IDC.Keys | Sort-Object | ForEach-Object { "$_=$($s[$_])" }) -join ' ' }

function Record([string] $name, [bool] $expectAcmDialog, [scriptblock] $during = $null, [int] $frames = $Frames) {
	$avi = Join-Path $OutDir $name
	Remove-Item -LiteralPath $avi -ErrorAction SilentlyContinue
	$proc = Start-Process -FilePath $Exe -ArgumentList "-avi `"$avi`" -avicapture $frames `"$Rom`"" -PassThru
	$vcm = Wait-Window 'Video Compression' $proc
	if ($vcm -eq [IntPtr]::Zero) { Fail "$name : video compressor dialog did not appear" }
	else { [void][FkWin]::PostMessage($vcm, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero) }
	$acm = Wait-Window 'AVI Audio Compression' $proc 4000
	if ($expectAcmDialog) {
		if ($acm -eq [IntPtr]::Zero) { Fail "$name : ACM dialog did not appear" }
		else { [void][FkWin]::PostMessage($acm, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero) }
	} elseif ($acm -ne [IntPtr]::Zero) {
		Fail "$name : ACM dialog appeared with ACM compression off"
		[void][FkWin]::PostMessage($acm, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
	}
	if ($during) { & $during $proc }
	if (-not $proc.WaitForExit(120000)) {
		$proc.Refresh(); Stop-Fceux $proc $proc.MainWindowHandle
		Fail "$name : -avicapture $Frames did not exit FCEUX"
	}
	if (-not (Test-Path -LiteralPath $avi)) { Fail "$name : no AVI written"; return }
	$script:lastCheck = & $Checker $avi
	$script:lastCheck | Out-Host
	if ($LASTEXITCODE -ne 0) { Fail "$name : fk_avi_check reported errors" }
	return $avi
}

$cfg = Join-Path (Split-Path -Parent $Exe) 'fceux.cfg'
$backup = "$cfg.fk-e2e-backup"
$hadCfg = Test-Path -LiteralPath $cfg
if ($hadCfg) { Copy-Item -LiteralPath $cfg -Destination $backup -Force; Remove-Item -LiteralPath $cfg }
$IDC_SOUND_RATE = 200; $MENU_SOUND = 40042; $CB_GETCURSEL = 0x0147; $CB_SETCURSEL = 0x014E; $CBN_SELENDOK = 9
if ($AcmDriver) {
	$AcmDriver = (Resolve-Path -LiteralPath $AcmDriver).Path
	$env:FCEUXK_AVI_TEST_ACM_DRIVER = $AcmDriver
	$env:FK_AVI_ACM_DRIVERS = $AcmDriver
}

function Stream-Line([string] $prefix) { ($script:lastCheck | Where-Object { $_ -match "^\s+stream $prefix" } | Select-Object -First 1) }
function Window-Text([IntPtr] $h) { $sb = New-Object System.Text.StringBuilder 256; [void][FkWin]::GetWindowText($h, $sb, 256); $sb.ToString() }

# Opens Config > Sound while a recording runs and tries to change the rate.
$rateLockCheck = {
	param($proc)
	Start-Sleep -Milliseconds 1500
	$proc.Refresh(); $main = $proc.MainWindowHandle
	[void][FkWin]::PostMessage($main, $WM_COMMAND, [IntPtr]$MENU_SOUND, [IntPtr]::Zero)
	$sw = [Diagnostics.Stopwatch]::StartNew(); $dlg = [IntPtr]::Zero
	while ($sw.ElapsedMilliseconds -lt 8000 -and $dlg -eq [IntPtr]::Zero) {
		$dlg = [FkWin]::FindWindow([NullString]::Value, 'Sound Configuration - rate locked while recording AVI/WAV')
		if ($dlg -eq [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
	}
	if ($dlg -eq [IntPtr]::Zero) { Fail 'rate lock: the Sound Configuration dialog does not show the rate lock during recording'; return }
	$combo = [FkWin]::GetDlgItem($dlg, $IDC_SOUND_RATE)
	if ([FkWin]::IsWindowEnabled($combo)) { Fail 'rate lock: the sample rate list is enabled during recording' }
	$before = [int][FkWin]::SendMessage($combo, $CB_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero)
	$other = if ($before -eq 2) { 3 } else { 2 }
	[void][FkWin]::SendMessage($combo, $CB_SETCURSEL, [IntPtr]$other, [IntPtr]::Zero)
	$wparam = [IntPtr]((($CBN_SELENDOK -shl 16) -bor $IDC_SOUND_RATE))
	[void][FkWin]::PostMessage($dlg, $WM_COMMAND, $wparam, $combo)
	$box = Wait-Window 'Sound Configuration' $proc 5000
	$during = [int][FkWin]::SendMessage($combo, $CB_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero)
	if ($box -eq [IntPtr]::Zero) { Fail 'rate lock: no message explains the refused rate change' }
	else {
		Write-Host "  message box: '$(Window-Text $box)', selection while shown $during"
		# A message box with only OK closes on WM_CLOSE (it ignores a posted IDOK command).
		[void][FkWin]::PostMessage($box, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	}
	$sw = [Diagnostics.Stopwatch]::StartNew()
	while ($sw.ElapsedMilliseconds -lt 3000 -and [FkWin]::FindWindow([NullString]::Value, 'Sound Configuration') -ne [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
	Start-Sleep -Milliseconds 300
	$after = [int][FkWin]::SendMessage($combo, $CB_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero)
	Write-Host "  rate lock: list disabled, forced selection $other refused, selection $before -> $after"
	if ($after -ne $before) { Fail 'rate lock: the rate selection changed during recording' }
	[void][FkWin]::PostMessage($dlg, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
}

try {
  if (-not $SkipBasic) {
	Write-Host '[dialog] defaults and persistence'
	$s = Use-AdvancedDialog @{ OpenDML = $false; Acm = $false }
	if ($s) {
		Write-Host "  initial: $(Format-State $s)"
		if (-not ($s.OpenDML -and $s.Acm -and $s.DwStart)) { Fail 'defaults are not all on' }
	}
	$s = Use-AdvancedDialog $null
	if ($s) {
		Write-Host "  after restart: $(Format-State $s)"
		if ($s.OpenDML -or $s.Acm -or -not $s.DwStart) { Fail 'OpenDML=off Acm=off DwStart=on was not saved' }
	}

	Write-Host '[record] classic AVI, PCM'
	$a = Record 'fk_e2e_classic.avi' $false

	[void](Use-AdvancedDialog @{ OpenDML = $true; Acm = $true; DwStart = $true })
	Write-Host '[record] OpenDML, ACM dialog (default PCM)'
	$b = Record 'fk_e2e_opendml.avi' $true
  }

	foreach ($tag in $AudioTags) {
		$packets = @{}
		foreach ($dw in $true, $false) {
			[void](Use-AdvancedDialog @{ OpenDML = $true; Acm = $true; DwStart = $dw })
			$mode = if ($dw) { 'dwstart' } else { 'hold' }
			Write-Host "[record] ACM format tag 0x$tag chosen without the selector, $mode"
			$env:FCEUXK_AVI_TEST_AUDIO_TAG = $tag
			try { $avi = Record "fk_e2e_acm_$($tag)_$mode.avi" $false } finally { Remove-Item Env:FCEUXK_AVI_TEST_AUDIO_TAG }
			if (-not $avi) { continue }
			$audio = Stream-Line '1 auds'; $video = Stream-Line '0 vids'
			if ($audio -notmatch ('format 0x' + $tag.PadLeft(4, '0').ToLower() + ' ')) { Fail "tag $tag : the audio stream is not format 0x$tag ($audio)" }
			if ($video -match 'vids handler \S+: (\d+) packets, dwLength \d+, dwStart (\d+)') {
				$packets[$mode] = [int]$Matches[1]; $start = [int]$Matches[2]
				Write-Host "  video: $($Matches[1]) frames, dwStart $start"
				if ($dw -and $start -lt 1) { Fail "tag $tag : dwStart is 0, the codec delay was not compensated" }
				if (-not $dw -and $start -ne 0) { Fail "tag $tag : dwStart is $start with Use dwStart off" }
				if ($dw) { $script:compFrames = $start }
			} else { Fail "tag $tag : no video stream line" }
		}
		if ($packets.Count -eq 2) {
			$held = $packets['hold'] - $packets['dwstart']
			Write-Host "  held frames with Use dwStart off: $held (dwStart with it on: $script:compFrames)"
			if ($held -ne $script:compFrames) { Fail "tag $tag : $held held frames, expected $script:compFrames" }
		}
	}

	Write-Host '[rate lock] change the sound rate during a recording'
	[void](Use-AdvancedDialog @{ OpenDML = $true; Acm = $false; DwStart = $true })
	$r = Record 'fk_e2e_ratelock.avi' $false $rateLockCheck 900
	if ($r) {
		$audio = Stream-Line '1 auds'
		Write-Host "  $audio"
	}
	# After the recording the rate can change again.
	$proc = Start-Process -FilePath $Exe -ArgumentList "`"$Rom`"" -PassThru
	$main = Wait-Main $proc
	Start-Sleep -Milliseconds 500
	[void][FkWin]::PostMessage($main, $WM_COMMAND, [IntPtr]$MENU_SOUND, [IntPtr]::Zero)
	$dlg = Wait-Window 'Sound Configuration' $proc 8000
	Start-Sleep -Milliseconds 700
	if ($dlg -eq [IntPtr]::Zero) { Fail 'rate lock: Sound Configuration did not open without recording' }
	elseif (-not [FkWin]::IsWindowEnabled([FkWin]::GetDlgItem($dlg, $IDC_SOUND_RATE))) { Fail 'rate lock: the rate list stays disabled without recording' }
	else { Write-Host '  without recording: rate list enabled' }
	Stop-Fceux $proc $main
}
finally {
	if ($hadCfg) { Move-Item -LiteralPath $backup -Destination $cfg -Force }
	else { Remove-Item -LiteralPath $cfg -ErrorAction SilentlyContinue }
}
if ($failures) { Write-Host "FAILED: $failures check(s)"; exit 1 }
Write-Host 'PASSED'
