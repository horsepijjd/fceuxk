<#
.SYNOPSIS
FCEUXK native netplay with the real ZBattle II directory (Win32): waiting-game listings on the
plain native port (7846) and the TLS listener (7847), the Waiting Games dialog, COUNT updates,
late-join games, fingerprint pinning, and a custom certificate chain trusted through a
temporary root.

.DESCRIPTION
Starts zbattle-ii.exe (-ZBattle) on 127.0.0.1 with a configuration in the scratch folder: native
port 7846, HTTPS on -HttpsPort with virtuanes_tls_port 7847 (ZBattle II 0.2.0 or newer, which
lists FCEUXK games with FKHOST1/FKLIST1), and a server certificate for
127.0.0.1 from make_test_certs.ps1. The test root is added to the current user's trusted roots
(temp_trust.ps1 answers the Windows confirmation) and removed at the end, also on failure.
The hosts list their games through the self-test options (FCEUXK_NETTEST_DIRECTORY); the guests
use Netplay > Waiting Games (Refresh, select a row, Join) and the netplay self-test runs the
game (FCEUXK_NETTEST_BEGIN=ui). The script reads the directory itself (FKLIST1 on 7846 and
over TLS on 7847) to check what is published.
Scenarios:
  tcp        plain listing of a TCP game: the directory checks the port (FKPROBE1), the row shows
             1/3, then 2/3 after a guest joined from the dialog, 3/3 after the second guest; the
             listing is removed when the game starts; the game runs in sync.
  udp        the same for a UDP game (UDP port check, "udp" rows, the dialog picks UDP).
  latejoin   a late-join game stays listed after the start with its player count (COUNT 2, then
             3 when a third player joins mid-game) and is removed when it ends.
  tls        a game with Data encryption: refused on the plain directory, listed on the TLS
             listener with its fingerprint and level, absent from the plain list; a guest joins
             from the TLS list (the fingerprint is pinned: no trust prompt) and plays.
  mismatch   a stale TLS row: the host is replaced by another one on the same port (new
             certificate); joining the old row is refused because the fingerprint differs.
  chain      a host with a custom full chain issued by the trusted test root: the guest verifies
             it against the system roots and the name 127.0.0.1, so it gets no trust prompt.
  coexist    an FCEUXK game and a VirtuaNES-K game (a scripted host using HOST4 and
             VNPROBE/VNPROOF) are listed at once: FKLIST1 and the Waiting Games dialog show only
             the FCEUXK game, LISTUDP/LIST3/LIST7 only the VirtuaNES-K game; neither host passes
             the other's port check; the JSON API and the web page link both.
  link       the UDP game's fceuxk:// link from the JSON API is opened through the handler that
             scripts\register-links.ps1 registers (HKCU, removed afterwards; skipped if one
             exists): Network Play opens in Join mode with the address and UDP, Connect joins and
             the game runs in sync. A link with port 80 is refused with a message.
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$ZBattle = 'C:\Users\john\Documents\github\zbattle-ii\target\release\zbattle-ii.exe',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-zbattle'),
	[string[]]$Only = @(),
	[int]$Frames = 300,
	[int]$NativePort = 7846,
	[int]$TlsPort = 7847,
	[int]$HttpPort = 18080,
	[int]$HttpsPort = 18443,
	[int]$GamePort = 4241
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
$ZBattle = (Resolve-Path $ZBattle).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
. (Join-Path $PSScriptRoot 'temp_trust.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$romBytes = New-TestRom
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:fails++ } }

# ---- directory queries ---------------------------------------------------------------------------
function Read-Lines($stream) {
	$reader = New-Object IO.StreamReader($stream, (New-Object Text.ASCIIEncoding))
	$lines = @()
	while ($true) { $l = $reader.ReadLine(); if ($null -eq $l -or $l -eq 'END') { break }; $lines += $l }
	return ,$lines
}
function Get-Listing([bool]$tls) {
	$client = New-Object Net.Sockets.TcpClient
	$client.Connect('127.0.0.1', $(if ($tls) { $TlsPort } else { $NativePort }))
	try {
		$stream = $client.GetStream()
		if ($tls) {
			$ssl = New-Object Net.Security.SslStream($stream, $false, { param($s, $c, $ch, $e) return $true })
			$ssl.AuthenticateAsClient('127.0.0.1')
			$stream = $ssl
		}
		$verb = [Text.Encoding]::ASCII.GetBytes("FKLIST1`n")
		$stream.Write($verb, 0, $verb.Length); $stream.Flush()
		$rows = Read-Lines $stream
	} finally { $client.Close() }
	# GAME addr players limit transport encryption force fingerprint version title nick
	return @($rows | Where-Object { $_ -like "GAME`t*" } | ForEach-Object {
		$f = $_ -split "`t"
		@{ Address = $f[1]; Players = [int]$f[2]; Limit = [int]$f[3]; Transport = $f[4]; Encryption = [int]$f[5]
		   Forced = $f[6] -eq '1'; Fingerprint = $f[7]; Version = $f[8]; Fields = $f.Count }
	})
}
# One request to the directory (plain native port or TLS listener); returns the reply lines up to END.
function Invoke-Directory([string]$line, [bool]$tls) {
	$client = New-Object Net.Sockets.TcpClient
	$client.Connect('127.0.0.1', $(if ($tls) { $TlsPort } else { $NativePort }))
	try {
		$stream = $client.GetStream()
		if ($tls) {
			$ssl = New-Object Net.Security.SslStream($stream, $false, { param($s, $c, $ch, $e) return $true })
			$ssl.AuthenticateAsClient('127.0.0.1')
			$stream = $ssl
		}
		$bytes = [Text.Encoding]::ASCII.GetBytes("$line`n")
		$stream.Write($bytes, 0, $bytes.Length); $stream.Flush()
		return (Read-Lines $stream)
	} finally { $client.Close() }
}
function ConvertTo-Hex([string]$text) { -join ([Text.Encoding]::UTF8.GetBytes($text) | ForEach-Object { $_.ToString('x2') }) }
# A line-based connection (VirtuaNES-K test host, directory registrations).
function New-LineClient([string]$address, [int]$port) {
	$client = New-Object Net.Sockets.TcpClient
	$client.Connect($address, $port)
	$stream = $client.GetStream()
	$stream.ReadTimeout = 15000
	$writer = New-Object IO.StreamWriter($stream, (New-Object Text.ASCIIEncoding))
	$writer.NewLine = "`n"; $writer.AutoFlush = $true
	return @{ Client = $client; Reader = (New-Object IO.StreamReader($stream, (New-Object Text.ASCIIEncoding))); Writer = $writer }
}
function Accept-Line($listener, [int]$ms = 10000) {
	$end = [DateTime]::Now.AddMilliseconds($ms)
	while (-not $listener.Pending()) { if ([DateTime]::Now -gt $end) { return $null }; Start-Sleep -Milliseconds 50 }
	$c = $listener.AcceptTcpClient()
	$s = $c.GetStream(); $s.ReadTimeout = 5000
	$r = New-Object IO.StreamReader($s, (New-Object Text.ASCIIEncoding))
	return @{ Client = $c; Stream = $s; Line = $r.ReadLine() }
}
# Enumerates JSON arrays (Windows PowerShell 5.1 returns them as one object).
function Get-Json([string]$path) { (Invoke-RestMethod -Uri "http://127.0.0.1:$HttpPort$path" -TimeoutSec 5) | ForEach-Object { $_ } }
function Find-Row([bool]$tls, [int]$port) { @(Get-Listing $tls | Where-Object { $_.Address -eq "127.0.0.1:$port" }) | Select-Object -First 1 }
function Wait-Row([bool]$tls, [int]$port, [scriptblock]$cond, [int]$seconds = 20) {
	$end = [DateTime]::Now.AddSeconds($seconds)
	do { $r = Find-Row $tls $port; if (& $cond $r) { return $r }; Start-Sleep -Milliseconds 300 } while ([DateTime]::Now -lt $end)
	return $r
}

# ---- peers --------------------------------------------------------------------------------------
function Start-Host([string]$dir, [hashtable]$extra) {
	$envs = @{ FCEUXK_NETTEST = (Join-Path $dir 'netplay.log'); FCEUXK_NETTEST_ROLE = 'host'; FCEUXK_NETTEST_NICK = 'Alice'
	           FCEUXK_NETTEST_PORT = $GamePort; FCEUXK_NETTEST_FRAMES = $Frames; FCEUXK_NETTEST_PLAYERS = 2 }
	foreach ($k in $extra.Keys) { $envs[$k] = $extra[$k] }
	return (Start-FkPeer -Exe $Exe -Dir $dir -Env $envs -Rom $romBytes)
}
# A guest whose session is opened from the Waiting Games dialog.
function Start-UiGuest([string]$dir, [string]$nick, [int]$frames = $Frames) {
	$envs = @{ FCEUXK_NETTEST = (Join-Path $dir 'netplay.log'); FCEUXK_NETTEST_ROLE = 'guest'; FCEUXK_NETTEST_BEGIN = 'ui'; FCEUXK_NETTEST_FRAMES = $frames }
	$g = Start-FkPeer -Exe $Exe -Dir $dir -Env $envs -Rom $romBytes
	$null = Wait-FkMainWindow $g.Process
	Start-Sleep -Milliseconds 800
	$net = Open-FkNetplay $g.Process
	Set-FkText $net $IDC_FKN.Nick $nick
	[void][FkTestUi]::PostMessage($net, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	return $g
}
function Start-EnvGuest([string]$dir, [string]$nick, [hashtable]$extra = @{}) {
	$envs = @{ FCEUXK_NETTEST = (Join-Path $dir 'netplay.log'); FCEUXK_NETTEST_ROLE = 'guest'; FCEUXK_NETTEST_NICK = $nick
	           FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$GamePort"; FCEUXK_NETTEST_FRAMES = $Frames }
	foreach ($k in $extra.Keys) { $envs[$k] = $extra[$k] }
	return (Start-FkPeer -Exe $Exe -Dir $dir -Env $envs -Rom $romBytes)
}
# Waiting Games: directory, TLS box, Refresh. Returns @{ Window; Rows; Status }.
function Refresh-Games($peer, [string]$directory, [bool]$tls) {
	Invoke-FkMenu $peer.Process $ID_FK_WAITING_GAMES
	$w = Get-FkWindow $peer.Process 'Waiting Games'
	Set-FkText $w $IDC_FKN.Directory $directory
	Set-FkCheck $w $IDC_FKN.DirectoryTls $tls
	Invoke-FkClick $w $IDC_FKN.Refresh
	$status = Wait-FkText $w $IDC_FKN.DirectoryStatus '^(Select a game|No games|Could|The directory)' 15000
	return @{ Window = $w; Rows = [FkTestUi]::ListRows((Get-FkItem $w $IDC_FKN.Games)); Status = $status }
}
function Join-Row($list, [int]$port) {
	$rows = $list.Rows
	$index = -1
	for ($i = 0; $i -lt $rows.Count; $i++) { if ($rows[$i] -match "127\.0\.0\.1:$port$") { $index = $i } }
	if ($index -lt 0) { return $false }
	$lb = Get-FkItem $list.Window $IDC_FKN.Games
	[void][FkTestUi]::SendMessage($lb, 0x186, [IntPtr]$index, [IntPtr]::Zero)                            # LB_SETCURSEL
	[void][FkTestUi]::PostMessage($list.Window, $WM_COMMAND, [IntPtr]((1 -shl 16) -bor $IDC_FKN.Games), $lb)   # LBN_SELCHANGE
	Start-Sleep -Milliseconds 300
	Invoke-FkClick $list.Window $IDC_FKN.JoinListed
	return $true
}
function Wait-Exit($peers, [int]$seconds = 120) {
	$end = [DateTime]::Now.AddSeconds($seconds)
	foreach ($p in $peers) {
		$left = [int][Math]::Max(1000, ($end - [DateTime]::Now).TotalMilliseconds)
		if (-not $p.Process.WaitForExit($left)) { try { $p.Process.Kill() } catch {}; Write-Host "  (killed $($p.Dir))" }
	}
}
function Check-Sync($peers, [string]$what, [int]$frames = $Frames) {
	$logs = @($peers | ForEach-Object { Read-FkLog $_.Log })
	$ok = $true; $detail = @()
	for ($k = 0; $k -lt $logs.Count; $k++) {
		$from = [Math]::Max(0, $logs[$k].StartFrame)
		$c = if ($k) { Compare-FkFrames $logs[0] $logs[$k] $from $frames } else { @{ Missing = 0; Different = 0 } }
		$ok = $ok -and $logs[$k].Done -and $logs[$k].Exit -eq 0 -and $c.Missing -eq 0 -and $c.Different -eq 0
		$detail += "$(Split-Path $peers[$k].Dir -Leaf): exit $($logs[$k].Exit), $($c.Different) different"
	}
	Check $ok "$what ($($detail -join '; '))"
	return $logs
}
function Host-Directory($log) { @($log.Info | ForEach-Object { if ($_ -match 'directory=(.*)$') { $Matches[1] } }) }

# ---- the directory ---------------------------------------------------------------------------------
$certDir = Join-Path $OutDir 'certs'
$certs = & (Join-Path $PSScriptRoot 'make_test_certs.ps1') -Dir $certDir
$zdir = Join-Path $OutDir 'zbattle'
$null = New-Item -ItemType Directory -Path $zdir
$config = @{
	netplay_host = '127.0.0.1'; netplay_port = $NativePort; web = $true; http = $true; zsnes = $false; virtuanes = $true; fceuxk = $true; api = $true
	logging = @{ level = 'info'; console = $true; file = '' }
	https = @{ port = $HttpsPort; certificate = $certs.Chain; key = $certs.LeafKey; virtuanes_tls_port = $TlsPort }
}
[IO.File]::WriteAllText((Join-Path $zdir 'zbattle.json'), ($config | ConvertTo-Json -Depth 4))
$z = Start-Process -FilePath $ZBattle -ArgumentList '--host', '127.0.0.1', '--port', "$HttpPort", '--config', "`"$(Join-Path $zdir 'zbattle.json')`"" `
	-WorkingDirectory $zdir -RedirectStandardOutput (Join-Path $zdir 'out.log') -RedirectStandardError (Join-Path $zdir 'err.log') -PassThru -WindowStyle Hidden
$trusted = $false
try {
	$up = $false
	for ($i = 0; $i -lt 50 -and -not $up; $i++) { Start-Sleep -Milliseconds 200; try { $null = Get-Listing $false; $up = $true } catch {} }
	Check $up "ZBattle II answers on 127.0.0.1:$NativePort"
	if (-not $up) { throw "ZBattle II did not start: $(Get-Content (Join-Path $zdir 'err.log') -Raw)" }
	$trusted = Add-FkTempRoot $certs.Root $certs.RootThumbprint
	Check $trusted "test root trusted temporarily for the current user ($($certs.RootName))"
	$tlsUp = $false
	try { $null = Get-Listing $true; $tlsUp = $true } catch { Write-Host "  TLS listing: $_" }
	Check $tlsUp "ZBattle II answers TLS on 127.0.0.1:$TlsPort"

	$scenarios = @('tcp', 'udp', 'latejoin', 'tls', 'mismatch', 'chain', 'coexist', 'link')
	$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
	if ($Only.Count) { $scenarios = @($scenarios | Where-Object { $Only -contains $_ }) }
	foreach ($s in $scenarios) {
		Write-Host "== $s"
		$dir = Join-Path $OutDir $s
		switch ($s) {
			{ $_ -in 'tcp', 'udp' } {
				$udp = $s -eq 'udp'
				$players = if ($udp) { 2 } else { 3 }
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$NativePort"; FCEUXK_NETTEST_TRANSPORT = $(if ($udp) { 'udp' } else { 'tcp' })
					FCEUXK_NETTEST_MAX_PLAYERS = $players; FCEUXK_NETTEST_PLAYERS = $players }
				$listed = Wait-FkLog $h.Log 'directory=Listed' 20000
				Check ($null -ne $listed) "host listed after the directory's port check ($((Host-Directory (Read-FkLog $h.Log)) -join ' -> '))"
				$row = Find-Row $false $GamePort
				Check ($row -and $row.Players -eq 1 -and $row.Limit -eq $players -and $row.Transport -eq $(if ($udp) { 'udp' } else { 'tcp' })) "directory lists 127.0.0.1:$GamePort as 1/$players $($row.Transport)"
				$g = Start-UiGuest (Join-Path $dir 'Bob') 'Bob'
				$list = Refresh-Games $g "127.0.0.1:$NativePort" $false
				$mine = @($list.Rows | Where-Object { $_ -match "127\.0\.0\.1:$GamePort$" })
				$proto = if ($udp) { 'UDP' } else { 'TCP' }
				Check ($mine.Count -eq 1 -and $mine[0] -match "Alice \(1/$players\)\s+$proto\s+None") "Waiting Games shows the game: $($mine -join '')"
				Check (Join-Row $list $GamePort) 'Join from the Waiting Games dialog'
				$peers = @($h, $g)
				if (-not $udp) {
					$row = Wait-Row $false $GamePort { param($r) $r -and $r.Players -eq 2 }
					Check ($row -and $row.Players -eq 2) "COUNT: the directory shows 2/3 after the guest joined ($($row.Players))"
					$list = Refresh-Games $g "127.0.0.1:$NativePort" $false
					Check (@($list.Rows | Where-Object { $_ -match "\(2/3\).*127\.0\.0\.1:$GamePort$" }).Count -eq 1) "Refresh shows 2/3 ($($list.Rows -join ' | '))"
					$peers += Start-EnvGuest (Join-Path $dir 'Carol') 'Carol'
				}
				$started = Wait-FkLog $h.Log '^STARTED' 30000
				Check ($null -ne $started) 'the game started'
				$row = Wait-Row $false $GamePort { param($r) -not $r } 10
				Check (-not $row) 'the listing is removed when the game starts'
				Wait-Exit $peers
				$logs = Check-Sync $peers "$players players in sync"
				Check (@((Read-FkLog $g.Log).Lines -match '^BEGIN ui guest').Count -eq 1) 'the guest session was opened by the dialog'
			}
			'latejoin' {
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$NativePort"; FCEUXK_NETTEST_MAX_PLAYERS = 3
					FCEUXK_NETTEST_LATE_JOIN = 1; FCEUXK_NETTEST_FRAMES = 900 }
				$null = Wait-FkLog $h.Log 'directory=Listed' 20000
				$g = Start-EnvGuest (Join-Path $dir 'Bob') 'Bob' @{ FCEUXK_NETTEST_FRAMES = 900 }
				$null = Wait-FkLog $h.Log '^F 100 ' 30000
				$row = Find-Row $false $GamePort
				Check ($row -and $row.Players -eq 2 -and $row.Limit -eq 3) "a running late-join game stays listed as 2/3 ($($row.Players)/$($row.Limit))"
				$carol = Start-UiGuest (Join-Path $dir 'Carol') 'Carol' 900
				$list = Refresh-Games $carol "127.0.0.1:$NativePort" $false
				Check (@($list.Rows | Where-Object { $_ -match "\(2/3\).*127\.0\.0\.1:$GamePort$" }).Count -eq 1) "Waiting Games lists the running game as 2/3 ($($list.Rows -join ' | '))"
				Check (Join-Row $list $GamePort) 'Carol joins the running game from the Waiting Games dialog'
				$row = Wait-Row $false $GamePort { param($r) $r -and $r.Players -eq 3 } 30
				Check ($row -and $row.Players -eq 3) "COUNT 3 after the late join ($($row.Players)/$($row.Limit))"
				$joined = Wait-FkLog $carol.Log '^STARTED' 30000
				Check ($joined -match 'startFrame=([1-9]\d*)') "Carol started mid-game ($joined)"
				Wait-Exit @($h, $g, $carol)
				$null = Check-Sync @($h, $g, $carol) 'three players in sync' 900
				$row = Find-Row $false $GamePort
				Check (-not $row) 'the listing is removed when the game ends'
			}
			'tls' {
				$bad = Start-Host (Join-Path $dir 'plain-refused') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$NativePort"; FCEUXK_NETTEST_ENCRYPTION = 'data' }
				$null = $bad.Process.WaitForExit(20000)
				$bl = Read-FkLog $bad.Log
				Check (($bl.Lines -match '^BEGIN FAILED .*TLS directory').Count -eq 1) "an encrypted game is not listed on the plain directory ($(($bl.Lines -match '^BEGIN FAILED') -join ''))"
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$TlsPort"; FCEUXK_NETTEST_DIRECTORY_TLS = 1; FCEUXK_NETTEST_ENCRYPTION = 'data' }
				$null = Wait-FkLog $h.Log 'directory=Listed' 20000
				$hl = Read-FkLog $h.Log
				$fp = @($hl.Info | ForEach-Object { if ($_ -match 'fingerprint=([0-9a-f]{64})') { $Matches[1] } }) | Select-Object -Last 1
				$row = Find-Row $true $GamePort
				Check ($row -and $row.Encryption -eq 1 -and $row.Fingerprint -eq $fp) "TLS directory lists the game with level Data and the host fingerprint ($($row.Fingerprint))"
				Check (-not (Find-Row $false $GamePort)) 'the plain directory does not list the encrypted game'
				$g = Start-UiGuest (Join-Path $dir 'Bob') 'Bob'
				$plain = Refresh-Games $g "127.0.0.1:$NativePort" $false
				Check (@($plain.Rows | Where-Object { $_ -match ":$GamePort$" }).Count -eq 0) "Waiting Games without TLS does not show it ($($plain.Status))"
				$list = Refresh-Games $g "127.0.0.1:$TlsPort" $true
				$mine = @($list.Rows | Where-Object { $_ -match "127\.0\.0\.1:$GamePort$" })
				Check ($mine.Count -eq 1 -and $mine[0] -match 'TCP\s+Data') "Waiting Games with TLS shows it: $($mine -join '')"
				Check (Join-Row $list $GamePort) 'Join from the TLS list'
				Wait-Exit @($h, $g)
				$logs = Check-Sync @($h, $g) 'the encrypted game ran in sync'
				Check ($logs[1].Trust.Count -eq 0 -and ((@($logs[1].Info | ForEach-Object { if ($_ -match 'fingerprint=(\S+)') { $Matches[1] } }) | Select-Object -Last 1) -eq $fp)) 'the guest pinned the listed fingerprint (no trust prompt)'
				Check (($logs[1].Connections -join ' ') -match 'TLS') "the guest's connection is encrypted ($($logs[1].Connections -join ' | '))"
			}
			'mismatch' {
				$h1 = Start-Host (Join-Path $dir 'host1') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$TlsPort"; FCEUXK_NETTEST_DIRECTORY_TLS = 1; FCEUXK_NETTEST_TIMEOUT = 60 }
				$null = Wait-FkLog $h1.Log 'directory=Listed' 20000
				$g = Start-UiGuest (Join-Path $dir 'Bob') 'Bob'
				$list = Refresh-Games $g "127.0.0.1:$TlsPort" $true
				$old = Find-Row $true $GamePort
				$null = Stop-FkPeer $h1
				$null = Wait-Row $true $GamePort { param($r) -not $r } 10
				$h2 = Start-Host (Join-Path $dir 'host2') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$TlsPort"; FCEUXK_NETTEST_DIRECTORY_TLS = 1; FCEUXK_NETTEST_TIMEOUT = 60 }
				$null = Wait-FkLog $h2.Log 'directory=Listed' 20000
				$new = Find-Row $true $GamePort
				Check ($old -and $new -and $old.Fingerprint -ne $new.Fingerprint) "the second host on the same port has another certificate ($($old.Fingerprint.Substring(0,16))... vs $($new.Fingerprint.Substring(0,16))...)"
				Check (Join-Row $list $GamePort) 'Join the stale row'
				$ended = Wait-FkLog $g.Log '^ENDED' 20000
				Check ($ended -match 'differs from its ZBattle II listing') "the guest refuses the host: $ended"
				$hl = Read-FkLog $h2.Log
				Check (-not ($hl.Lines -match '^STARTED')) 'no game started with the refused guest'
				$null = Stop-FkPeer $h2; $null = Stop-FkPeer $g
			}
			'chain' {
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_CERT = $certs.Chain; FCEUXK_NETTEST_KEY = $certs.LeafKey; FCEUXK_NETTEST_ENCRYPTION = 'all' }
				$g = Start-EnvGuest (Join-Path $dir 'Bob') 'Bob'
				Wait-Exit @($h, $g)
				$logs = Check-Sync @($h, $g) 'game with the custom chain ran in sync'
				$fp = (@($logs[1].Info | ForEach-Object { if ($_ -match 'fingerprint=(\S+)') { $Matches[1] } }) | Select-Object -Last 1)
				Check ($logs[1].Trust.Count -eq 0 -and $fp -eq $certs.LeafFingerprint) "the guest verified the chain through the trusted root: no trust prompt (fingerprint $fp)"
			}
			'coexist' {
				$vnPort = $GamePort + 10
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$NativePort"; FCEUXK_NETTEST_TIMEOUT = 90 }
				$null = Wait-FkLog $h.Log 'directory=Listed' 20000
				# A VirtuaNES-K host with VirtuaNES-K's verbs and port check (HOST4, VNPROBE/VNPROOF).
				$vnListener = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Loopback, $vnPort)
				$vnListener.Start()
				$vn = New-LineClient '127.0.0.1' $NativePort
				$extra = @()
				try {
					$vn.Writer.WriteLine("HOST4`t$vnPort`t2`t$(ConvertTo-Hex 'VirtuaNES Game')`t$(ConvertTo-Hex 'Vicky')")
					$verify = $vn.Reader.ReadLine()
					$probe = Accept-Line $vnListener
					Check ($probe -and $probe.Line -eq 'VNPROBE') "the directory checks the VirtuaNES-K host with VNPROBE ($($probe.Line))"
					if ($probe) {
						$answer = [Text.Encoding]::ASCII.GetBytes(($verify -replace '^VERIFY', 'VNPROOF') + "`n")
						$probe.Stream.Write($answer, 0, $answer.Length); $probe.Client.Close()
					}
					Check ($vn.Reader.ReadLine() -eq 'OK') 'the VirtuaNES-K host is listed'

					$fk = @(Invoke-Directory 'FKLIST1' $false | Where-Object { $_ -like "GAME`t*" })
					$vnRows = @(Invoke-Directory 'LISTUDP' $false | Where-Object { $_ -like "GAME`t*" })
					$vn3 = @(Invoke-Directory 'LIST3' $false | Where-Object { $_ -like "GAME`t*" })
					$fkTls = @(Invoke-Directory 'FKLIST1' $true | Where-Object { $_ -like "GAME`t*" })
					$vnTls = @(Invoke-Directory 'LIST7' $true | Where-Object { $_ -like "GAME`t*" })
					$fkOnly = { param($rows) $rows.Count -eq 1 -and $rows[0] -like "GAME`t127.0.0.1:$GamePort`t*" }
					$vnOnly = { param($rows) $rows.Count -eq 1 -and $rows[0] -like "GAME`t127.0.0.1:$vnPort`t*" }
					Check (& $fkOnly $fk) "FKLIST1 lists only the FCEUXK game ($($fk -join ' | '))"
					Check ((& $vnOnly $vnRows) -and (& $vnOnly $vn3)) "LISTUDP and LIST3 list only the VirtuaNES-K game ($($vnRows -join ' | '))"
					Check ((& $fkOnly $fkTls) -and (& $vnOnly $vnTls)) 'the TLS listener keeps the platforms apart too (FKLIST1, LIST7)'
					$row = Find-Row $false $GamePort
					Check ($row -and $row.Fields -eq 11 -and $row.Version -match '^\d' -and $row.Transport -eq 'tcp' -and $row.Fingerprint -eq '-') "the FCEUXK row carries transport, encryption, force, fingerprint and version (FCEUXK $($row.Version))"

					$g = Start-UiGuest (Join-Path $dir 'Bob') 'Bob'
					$list = Refresh-Games $g "127.0.0.1:$NativePort" $false
					Check (@($list.Rows | Where-Object { $_ -match "127\.0\.0\.1:$GamePort$" }).Count -eq 1 -and @($list.Rows | Where-Object { $_ -match ":$vnPort$" }).Count -eq 0) "Waiting Games shows the FCEUXK game and not the VirtuaNES-K game ($($list.Rows -join ' | '))"
					$null = Stop-FkPeer $g

					# Neither host passes the other platform's port check.
					$fkProbe = New-LineClient '127.0.0.1' $GamePort
					$fkProbe.Writer.WriteLine('VNPROBE')
					$reply = try { $fkProbe.Reader.ReadLine() } catch { $null }
					$fkProbe.Client.Close()
					Check (-not $reply) "the FCEUXK host does not answer VNPROBE ($reply)"
					$claim = New-LineClient '127.0.0.1' $NativePort
					$claim.Writer.WriteLine("HOST4`t$GamePort`t2`t$(ConvertTo-Hex 'Claim')`t$(ConvertTo-Hex 'Mallory')")
					$null = $claim.Reader.ReadLine()
					$claimReply = $claim.Reader.ReadLine(); $claim.Client.Close()
					Check ($claimReply -eq 'ERR_PORT') "a VirtuaNES-K listing of the FCEUXK game port fails the port check ($claimReply)"
					$claim = New-LineClient '127.0.0.1' $NativePort
					$claim.Writer.WriteLine("FKHOST1`t$vnPort`t2`ttcp`t0`t0`t-`t0.1`t$(ConvertTo-Hex 'Claim')`t$(ConvertTo-Hex 'Mallory')")
					$null = $claim.Reader.ReadLine()
					$probe = Accept-Line $vnListener
					Check ($probe -and $probe.Line -eq 'FKPROBE1') "the directory checks an FCEUXK listing with FKPROBE1 ($($probe.Line))"
					if ($probe) { $probe.Client.Close() }   # a VirtuaNES-K host does not know FKPROBE1
					$claimReply = $claim.Reader.ReadLine(); $claim.Client.Close()
					Check ($claimReply -eq 'ERR_PORT') "an FCEUXK listing of the VirtuaNES-K game port fails ($claimReply)"

					$games = @(Get-Json '/api/v1/games')
					$fkGame = @($games | Where-Object { $_.platform -eq 'fceuxk' -and $_.port -eq $GamePort })
					$vnGame = @($games | Where-Object { $_.platform -eq 'virtuanes' -and $_.port -eq $vnPort })
					Check ($fkGame.Count -eq 1 -and $fkGame[0].url -eq "fceuxk://127.0.0.1:$GamePort" -and $fkGame[0].version -like 'FCEUXK *' -and $fkGame[0].encryption -eq 'None') "the JSON API lists the FCEUXK game ($($fkGame[0].url), $($fkGame[0].version))"
					Check ($vnGame.Count -eq 1 -and $vnGame[0].url -eq "virtuanes://127.0.0.1:$vnPort") "the JSON API lists the VirtuaNES-K game ($($vnGame[0].url))"
					$page = (Invoke-WebRequest -UseBasicParsing -Uri "http://127.0.0.1:$HttpPort/games" -TimeoutSec 5).Content
					Check ($page.Contains("href=`"fceuxk://127.0.0.1:$GamePort`"") -and $page.Contains('<td>FCEUXK ') -and $page.Contains("href=`"virtuanes://127.0.0.1:$vnPort`"")) 'the web page links the FCEUXK game (fceuxk://) next to the VirtuaNES-K game'
				} finally {
					$vn.Client.Close(); $vnListener.Stop()
				}
				$null = Stop-FkPeer $h
				$gone = Wait-Row $false $GamePort { param($r) -not $r } 10
				Check (-not $gone -and @(Invoke-Directory 'LISTUDP' $false | Where-Object { $_ -like "GAME`t*" }).Count -eq 0) 'both listings are removed when the hosts leave'
			}
			'link' {
				$h = Start-Host (Join-Path $dir 'host') @{ FCEUXK_NETTEST_DIRECTORY = "127.0.0.1:$NativePort"; FCEUXK_NETTEST_TRANSPORT = 'udp' }
				$null = Wait-FkLog $h.Log 'directory=Listed' 20000
				$game = @(Get-Json '/api/v1/games' | Where-Object { $_.platform -eq 'fceuxk' -and $_.port -eq $GamePort }) | Select-Object -First 1
				$url = $game.url
				Check ($url -eq "fceuxk://127.0.0.1:$($GamePort)?transport=udp") "ZBattle II links the UDP game as $url"
				# A guest without the ROM open (it is in its ROM folder), started through the registered fceuxk:// handler.
				$gd = Join-Path $dir 'Bob'
				$null = New-Item -ItemType Directory -Force -Path (Join-Path $gd 'roms')
				Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $gd
				[IO.File]::WriteAllBytes((Join-Path $gd 'roms\netplay-test.nes'), $romBytes)
				$guestExe = Join-Path $gd (Split-Path $Exe -Leaf)
				$key = 'HKCU:\Software\Classes\fceuxk'
				$hadHandler = Test-Path $key
				$registered = $false
				if ($hadHandler) { Write-Host "  (an fceuxk:// handler is already registered; the shell launch is skipped)" }
				else {
					$out = & (Join-Path $PSScriptRoot '..\..\scripts\register-links.ps1') -ClientExe $guestExe
					$registered = $true
					$command = (Get-Item "$key\shell\open\command").GetValue('')
					Check ($command -eq "`"$guestExe`" `"%1`"" -and (Get-Item $key).GetValue('URL Protocol') -eq '') "register-links.ps1 registers fceuxk:// ($out)"
					$again = try { & (Join-Path $PSScriptRoot '..\..\scripts\register-links.ps1') -ClientExe $Exe; $false } catch { $true }
					Check $again 'register-links.ps1 refuses to replace a handler for another executable'
				}
				try {
					$envs = @{ FCEUXK_NETTEST = (Join-Path $gd 'netplay.log'); FCEUXK_NETTEST_ROLE = 'guest'; FCEUXK_NETTEST_BEGIN = 'ui'; FCEUXK_NETTEST_FRAMES = $Frames }
					foreach ($k in $envs.Keys) { Set-Item -Path "Env:$k" -Value ([string]$envs[$k]) }
					try {
						if ($registered) { Start-Process $url } else { $null = Start-Process -FilePath $guestExe -ArgumentList "`"$url`"" -WorkingDirectory $gd -PassThru }
					} finally { foreach ($k in $envs.Keys) { Remove-Item -Path "Env:$k" -ErrorAction SilentlyContinue } }
					$proc = $null
					for ($i = 0; $i -lt 50 -and -not $proc; $i++) { Start-Sleep -Milliseconds 200; $proc = Get-Process | Where-Object { $_.Path -eq $guestExe } | Select-Object -First 1 }
					Check ($null -ne $proc) "the link started FCEUXK ($guestExe)"
					$g = @{ Process = $proc; Dir = $gd; Log = (Join-Path $gd 'netplay.log') }
					$net = Get-FkWindow $proc 'Network Play' 15000
					Check ($net -ne [IntPtr]::Zero) 'the link opened Network Play'
					$joinChecked = [int][FkTestUi]::SendMessage((Get-FkItem $net $IDC_FKN.Join), $BM_GETCHECK, [IntPtr]::Zero, [IntPtr]::Zero) -eq 1
					$udpSelected = [int][FkTestUi]::SendMessage((Get-FkItem $net $IDC_FKN.Protocol), 0x147, [IntPtr]::Zero, [IntPtr]::Zero) -eq 1   # CB_GETCURSEL
					$status = Wait-FkText $net $IDC_FKN.Status 'Press Connect' 5000
					Check ($joinChecked -and $udpSelected -and (Get-FkText $net $IDC_FKN.Address) -eq "127.0.0.1:$GamePort") "Join, the address and UDP are filled in ($status)"
					Set-FkText $net $IDC_FKN.Nick 'Bob'
					Invoke-FkClick $net $IDC_FKN.Connect
					$started = Wait-FkLog $h.Log '^STARTED' 30000
					Check ($null -ne $started) 'the game started after Connect'
					Wait-Exit @($h, $g)
					$null = Check-Sync @($h, $g) 'the guest from the link played in sync'
				} finally {
					if ($registered) { Remove-Item -Recurse -Force $key; Check (-not (Test-Path $key)) 'the test fceuxk:// handler was removed' }
				}
				$badDir = Join-Path $dir 'bad'
				$null = New-Item -ItemType Directory -Force -Path $badDir
				Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $badDir
				$bp = Start-Process -FilePath (Join-Path $badDir (Split-Path $Exe -Leaf)) -ArgumentList '"fceuxk://127.0.0.1:80"' -WorkingDirectory $badDir -PassThru
				$box = Get-FkWindow $bp 'Network Play' 15000
				$text = if ($box -ne [IntPtr]::Zero) { Get-FkText $box 0xFFFF } else { '' }
				Check ($text -match 'between 1024 and 65535') "a link with port 80 is refused with a message ($text)"
				if ($box -ne [IntPtr]::Zero) { Invoke-FkClick $box $IDOK }
				$null = Stop-FkPeer @{ Process = $bp }
			}
		}
	}
} finally {
	Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($OutDir, [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { try { $_.Kill() } catch {} }
	if ($trusted -or (Test-FkTempRoot $certs.RootThumbprint)) {
		$removed = Remove-FkTempRoot $certs.RootThumbprint
		Check $removed 'the temporary root was removed from the current user''s trusted roots'
	}
	if (-not $z.HasExited) { $z.Kill() }
}
Write-Host ''
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
