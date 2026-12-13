<#
.SYNOPSIS
Shared helpers for the Win32 netplay tests (dot-source this file): the test ROM of
run_netplay_e2e.ps1, starting self-test peers in scratch folders, reading self-test logs, and
small Win32 UI helpers (find windows of a process, read and set control text, click buttons).
Runs in Windows PowerShell 5.1 and PowerShell 7.
#>

. {
	# The test ROM: reuse the builder from the end-to-end test so every test plays the same game.
	$src = Get-Content -Raw (Join-Path $PSScriptRoot 'run_netplay_e2e.ps1')
	$start = $src.IndexOf('function New-TestRom'); $end = $src.IndexOf('$romBytes = New-TestRom')
	Invoke-Expression $src.Substring($start, $end - $start)
}

if (-not ('FkTestUi' -as [type])) {
	Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class FkTestUi {
	public delegate bool EnumProc(IntPtr h, IntPtr l);
	[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc fn, IntPtr l);
	[DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc fn, IntPtr l);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
	[DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
	[DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, string l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, StringBuilder l);
	[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
	[DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr h);
	// Visible top-level window of the process with this title and class (empty: any).
	public static IntPtr Find(uint pid, string title, string cls) {
		IntPtr found = IntPtr.Zero;
		EnumWindows(delegate(IntPtr h, IntPtr l) {
			uint p; GetWindowThreadProcessId(h, out p);
			if (p == pid && IsWindowVisible(h)) {
				StringBuilder sb = new StringBuilder(256); GetWindowText(h, sb, 256);
				StringBuilder cb = new StringBuilder(256); GetClassName(h, cb, 256);
				if ((string.IsNullOrEmpty(title) || sb.ToString() == title) && (string.IsNullOrEmpty(cls) || cb.ToString() == cls)) { found = h; return false; }
			}
			return true;
		}, IntPtr.Zero);
		return found;
	}
	public static IntPtr FindChild(IntPtr parent, string cls) {
		IntPtr found = IntPtr.Zero;
		EnumChildWindows(parent, delegate(IntPtr h, IntPtr l) {
			StringBuilder cb = new StringBuilder(256); GetClassName(h, cb, 256);
			if (cb.ToString() == cls) { found = h; return false; }
			return true;
		}, IntPtr.Zero);
		return found;
	}
	// WM_GETTEXT works across processes for edit controls too (GetWindowText does not).
	public static string Text(IntPtr h) {
		int n = (int)SendMessage(h, 0x0E, IntPtr.Zero, IntPtr.Zero);
		// The text may change between the two messages: leave room for a longer one.
		int size = Math.Max(2 * n + 64, 4096);
		StringBuilder sb = new StringBuilder(size); SendMessage(h, 0x0D, (IntPtr)(size - 1), sb); return sb.ToString();
	}
	// List box rows (LB_GETCOUNT, LB_GETTEXTLEN, LB_GETTEXT are marshaled across processes).
	public static string[] ListRows(IntPtr h) {
		int n = (int)SendMessage(h, 0x018B, IntPtr.Zero, IntPtr.Zero);
		List<string> rows = new List<string>();
		for (int i = 0; i < n; i++) {
			int len = (int)SendMessage(h, 0x018A, (IntPtr)i, IntPtr.Zero);
			StringBuilder sb = new StringBuilder(2 * len + 64); SendMessage(h, 0x0189, (IntPtr)i, sb); rows.Add(sb.ToString());
		}
		return rows.ToArray();
	}
}
'@
}

$script:WM_COMMAND = 0x111; $script:WM_CLOSE = 0x10; $script:WM_SETTEXT = 0x0C; $script:BM_SETCHECK = 0xF1; $script:BM_GETCHECK = 0xF0
$script:IDOK = 1; $script:IDCANCEL = 2; $script:IDYES = 6; $script:IDNO = 7

function Get-FkWindow($proc, [string]$title, [int]$ms = 8000, [string]$cls = $null) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do {
		$h = [FkTestUi]::Find([uint32]$proc.Id, $title, $cls)
		if ($h -ne [IntPtr]::Zero) { return $h }
		if ($proc.HasExited) { break }
		Start-Sleep -Milliseconds 100
	} while ([DateTime]::Now -lt $end)
	return [IntPtr]::Zero
}
function Get-FkItem([IntPtr]$dlg, [int]$id) { [FkTestUi]::GetDlgItem($dlg, $id) }
function Get-FkText([IntPtr]$dlg, [int]$id) { [FkTestUi]::Text((Get-FkItem $dlg $id)) }
function Set-FkText([IntPtr]$dlg, [int]$id, [string]$text) { [void][FkTestUi]::SendMessage((Get-FkItem $dlg $id), $WM_SETTEXT, [IntPtr]::Zero, $text) }
function Set-FkCheck([IntPtr]$dlg, [int]$id, [bool]$on) { [void][FkTestUi]::SendMessage((Get-FkItem $dlg $id), $BM_SETCHECK, [IntPtr]([int]$on), [IntPtr]::Zero) }
# WM_COMMAND/BN_CLICKED to the dialog: BM_CLICK needs the dialog to be the active window.
function Invoke-FkClick([IntPtr]$dlg, [int]$id) { [void][FkTestUi]::PostMessage($dlg, $WM_COMMAND, [IntPtr]$id, (Get-FkItem $dlg $id)) }
function Invoke-FkMenu($proc, [int]$id) {
	# Process.MainWindowHandle can read 0 for a moment while dialogs open and close.
	$end = [DateTime]::Now.AddSeconds(10)
	do { $proc.Refresh(); $main = $proc.MainWindowHandle; if ($main -ne [IntPtr]::Zero) { break }; Start-Sleep -Milliseconds 100 } while ([DateTime]::Now -lt $end -and -not $proc.HasExited)
	if ($main -eq [IntPtr]::Zero) { throw "process $($proc.Id) has no main window (exited: $($proc.HasExited))" }
	[void][FkTestUi]::PostMessage($main, $WM_COMMAND, [IntPtr]$id, [IntPtr]::Zero)
}
function Wait-FkText([IntPtr]$dlg, [int]$id, [string]$pattern, [int]$ms = 15000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do { $t = Get-FkText $dlg $id; if ($t -match $pattern) { return $t }; Start-Sleep -Milliseconds 200 } while ([DateTime]::Now -lt $end)
	return $t
}

# Starts one fceux instance in its own scratch folder (copied executable and DLLs, own fceux.cfg,
# saves and movies). $Env: hashtable of environment variables for this process only.
# $Config: lines written to fceux.cfg before the start. Returns @{ Process; Dir; Rom; Log }.
function Start-FkPeer([string]$Exe, [string]$Dir, [hashtable]$Env = @{}, [byte[]]$Rom = $null, [string[]]$Config = @(), [switch]$NoRom) {
	$null = New-Item -ItemType Directory -Force -Path $Dir
	Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $Dir
	if ($Config.Count) { [IO.File]::WriteAllLines((Join-Path $Dir 'fceux.cfg'), $Config) }
	$romPath = Join-Path $Dir 'netplay-test.nes'
	$argList = @()
	if (-not $NoRom) {
		if (-not $Rom) { $Rom = New-TestRom }
		[IO.File]::WriteAllBytes($romPath, $Rom); $argList = @("`"$romPath`"")
	}
	foreach ($k in $Env.Keys) { Set-Item -Path "Env:$k" -Value ([string]$Env[$k]) }
	try {
		$exePath = Join-Path $Dir (Split-Path $Exe -Leaf)
		if ($argList.Count) { $p = Start-Process -FilePath $exePath -ArgumentList $argList -WorkingDirectory $Dir -PassThru }
		else { $p = Start-Process -FilePath $exePath -WorkingDirectory $Dir -PassThru }
	} finally {
		foreach ($k in $Env.Keys) { Remove-Item -Path "Env:$k" -ErrorAction SilentlyContinue }
	}
	return @{ Process = $p; Dir = $Dir; Rom = $romPath; Log = (Join-Path $Dir 'netplay.log') }
}

function Wait-FkMainWindow($proc, [int]$ms = 15000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do { $proc.Refresh(); if ($proc.MainWindowHandle -ne [IntPtr]::Zero) { return $proc.MainWindowHandle }; Start-Sleep -Milliseconds 200 } while ([DateTime]::Now -lt $end -and -not $proc.HasExited)
	return [IntPtr]::Zero
}

# Waits until the self-test log contains a line matching the pattern. Returns the line or $null.
function Wait-FkLog([string]$path, [string]$pattern, [int]$ms = 30000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do {
		if (Test-Path $path) {
			$hit = Get-Content $path -ErrorAction SilentlyContinue | Where-Object { $_ -match $pattern } | Select-Object -First 1
			if ($hit) { return $hit }
		}
		Start-Sleep -Milliseconds 200
	} while ([DateTime]::Now -lt $end)
	return $null
}

function Read-FkLog([string]$path) {
	$r = @{ Frames = @{}; Saves = @{}; Chat = @(); Lines = @(); Done = $false; Rollbacks = 0; Exit = $null; StartFrame = -1; Slot = $null
	        StateLoads = @(); Connections = @(); Audio = $null; Roster = @(); Info = @(); Trust = @(); Fallback = @() }
	if (-not (Test-Path $path)) { return $r }
	$r.Lines = @(Get-Content $path)
	foreach ($l in $r.Lines) {
		if ($l -match '^F (\d+) (\S+) (\S+) (\S+)$') { $r.Frames[[int]$Matches[1]] = "$($Matches[2]) $($Matches[3]) $($Matches[4])" }
		elseif ($l -match '^W (\d+) (\S+)$') { $r.Saves[[int]$Matches[1]] = $Matches[2] }
		elseif ($l -match '^CHAT (\d+) (.*)$') { $r.Chat += "$($Matches[1]) $($Matches[2])" }
		elseif ($l -match '^STARTED slot=(-?\d+) .*startFrame=(\d+)') { $r.Slot = [int]$Matches[1]; $r.StartFrame = [int]$Matches[2] }
		elseif ($l -match '^DONE') { $r.Done = $true; if ($l -match 'rollbacks=(\d+)') { $r.Rollbacks = [int]$Matches[1] } }
		elseif ($l -match '^EXIT (-?\d+)') { $r.Exit = [int]$Matches[1] }
		elseif ($l -match '^STATELOAD (\d+)') { $r.StateLoads += [int]$Matches[1] }
		elseif ($l -match '^ROSTER (\d+) ?(.*)$') { $r.Roster += "$($Matches[1]) $($Matches[2])" }
		elseif ($l -match '^LOBBYINFO (.*)$') { $r.Info += $Matches[1] }
		elseif ($l -match '^TRUSTPROMPT (.*)$') { $r.Trust += $Matches[1] }
		elseif ($l -match '^CERTFALLBACK (.*)$') { $r.Fallback += $Matches[1] }
		elseif ($l -match '^AUDIO samples=(\d+) visible=(\d+) silent=(\d+) silentOutput=(\d+)') { $r.Audio = @{ Samples = [int64]$Matches[1]; Visible = [int]$Matches[2]; Silent = [int]$Matches[3]; SilentOutput = [int]$Matches[4] } }
		elseif ($l -match '^GAMECONNECTION (.*)$') { $r.Connections += $Matches[1] }
	}
	return $r
}

# Frames from $from to $to-1 that differ between two logs (or are missing in either).
function Compare-FkFrames($a, $b, [int]$from, [int]$to) {
	$missing = 0; $diff = 0; $first = -1
	for ($f = $from; $f -lt $to; $f++) {
		if (-not $a.Frames.ContainsKey($f) -or -not $b.Frames.ContainsKey($f)) { $missing++; continue }
		if ($a.Frames[$f] -ne $b.Frames[$f]) { $diff++; if ($first -lt 0) { $first = $f } }
	}
	return @{ Missing = $missing; Different = $diff; First = $first }
}

function Get-FkMovies([string]$dir) {
	@(Get-ChildItem (Join-Path $dir 'movies') -Filter '*.fm2' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime)
}

function Stop-FkPeer($peer, [int]$ms = 15000) {	$p = $peer.Process
	if ($p.HasExited) { return $true }
	$p.Refresh()
	if ($p.MainWindowHandle -ne [IntPtr]::Zero) { [void][FkTestUi]::PostMessage($p.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }
	if ($p.WaitForExit($ms)) { return $true }
	try { $p.Kill() } catch {}
	return $false
}

# ---- Win32 netplay dialogs -----------------------------------------------------------------------
$script:ID_FK_NETPLAY = 46001; $script:ID_FK_WAITING_GAMES = 46003; $script:ID_FK_ENCRYPTION = 46004
$script:ID_FK_SEND_CHAT = 46006; $script:ID_FK_MATTERBRIDGE = 46007; $script:ID_FK_DISCONNECT = 46009
$script:ID_FK_CHAT_WINDOW = 46010
# Chat window (title "Chat"): transcript, input line, Send.
$script:IDC_FKCHAT = @{ Log = 46151; Input = 46152; Send = 46153 }
$script:IDC_FKN = @{ Host = 46700; Join = 46701; Spectate = 46702; LateJoin = 46703; Rollback = 46704; Port = 46705
	Address = 46707; Nick = 46708; Protocol = 46711; Status = 46725
	OpenDirectory = 46730; Connect = 46731; Cancel = 46732; Encryption = 46741; Force = 46742; Fingerprint = 46743
	Connections = 46744; OpenAdvanced = 46745; SecurityNote = 46746; Certificate = 46779; CertStatus = 46780
	CertFallback = 46781; Directory = 46801; DirectoryTls = 46802; Refresh = 46803; ListGame = 46804; Games = 46805
	DirectoryStatus = 46806; JoinListed = 46807 }

# Netplay > Encryption... > Advanced...: returns the Advanced Encryption window.
function Open-FkAdvancedEncryption($proc) {
	Invoke-FkMenu $proc $ID_FK_ENCRYPTION
	$sec = Get-FkWindow $proc 'Netplay Encryption'
	if ($sec -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
	Invoke-FkClick $sec $IDC_FKN.OpenAdvanced
	return (Get-FkWindow $proc 'Advanced Encryption')
}

# Types a path into an Explorer-style open dialog (the file name box, control 1148) and presses Open.
function Complete-FkOpenDialog($proc, [string]$title, [string]$path) {
	$fd = Get-FkWindow $proc $title 8000
	if ($fd -eq [IntPtr]::Zero) { return $false }
	$edit = [FkTestUi]::FindChild((Get-FkItem $fd 1148), 'Edit')
	if ($edit -eq [IntPtr]::Zero) { return $false }
	[void][FkTestUi]::SendMessage($edit, $WM_SETTEXT, [IntPtr]::Zero, $path)
	Invoke-FkClick $fd $IDOK
	$end = [DateTime]::Now.AddSeconds(5)
	while ([DateTime]::Now -lt $end -and [FkTestUi]::Find([uint32]$proc.Id, $title, '#32770') -ne [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
	return $true
}

# Advanced Encryption > Certificate... > "Choose certificate and key...", then both file pickers.
# The menu is a TrackPopupMenu: posted arrow and Enter keys select its first item.
function Set-FkCertificateFiles($proc, [IntPtr]$adv, [string]$cert, [string]$key) {
	Invoke-FkClick $adv $IDC_FKN.Certificate
	$menu = Get-FkWindow $proc '' 5000 '#32768'
	if ($menu -eq [IntPtr]::Zero) { return $false }
	[void][FkTestUi]::PostMessage($menu, 0x100, [IntPtr]0x28, [IntPtr]0)   # VK_DOWN
	Start-Sleep -Milliseconds 150
	[void][FkTestUi]::PostMessage($menu, 0x100, [IntPtr]0x0D, [IntPtr]0)   # VK_RETURN
	if (-not (Complete-FkOpenDialog $proc 'Choose the certificate or full chain in PEM format' $cert)) { return $false }
	return (Complete-FkOpenDialog $proc 'Choose the private key, or the same PEM file if it contains both' $key)
}

# Network Play dialog: host on a port with a nickname (Connect), or join an address.
function Open-FkNetplay($proc) { Invoke-FkMenu $proc $ID_FK_NETPLAY; return (Get-FkWindow $proc 'Network Play') }
function Start-FkUiHost($proc, [string]$nick, [int]$port, [switch]$Udp) {
	$net = Open-FkNetplay $proc
	if ($net -eq [IntPtr]::Zero) { return $net }
	Set-FkText $net $IDC_FKN.Nick $nick
	Set-FkText $net $IDC_FKN.Port "$port"
	Set-FkCheck $net $IDC_FKN.Host $true; Set-FkCheck $net $IDC_FKN.Join $false; Invoke-FkClick $net $IDC_FKN.Host
	[void][FkTestUi]::SendMessage((Get-FkItem $net $IDC_FKN.Protocol), 0x14E, [IntPtr]$(if ($Udp) { 1 } else { 0 }), [IntPtr]::Zero)
	Start-Sleep -Milliseconds 300
	Invoke-FkClick $net $IDC_FKN.Connect
	return $net
}