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
  Each recording is validated with fk_avi_check.exe (build it with
  run-tests.ps1 first). The emulator's fceux.cfg is backed up and restored.

.EXAMPLE
  .\e2e-fceux.ps1 -Exe ..\..\vc\x64\Release\fceux64.exe -Rom C:\roms\test.nes
#>
param(
	[Parameter(Mandatory = $true)] [string] $Exe,
	[Parameter(Mandatory = $true)] [string] $Rom,
	[int] $Frames = 600,
	[string] $OutDir = '',
	[string] $Checker = ''
)

$ErrorActionPreference = 'Stop'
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

function Record([string] $name, [bool] $expectAcmDialog) {
	$avi = Join-Path $OutDir $name
	Remove-Item -LiteralPath $avi -ErrorAction SilentlyContinue
	$proc = Start-Process -FilePath $Exe -ArgumentList "-avi `"$avi`" -avicapture $Frames `"$Rom`"" -PassThru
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
	if (-not $proc.WaitForExit(120000)) {
		$proc.Refresh(); Stop-Fceux $proc $proc.MainWindowHandle
		Fail "$name : -avicapture $Frames did not exit FCEUX"
	}
	if (-not (Test-Path -LiteralPath $avi)) { Fail "$name : no AVI written"; return }
	& $Checker $avi | Out-Host
	if ($LASTEXITCODE -ne 0) { Fail "$name : fk_avi_check reported errors" }
	return $avi
}

$cfg = Join-Path (Split-Path -Parent $Exe) 'fceux.cfg'
$backup = "$cfg.fk-e2e-backup"
$hadCfg = Test-Path -LiteralPath $cfg
if ($hadCfg) { Copy-Item -LiteralPath $cfg -Destination $backup -Force; Remove-Item -LiteralPath $cfg }
try {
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
finally {
	if ($hadCfg) { Move-Item -LiteralPath $backup -Destination $cfg -Force }
	else { Remove-Item -LiteralPath $cfg -ErrorAction SilentlyContinue }
}
if ($failures) { Write-Host "FAILED: $failures check(s)"; exit 1 }
Write-Host 'PASSED'
