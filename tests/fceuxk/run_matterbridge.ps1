<#
.SYNOPSIS
Matterbridge on Win32 (WinHTTP) against a fake Matterbridge API (fake_matterbridge.ps1):
offline play and the native netplay host relay, configured through Netplay > Matterbridge...

.DESCRIPTION
The token is typed into the dialog only; the fake rejects requests without it.
Offline: the game runs with automatic offline movies on; a message from another bridge shows up
on screen and in the movie as "[Matterbridge] user: text"; a line typed at the >_ prompt goes
to the bridge with the netplay nickname and into the movie as the bare message; messages of
other gateways, join/leave events and the API's own copies of posted lines are ignored.
Netplay: the host (self-test mode) enables the bridge before the guest joins; both players'
chat lines go to the bridge (sent by the host, once each), a bridge message reaches every peer
at the same frame and is recorded in every movie, and nothing that came from the bridge is sent
back to it.
Both: fceux.cfg keeps the URL and gateway but not the token or the enabled state, and no file
written by the emulator contains the token. A window capture (matterbridge-offline.png) shows
the chat on screen. Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-matterbridge'),
	[int]$BridgePort = 4252,
	[int]$NetPort = 4255
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$romBytes = New-TestRom
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:fails++ } }
$gateway = 'fkgw'
$token = 'tok-' + [Guid]::NewGuid().ToString('N')
$api = "http://127.0.0.1:$BridgePort"
$IDC_FK_MB = @{ Enable = 46111; Url = 46112; Gateway = 46113; Token = 46114; Status = 46115 }

Add-Type -AssemblyName System.Drawing
if (-not ('FkCapture' -as [type])) {
	Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Runtime.InteropServices;
public static class FkCapture {
	[StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
	[DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
	[DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
	// The client area as the compositor shows it (PW_CLIENTONLY | PW_RENDERFULLCONTENT).
	public static Bitmap Client(IntPtr h) {
		RECT r; GetClientRect(h, out r);
		Bitmap b = new Bitmap(Math.Max(1, r.Right - r.Left), Math.Max(1, r.Bottom - r.Top));
		using (Graphics g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 3); g.ReleaseHdc(dc); }
		return b;
	}
	// Bright, nearly grey pixels (FCEUX's white text) in the lower left quarter.
	public static int TextPixels(Bitmap b) {
		int n = 0;
		for (int y = b.Height / 2; y < b.Height; y++)
			for (int x = 0; x < b.Width / 2; x++) {
				Color c = b.GetPixel(x, y);
				if (c.R > 200 && c.G > 200 && c.B > 200) n++;
			}
		return n;
	}
}
'@
}

function Start-Bridge {
	$log = Join-Path $OutDir "bridge-$([Guid]::NewGuid().ToString('N').Substring(0, 6)).log"
	$p = Start-Process powershell -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $PSScriptRoot 'fake_matterbridge.ps1')`"", '-Port', $BridgePort, '-Token', $token, '-Gateway', $gateway `
		-RedirectStandardOutput $log -WindowStyle Hidden -PassThru
	for ($i = 0; $i -lt 100; $i++) { try { $null = Invoke-RestMethod "$api/test/stats" -TimeoutSec 2; return $p } catch { Start-Sleep -Milliseconds 200 } }
	throw 'the fake Matterbridge did not start'
}
function Stop-Bridge($p) { try { $null = Invoke-RestMethod -Method Post "$api/test/stop" -TimeoutSec 2 } catch {}; if (-not $p.WaitForExit(5000)) { $p.Kill() } }
function Stats { Invoke-RestMethod "$api/test/stats" -TimeoutSec 5 }
function Received { @(Invoke-RestMethod "$api/test/received" -TimeoutSec 5) }
function Inject([hashtable]$m) { $null = Invoke-RestMethod -Method Post "$api/test/inject" -Body ($m | ConvertTo-Json) -ContentType 'application/json' -TimeoutSec 5 }
function Wait-Gets([int]$n, [int]$seconds = 15) {
	$end = [DateTime]::Now.AddSeconds($seconds)
	do { $s = Stats; if ($s.gets -ge $n) { return $s }; Start-Sleep -Milliseconds 250 } while ([DateTime]::Now -lt $end)
	return $s
}
# Netplay > Matterbridge...: URL, gateway, token, Enable, OK.
function Set-Bridge($proc) {
	Invoke-FkMenu $proc $ID_FK_MATTERBRIDGE
	$dlg = Get-FkWindow $proc 'Matterbridge'
	if ($dlg -eq [IntPtr]::Zero) { return $false }
	Set-FkText $dlg $IDC_FK_MB.Url $api
	Set-FkText $dlg $IDC_FK_MB.Gateway $gateway
	Set-FkText $dlg $IDC_FK_MB.Token $token
	Set-FkCheck $dlg $IDC_FK_MB.Enable $true
	Invoke-FkClick $dlg $IDOK
	$end = [DateTime]::Now.AddSeconds(5)
	while ([DateTime]::Now -lt $end -and [FkTestUi]::Find([uint32]$proc.Id, 'Matterbridge', '#32770') -ne [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
	return $true
}
# Opens the >_ prompt (Netplay > Send chat message) and types a line into the main window.
function Send-PromptChat($proc, [string]$text) {
	Invoke-FkMenu $proc $ID_FK_SEND_CHAT
	Start-Sleep -Milliseconds 400
	$proc.Refresh(); $main = $proc.MainWindowHandle
	foreach ($ch in [char[]]$text) { [void][FkTestUi]::PostMessage($main, 0x102, [IntPtr][int]$ch, [IntPtr]0x00010001) }
	Start-Sleep -Milliseconds 200
	[void][FkTestUi]::PostMessage($main, 0x100, [IntPtr]0x0D, [IntPtr]0x001C0001)
	[void][FkTestUi]::PostMessage($main, 0x101, [IntPtr]0x0D, [IntPtr]0xC01C0001)
}
function Movie-Subtitles([string]$dir) {
	$all = @()
	foreach ($m in Get-FkMovies $dir) { $all += @([regex]::Matches([IO.File]::ReadAllText($m.FullName), '(?m)^subtitle \d+ (.*?)\r?$') | ForEach-Object { $_.Groups[1].Value }) }
	return ,$all
}
function Find-Token([string]$dir) {
	$hits = @()
	$ascii = [Text.Encoding]::ASCII.GetBytes($token); $wide = [Text.Encoding]::Unicode.GetBytes($token)
	foreach ($f in Get-ChildItem $dir -Recurse -File | Where-Object { $_.Extension -notin '.exe', '.dll' }) {
		$text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($f.FullName))
		if ($text.Contains([Text.Encoding]::GetEncoding(28591).GetString($ascii)) -or $text.Contains([Text.Encoding]::GetEncoding(28591).GetString($wide))) { $hits += $f.FullName }
	}
	return ,$hits
}
function Base-Config([string]$dir) {
	$b = Start-FkPeer -Exe $Exe -Dir $dir -NoRom
	$null = Wait-FkMainWindow $b.Process; Start-Sleep -Milliseconds 800; $null = Stop-FkPeer $b
	$lines = @(Get-Content (Join-Path $dir 'fceux.cfg'))
	return ,$lines
}
function Check-Config([string]$dir, [string]$who) {
	$cfg = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes((Join-Path $dir 'fceux.cfg')))
	Check ($cfg -match "(?m)^fkMatterbridgeUrl $([regex]::Escape($api))\r?$" -and $cfg -match "(?m)^fkMatterbridgeGateway $gateway\r?$" -and $cfg -match '(?m)^fkMatterbridgeEnabled 0\r?$') "$who fceux.cfg keeps URL and gateway, not the enabled state (a token is set)"
	$hits = Find-Token $dir
	Check ($hits.Count -eq 0) "$who wrote the token to no file ($($hits -join ', '))"
}

$baseCfg = Base-Config (Join-Path $OutDir 'base')

# ---- offline -----------------------------------------------------------------------------------
Write-Host '== offline'
$bridge = Start-Bridge
try {
	$cfg = @($baseCfg | Where-Object { $_ -notmatch '^"?fk(NetNick|AutoMovieOffline)"?\s' }) + @('fkAutoMovieOffline 1', 'fkNetNick Solo')
	$o = Start-FkPeer -Exe $Exe -Dir (Join-Path $OutDir 'offline') -Rom $romBytes -Config $cfg
	$null = Wait-FkMainWindow $o.Process
	Start-Sleep -Seconds 2
	Check (Set-Bridge $o.Process) 'Netplay > Matterbridge... accepts URL, gateway and token'
	$s = Wait-Gets 2
	Check ($s.gets -ge 2 -and $s.unauthorized -eq 0) "the emulator polls the API with the token ($($s.gets) polls, $($s.unauthorized) unauthorized)"
	$o.Process.Refresh(); $main = $o.Process.MainWindowHandle
	$before = [FkCapture]::Client($main); $quiet = [FkCapture]::TextPixels($before); $before.Dispose()
	Inject @{ username = 'Remote1'; text = 'hello offline'; protocol = 'irc'; account = 'irc.libera' }
	Inject @{ username = 'Other'; text = 'other gateway'; protocol = 'irc'; account = 'irc.libera'; gateway = 'elsewhere' }
	Inject @{ username = 'Remote2'; text = 'joined'; protocol = 'irc'; account = 'irc.libera'; event = 'join' }
	$null = Wait-Gets ($s.gets + 2)
	Start-Sleep -Milliseconds 800
	$shot = [FkCapture]::Client($main); $lit = [FkCapture]::TextPixels($shot)
	$png = Join-Path $OutDir 'matterbridge-offline.png'; $shot.Save($png, [Drawing.Imaging.ImageFormat]::Png); $shot.Dispose()
	Check ($lit -gt $quiet + 50) "the bridge message is drawn on the game screen ($quiet -> $lit bright pixels in the lower left; $png)"
	Send-PromptChat $o.Process 'hi from fceux'
	$end = [DateTime]::Now.AddSeconds(10)
	do { $rx = Received; if ($rx.Count) { break }; Start-Sleep -Milliseconds 300 } while ([DateTime]::Now -lt $end)
	Check ($rx.Count -eq 1 -and $rx[0].username -eq 'Solo' -and $rx[0].text -eq 'hi from fceux' -and $rx[0].gateway -eq $gateway) "the >_ prompt line went to the bridge ($(($rx | ForEach-Object { "$($_.username): $($_.text) [$($_.gateway)]" }) -join '; '))"
	$null = Wait-Gets ((Stats).gets + 2)   # the API's copy of that line is in the next poll
	Start-Sleep -Seconds 1
	$null = Stop-FkPeer $o
	$subs = Movie-Subtitles $o.Dir
	Check (($subs -contains '[Matterbridge] Remote1: hello offline') -and ($subs -contains 'hi from fceux')) "the offline movie records both lines ($($subs -join ' | '))"
	Check (-not ($subs | Where-Object { $_ -match 'other gateway|joined|\[Matterbridge\] Solo' })) 'other gateways, join events and the API copy of the own line are ignored'
	Check ((Received).Count -eq 1) 'nothing was sent back to the bridge'
	Check-Config $o.Dir 'offline:'
} finally { Stop-Bridge $bridge }

# ---- native netplay host ---------------------------------------------------------------------------
Write-Host '== netplay host'
$bridge = Start-Bridge
try {
	$peers = @()
	$hd = Join-Path $OutDir 'net-host'
	$h = Start-FkPeer -Exe $Exe -Dir $hd -Rom $romBytes -Config $baseCfg -Env @{ FCEUXK_NETTEST = (Join-Path $hd 'netplay.log'); FCEUXK_NETTEST_ROLE = 'host'
		FCEUXK_NETTEST_NICK = 'Alice'; FCEUXK_NETTEST_PORT = $NetPort; FCEUXK_NETTEST_FRAMES = 900 }
	$null = Wait-FkMainWindow $h.Process
	Start-Sleep -Seconds 1
	Check (Set-Bridge $h.Process) 'host enables Matterbridge before the game'
	$null = Wait-Gets 1
	$gd = Join-Path $OutDir 'net-guest'
	$g = Start-FkPeer -Exe $Exe -Dir $gd -Rom $romBytes -Config $baseCfg -Env @{ FCEUXK_NETTEST = (Join-Path $gd 'netplay.log'); FCEUXK_NETTEST_ROLE = 'guest'
		FCEUXK_NETTEST_NICK = 'Bob'; FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$NetPort"; FCEUXK_NETTEST_FRAMES = 900 }
	$null = Wait-FkLog $h.Log '^F 200 ' 60000
	$s = Stats
	$null = Wait-Gets ($s.gets + 2)
	Inject @{ username = 'Remote1'; text = 'hello players'; protocol = 'irc'; account = 'irc.libera' }
	Inject @{ username = 'Remote2'; text = 'left'; protocol = 'irc'; account = 'irc.libera'; event = 'leave' }
	foreach ($p in $h, $g) { if (-not $p.Process.WaitForExit(120000)) { try { $p.Process.Kill() } catch {} } }
	$hl = Read-FkLog $h.Log; $gl = Read-FkLog $g.Log
	$c = Compare-FkFrames $hl $gl 0 900
	Check ($hl.Done -and $gl.Done -and $c.Different -eq 0 -and $c.Missing -eq 0) "the game ran in sync (exit $($hl.Exit)/$($gl.Exit))"
	$bridged = @($hl.Chat | Where-Object { $_ -match '\[Matterbridge\]' })
	$gb = @($gl.Chat | Where-Object { $_ -match '\[Matterbridge\]' })
	Check ($bridged.Count -eq 1 -and $bridged[0] -match '^\d+ Alice: \[Matterbridge\] Remote1: hello players$' -and (($gb -join '|') -eq ($bridged -join '|'))) "the bridge message reached both peers at the same frame ($($bridged -join ''); guest $($gb -join ''))"
	$rx = Received
	$lines = @($rx | ForEach-Object { "$($_.username): $($_.text)" })
	Check (($lines -contains 'Alice: hello from P1') -and ($lines -contains 'Bob: hello from P2') -and $lines.Count -eq 2) "the host relayed both players' chat once ($($lines -join '; '))"
	Check (-not ($lines | Where-Object { $_ -match 'Matterbridge|Remote' })) 'bridged lines were not sent back'
	foreach ($p in @(@{ D = $hd; N = 'host' }, @{ D = $gd; N = 'guest' })) {
		$subs = Movie-Subtitles $p.D
		Check (($subs -contains '[Matterbridge] Remote1: hello players') -and ($subs -contains 'Alice: hello from P1') -and ($subs -contains 'Bob: hello from P2') -and -not ($subs | Where-Object { $_ -match 'left' })) "$($p.N) movie: $($subs -join ' | ')"
	}
	Check ((Stats).unauthorized -eq 0) 'every request carried the token'
	# The self-test exits without saving the configuration; the configuration is checked offline.
	$hits = Find-Token $hd
	Check ($hits.Count -eq 0) "the host wrote the token to no file ($($hits -join ', '))"
} finally {
	Stop-Bridge $bridge
	foreach ($p in @($h, $g)) { if ($p -and -not $p.Process.HasExited) { try { $p.Process.Kill() } catch {} } }
}
Write-Host ''
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
