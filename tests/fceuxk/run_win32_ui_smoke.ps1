<#
.SYNOPSIS
Win32 UI smoke test for the FCEUXK core features: window title, Netplay menu dialogs, fceux.cfg
persistence, automatic offline movie, and the chat prompt (WM_CHAR/Enter routing into the fm2).
Uses an isolated copy of the executable (see run_selftest.ps1). Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-uismoke')
)
$ErrorActionPreference = 'Stop'
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class FkUser32 {
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
	[DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
}
'@
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }
function Title([IntPtr]$h) { $sb = New-Object Text.StringBuilder 512; [void][FkUser32]::GetWindowText($h, $sb, 512); $sb.ToString() }
function WaitWindow([string]$title, [int]$ms = 5000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do { $h = [FkUser32]::FindWindow([NullString]::Value, $title); if ($h -ne [IntPtr]::Zero) { return $h }; Start-Sleep -Milliseconds 100 } while ([DateTime]::Now -lt $end)
	return [IntPtr]::Zero
}
$WM_COMMAND = 0x111; $WM_CLOSE = 0x10; $WM_CHAR = 0x102; $WM_KEYDOWN = 0x100; $BM_CLICK = 0xF5

# Reuse the self-test's fixture builder by running it into our folder first (it exits by itself).
& (Join-Path $PSScriptRoot 'run_selftest.ps1') -Exe $Exe -OutDir $OutDir | Out-Null
$testExe = Join-Path $OutDir (Split-Path $Exe -Leaf)
$game = Join-Path $OutDir 'fixture.nes'
Get-ChildItem (Join-Path $OutDir 'movies') | Remove-Item -Force
Remove-Item (Join-Path $OutDir 'fceux.cfg') -ErrorAction SilentlyContinue

function Start-Emu {
	$p = Start-Process -FilePath $testExe -ArgumentList "`"$game`"" -WorkingDirectory $OutDir -PassThru
	$end = [DateTime]::Now.AddSeconds(15)
	while ($p.MainWindowHandle -eq [IntPtr]::Zero -and [DateTime]::Now -lt $end) { Start-Sleep -Milliseconds 200; $p.Refresh() }
	Start-Sleep -Seconds 2
	return $p
}
function Stop-Emu($p) {
	[void][FkUser32]::PostMessage($p.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	if (-not $p.WaitForExit(15000)) { $p.Kill(); Check $false 'emulator closed' }
}
$p = Start-Emu
$main = $p.MainWindowHandle
Check ((Title $main) -like 'FCEUXK 0.1 core 2.8.1*: fixture*') "main window title '$(Title $main)'"

[void][FkUser32]::PostMessage($main, $WM_COMMAND, [IntPtr]46007, [IntPtr]::Zero)   # ID_FK_MATTERBRIDGE
$dlg = WaitWindow 'Matterbridge'
Check ($dlg -ne [IntPtr]::Zero) 'Netplay > Matterbridge... opens its dialog'
if ($dlg -ne [IntPtr]::Zero) { [void][FkUser32]::PostMessage($dlg, $WM_COMMAND, [IntPtr]2, [IntPtr]::Zero) }   # IDCANCEL
Start-Sleep -Milliseconds 500

[void][FkUser32]::PostMessage($main, $WM_COMMAND, [IntPtr]46008, [IntPtr]::Zero)   # ID_FK_AUTO_MOVIES
$dlg = WaitWindow 'Automatic Movies and Chat'
Check ($dlg -ne [IntPtr]::Zero) 'Netplay > Automatic Movies and Chat... opens its dialog'
if ($dlg -ne [IntPtr]::Zero) {
	[void][FkUser32]::SendMessage([FkUser32]::GetDlgItem($dlg, 46131), $BM_CLICK, [IntPtr]::Zero, [IntPtr]::Zero)   # offline
	[void][FkUser32]::PostMessage($dlg, $WM_COMMAND, [IntPtr]1, [IntPtr]::Zero)   # IDOK
}
Start-Sleep -Milliseconds 500
Stop-Emu $p
$cfg = Get-Content -Raw (Join-Path $OutDir 'fceux.cfg')
Check ($cfg -match 'fkAutoMovieOffline\s+\S*1') 'option saved to fceux.cfg (fkAutoMovieOffline)'

# Second run: the offline movie starts by itself; type a chat line through the Win32 prompt.
$p = Start-Emu
$main = $p.MainWindowHandle
$movie = Get-ChildItem (Join-Path $OutDir 'movies') -Filter '*.fm2' | Select-Object -First 1
Check ($null -ne $movie) 'automatic offline movie created on ROM load'
[void][FkUser32]::PostMessage($main, $WM_COMMAND, [IntPtr]46006, [IntPtr]::Zero)   # ID_FK_SEND_CHAT
Start-Sleep -Milliseconds 300
foreach ($c in [char[]]'hi from win32') { [void][FkUser32]::PostMessage($main, $WM_CHAR, [IntPtr][int]$c, [IntPtr]0x00010001) }
[void][FkUser32]::PostMessage($main, $WM_KEYDOWN, [IntPtr]0x0D, [IntPtr]0x001C0001)   # VK_RETURN
Start-Sleep -Seconds 3
Stop-Emu $p
if ($movie) {
	$text = [IO.File]::ReadAllText($movie.FullName)
	Check ($text -match "(?m)^subtitle \d+ hi from win32$") 'typed chat line recorded as an fm2 subtitle'
	Check ($text -match "(?m)^\|0\|") 'movie has frames'
}
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED'; exit 0 }
