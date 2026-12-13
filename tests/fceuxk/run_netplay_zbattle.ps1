<#
.SYNOPSIS
FCEUXK native netplay with the real ZBattle II directory (Win32): waiting-game listings on the
plain native port (7846) and the TLS listener (7847), the Waiting Games dialog, COUNT updates,
late-join games, fingerprint pinning, and a custom certificate chain trusted through a
temporary root.

.DESCRIPTION
Starts zbattle-ii.exe (-ZBattle) on 127.0.0.1 with a configuration in the scratch folder: native
port 7846, HTTPS on -HttpsPort with virtuanes_tls_port 7847, and a server certificate for
127.0.0.1 from make_test_certs.ps1. The test root is added to the current user's trusted roots
(temp_trust.ps1 answers the Windows confirmation) and removed at the end, also on failure.
The hosts list their games through the self-test options (FCEUXK_NETTEST_DIRECTORY); the guests
use Netplay > Waiting Games (Refresh, select a row, Join) and the netplay self-test runs the
game (FCEUXK_NETTEST_BEGIN=ui). The script reads the directory itself (LISTUDP on 7846, LIST7
over TLS on 7847) to check what is published.
Scenarios:
  tcp        plain listing of a TCP game: the directory checks the port (VNPROBE), the row shows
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
		$verb = [Text.Encoding]::ASCII.GetBytes($(if ($tls) { "LIST7`n" } else { "LISTUDP`n" }))
		$stream.Write($verb, 0, $verb.Length); $stream.Flush()
		$rows = Read-Lines $stream
	} finally { $client.Close() }
	# GAME addr players limit title nick [encryption force fingerprint] transport
	return @($rows | Where-Object { $_ -like "GAME`t*" } | ForEach-Object {
		$f = $_ -split "`t"
		$o = @{ Address = $f[1]; Players = [int]$f[2]; Limit = [int]$f[3]; Transport = $f[-1] }
		if ($tls) { $o.Encryption = [int]$f[6]; $o.Fingerprint = $f[8] }
		$o
	})
}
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
	netplay_host = '127.0.0.1'; netplay_port = $NativePort; web = $true; http = $true; zsnes = $false; virtuanes = $true; api = $true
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

	$scenarios = @('tcp', 'udp', 'latejoin', 'tls', 'mismatch', 'chain')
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
