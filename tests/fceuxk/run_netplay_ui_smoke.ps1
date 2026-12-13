<#
.SYNOPSIS
Win32 UI smoke test for FCEUXK native netplay: opens Network Play, Encryption, Advanced Encryption
and Waiting Games from the Netplay menu, hosts a game from the dialog in one instance, joins it
from the dialog of a second instance, starts the game with "Start game", chats through the
dialog, disconnects with Netplay > Disconnect and checks fceux.cfg and the automatic movies.

.DESCRIPTION
Each instance runs from its own scratch folder (copied executable, own fceux.cfg, saves, movies).
The test ROM is the one from run_netplay_e2e.ps1. Runs in Windows PowerShell 5.1 and PowerShell 7.
Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-ui'),
	[int]$Port = 4181
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class FkNetUi {
	public delegate bool EnumProc(IntPtr h, IntPtr l);
	[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc fn, IntPtr l);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] public static extern int GetWindowTextLength(IntPtr h);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
	[DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
	[DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, string l);
	[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
	public static IntPtr Find(uint pid, string title) {
		IntPtr found = IntPtr.Zero;
		EnumWindows(delegate(IntPtr h, IntPtr l) {
			uint p; GetWindowThreadProcessId(h, out p);
			if (p == pid && IsWindowVisible(h)) {
				StringBuilder sb = new StringBuilder(256); GetWindowText(h, sb, 256);
				if (sb.ToString() == title) { found = h; return false; }
			}
			return true;
		}, IntPtr.Zero);
		return found;
	}
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, StringBuilder l);
	// WM_GETTEXT works across processes for edit controls too (GetWindowText does not).
	public static string Text(IntPtr h) {
		int n = (int)SendMessage(h, 0x0E, IntPtr.Zero, IntPtr.Zero);
		StringBuilder sb = new StringBuilder(n + 2); SendMessage(h, 0x0D, (IntPtr)(n + 1), sb); return sb.ToString();
	}
}
'@
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "PASS: $what" } else { "FAIL: $what"; $script:fails++ } }
$WM_COMMAND = 0x111; $WM_CLOSE = 0x10; $WM_SETTEXT = 0x0C; $BM_CLICK = 0xF5; $BM_SETCHECK = 0xF1
$ID_FK_NETPLAY = 46001; $ID_FK_WAITING_GAMES = 46003; $ID_FK_ENCRYPTION = 46004; $ID_FK_DISCONNECT = 46009
$IDC_HOST = 46700; $IDC_JOIN = 46701; $IDC_PORT = 46705; $IDC_ADDRESS = 46707; $IDC_NICK = 46708
$IDC_STATUS = 46725; $IDC_CHAT_LOG = 46726; $IDC_CHAT_INPUT = 46727; $IDC_CHAT_SEND = 46728
$IDC_CONNECT = 46731; $IDC_OPEN_ADVANCED = 46745; $IDC_CONNECTIONS = 46744

function WaitWindow($p, [string]$title, [int]$ms = 6000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do { $h = [FkNetUi]::Find([uint32]$p.Id, $title); if ($h -ne [IntPtr]::Zero) { return $h }; Start-Sleep -Milliseconds 100 } while ([DateTime]::Now -lt $end)
	return [IntPtr]::Zero
}
function Item([IntPtr]$dlg, [int]$id) { [FkNetUi]::GetDlgItem($dlg, $id) }
function ItemText([IntPtr]$dlg, [int]$id) { [FkNetUi]::Text((Item $dlg $id)) }
function SetItem([IntPtr]$dlg, [int]$id, [string]$text) { [void][FkNetUi]::SendMessage((Item $dlg $id), $WM_SETTEXT, [IntPtr]::Zero, $text) }
# WM_COMMAND/BN_CLICKED to the dialog: BM_CLICK needs the dialog to be the active window.
function Click([IntPtr]$dlg, [int]$id) { [void][FkNetUi]::PostMessage($dlg, $WM_COMMAND, [IntPtr]$id, (Item $dlg $id)) }
function Radio([IntPtr]$dlg, [int]$on, [int]$off) {
	[void][FkNetUi]::SendMessage((Item $dlg $on), $BM_SETCHECK, [IntPtr]1, [IntPtr]::Zero)
	[void][FkNetUi]::SendMessage((Item $dlg $off), $BM_SETCHECK, [IntPtr]::Zero, [IntPtr]::Zero)
	Click $dlg $on
}
function Menu($p, [int]$id) { [void][FkNetUi]::PostMessage($p.MainWindowHandle, $WM_COMMAND, [IntPtr]$id, [IntPtr]::Zero) }
function WaitText([IntPtr]$dlg, [int]$id, [string]$pattern, [int]$ms = 15000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	do { $t = ItemText $dlg $id; if ($t -match $pattern) { return $t }; Start-Sleep -Milliseconds 200 } while ([DateTime]::Now -lt $end)
	return $t
}

. {
	# The test ROM: reuse the builder from the end-to-end test.
	$src = Get-Content -Raw (Join-Path $PSScriptRoot 'run_netplay_e2e.ps1')
	$start = $src.IndexOf('function New-TestRom'); $end = $src.IndexOf('$romBytes = New-TestRom')
	Invoke-Expression $src.Substring($start, $end - $start)
}
$romBytes = New-TestRom
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$exeFiles = Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' }
function Start-Peer([string]$name) {
	$dir = Join-Path $OutDir $name
	$null = New-Item -ItemType Directory -Path $dir
	$exeFiles | Copy-Item -Destination $dir
	$rom = Join-Path $dir 'netplay-test.nes'
	[IO.File]::WriteAllBytes($rom, $romBytes)
	$p = Start-Process -FilePath (Join-Path $dir (Split-Path $Exe -Leaf)) -ArgumentList "`"$rom`"" -WorkingDirectory $dir -PassThru
	$end = [DateTime]::Now.AddSeconds(15)
	while ($p.MainWindowHandle -eq [IntPtr]::Zero -and [DateTime]::Now -lt $end) { Start-Sleep -Milliseconds 200; $p.Refresh() }
	Start-Sleep -Seconds 1
	return @{ Process = $p; Dir = $dir }
}

$a = Start-Peer 'host'
$b = Start-Peer 'guest'
try {
	# Dialogs from the Netplay menu.
	Menu $a.Process $ID_FK_NETPLAY
	$netA = WaitWindow $a.Process 'Network Play'
	Check ($netA -ne [IntPtr]::Zero) 'Netplay > Network Play... opens the Network Play dialog'
	Menu $a.Process $ID_FK_ENCRYPTION
	$sec = WaitWindow $a.Process 'Netplay Encryption'
	Check ($sec -ne [IntPtr]::Zero) 'Netplay > Encryption... opens Netplay Encryption'
	if ($sec -ne [IntPtr]::Zero) {
		Click $sec $IDC_OPEN_ADVANCED
		$adv = WaitWindow $a.Process 'Advanced Encryption'
		Check ($adv -ne [IntPtr]::Zero) 'Advanced... opens Advanced Encryption'
		if ($adv -ne [IntPtr]::Zero) {
			Check ((ItemText $adv 46773) -eq 'P-256 + ML-KEM-768' -and (ItemText $adv 46778) -eq 'P-384') 'Advanced Encryption lists the key exchange groups'
			[void][FkNetUi]::PostMessage($adv, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
		}
		[void][FkNetUi]::PostMessage($sec, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	}
	Menu $a.Process $ID_FK_WAITING_GAMES
	$dir = WaitWindow $a.Process 'Waiting Games'
	Check ($dir -ne [IntPtr]::Zero) 'Netplay > Waiting Games... opens Waiting Games'
	if ($dir -ne [IntPtr]::Zero) { [void][FkNetUi]::PostMessage($dir, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }

	# Host from the dialog.
	SetItem $netA $IDC_NICK 'UiHost'
	SetItem $netA $IDC_PORT "$Port"
	Radio $netA $IDC_HOST $IDC_JOIN
	Start-Sleep -Milliseconds 300
	Click $netA $IDC_CONNECT
	$status = WaitText $netA $IDC_STATUS 'Waiting for a player'
	Check ($status -match 'Waiting for a player') "host status: $status"
	Check ((ItemText $netA $IDC_CONNECT) -eq 'Start game') 'host button reads Start game'

	# Join from the second instance.
	Menu $b.Process $ID_FK_NETPLAY
	$netB = WaitWindow $b.Process 'Network Play'
	Check ($netB -ne [IntPtr]::Zero) 'guest opens Network Play'
	SetItem $netB $IDC_NICK 'UiGuest'
	Radio $netB $IDC_JOIN $IDC_HOST
	Start-Sleep -Milliseconds 300
	SetItem $netB $IDC_ADDRESS "127.0.0.1:$Port"
	Click $netB $IDC_CONNECT
	$status = WaitText $netA $IDC_STATUS '2 players connected'
	Check ($status -match '2 players connected') "host sees the guest: $status"
	$status = WaitText $netB $IDC_STATUS 'Joined as P2'
	Check ($status -match 'Joined as P2') "guest status: $status"
	Check ((ItemText $netA 46722) -match 'UiGuest') "host lists the guest's nickname ($(ItemText $netA 46722))"

	# Lobby chat, then start.
	SetItem $netB $IDC_CHAT_INPUT 'hello lobby'
	Click $netB $IDC_CHAT_SEND
	$log = WaitText $netA $IDC_CHAT_LOG 'UiGuest: hello lobby'
	Check ($log -match 'UiGuest: hello lobby') 'lobby chat reaches the host'
	Start-Sleep -Seconds 1
	Click $netA $IDC_CONNECT
	$sa = WaitText $netA $IDC_STATUS 'Playing as P1'
	$sb = WaitText $netB $IDC_STATUS 'Playing as P2'
	Check ($sa -match 'Playing as P1' -and $sb -match 'Playing as P2') "game started from the dialog ($sa / $sb)"
	Start-Sleep -Seconds 2
	SetItem $netB $IDC_CHAT_INPUT 'hello game'
	Click $netB $IDC_CHAT_SEND
	$log = WaitText $netA $IDC_CHAT_LOG 'UiGuest: hello game'
",' / '))"
	Check ($log -match 'UiGuest: hello game') 'in-game chat from the dialog reaches the host'
	Menu $a.Process $ID_FK_ENCRYPTION
	$sec = WaitWindow $a.Process 'Netplay Encryption'
	if ($sec -ne [IntPtr]::Zero) {
		$conn = WaitText $sec $IDC_CONNECTIONS 'Player 2' 5000
		Check ($conn -match 'Player 2\s+TCP\s+Plaintext') "Encryption window lists the connection during the game ($conn)"
	}
	Start-Sleep -Seconds 3
	$frameA = WaitText $netA $IDC_STATUS 'Frame [1-9]'
	Check ($frameA -match 'Frame (\d+)' -and [int]$Matches[1] -gt 100) "frames advance ($frameA)"
	Menu $a.Process $ID_FK_DISCONNECT
	$sb = WaitText $netB $IDC_STATUS 'host|ended|closed'
	Check ($sb -match 'host|ended|closed') "guest sees the end of the session ($sb)"
	$sa = WaitText $netA $IDC_STATUS 'left'
	Check ((ItemText $netA $IDC_CONNECT) -eq 'Connect') "host dialog is idle again ($sa)"
} finally {
	foreach ($peer in $a, $b) {
		[void][FkNetUi]::PostMessage($peer.Process.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
		if (-not $peer.Process.WaitForExit(15000)) { $peer.Process.Kill(); Check $false 'emulator closed' }
	}
}
$cfg = Get-Content -Raw (Join-Path $a.Dir 'fceux.cfg')
Check ($cfg -match '(?m)^fkNetNick\s+UiHost' -and $cfg -match "(?m)^fkNetPort\s+$Port") 'host options saved to fceux.cfg (fkNetNick, fkNetPort)'
$cfg = Get-Content -Raw (Join-Path $b.Dir 'fceux.cfg')
Check ($cfg -match "(?m)^fkNetAddress\s+127\.0\.0\.1:$Port" -and $cfg -match '(?m)^fkNetHost\s+0') 'guest options saved to fceux.cfg (fkNetAddress, fkNetHost)'
foreach ($peer in $a, $b) {
	$m = @(Get-ChildItem (Join-Path $peer.Dir 'movies') -Filter '* netplay.fm2' -ErrorAction SilentlyContinue)
	$text = if ($m.Count) { [IO.File]::ReadAllText($m[0].FullName) } else { '' }
	Check ($m.Count -eq 1 -and $text -match '(?m)^comment author UiHost, UiGuest' -and $text -match '(?m)^subtitle \d+ UiGuest: hello game') "automatic movie in $(Split-Path $peer.Dir -Leaf) with authors and the chat subtitle"
}
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASSED'; exit 0 }
