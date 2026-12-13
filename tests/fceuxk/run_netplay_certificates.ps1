<#
.SYNOPSIS
Netplay certificates through the Win32 UI: custom PEM certificates chosen with the Advanced
Encryption file pickers (a full chain with a separate key, and chain plus key in one file) in a
folder with non-ANSI characters, the guest's trust prompt (declined, then accepted), and the
fallback to a generated certificate when the files are unusable (on and off).

.DESCRIPTION
Certificates come from make_test_certs.ps1 (OpenSSL), in a folder named with Japanese and Greek letters. The hosts open
their session through Netplay > Network Play (FCEUXK_NETTEST_BEGIN=ui) after choosing the files
through Netplay > Encryption > Advanced > Certificate...; the guests join in the self-test mode
and answer the trust prompt (a message box) like a user. The self-test logs report the
fingerprints (LOBBYINFO), the prompt (TRUSTPROMPT) and the fallback (CERTFALLBACK).
Scenarios:
  chain      fullchain.pem + server.key: the first guest declines the prompt and is not admitted,
             the second accepts it; the fingerprint shown is the server certificate's; the game runs.
  combined   one file with the chain and the key, picked twice; a guest accepts and plays.
  fallback   an unusable file with "Use a generated certificate if the custom one fails" on: the
             host reports the fallback, the guest trusts the generated certificate on first use.
  nofallback the same with the option off: hosting fails with an error, no session.
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-certs'),
	[string[]]$Only = @(),
	[int]$Frames = 300,
	[int]$Port = 4221
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$certDir = Join-Path $OutDir ([string]::Concat([char]0x8A3C, [char]0x660E, [char]0x66F8, ' ', [char]0x03A9, [char]0x03BB))
$certs = & (Join-Path $PSScriptRoot 'make_test_certs.ps1') -Dir $certDir
$romBytes = New-TestRom
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:fails++ } }

function Start-Host([string]$name, [int]$port) {
	$dir = Join-Path $OutDir "$name\host"
	$envs = @{ FCEUXK_NETTEST = (Join-Path $dir 'netplay.log'); FCEUXK_NETTEST_ROLE = 'host'; FCEUXK_NETTEST_BEGIN = 'ui'
	           FCEUXK_NETTEST_PLAYERS = 2; FCEUXK_NETTEST_FRAMES = $Frames }
	$h = Start-FkPeer -Exe $Exe -Dir $dir -Env $envs -Rom $romBytes
	$null = Wait-FkMainWindow $h.Process
	Start-Sleep -Milliseconds 800
	return $h
}
function Start-Guest([string]$name, [string]$nick, [int]$port) {
	$dir = Join-Path $OutDir "$name\$nick"
	$envs = @{ FCEUXK_NETTEST = (Join-Path $dir 'netplay.log'); FCEUXK_NETTEST_ROLE = 'guest'; FCEUXK_NETTEST_NICK = $nick
	           FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$port"; FCEUXK_NETTEST_FRAMES = $Frames }
	return (Start-FkPeer -Exe $Exe -Dir $dir -Env $envs -Rom $romBytes)
}
# Waits for the guest's trust prompt and answers it. Returns the message text.
function Answer-Trust($guest, [int]$button) {
	$box = Get-FkWindow $guest.Process 'Network Play' 20000 '#32770'
	if ($box -eq [IntPtr]::Zero) { return $null }
	$static = [FkTestUi]::GetDlgItem($box, 0xFFFF)
	$text = if ($static -ne [IntPtr]::Zero) { [FkTestUi]::Text($static) } else { '' }
	[void][FkTestUi]::PostMessage($box, $WM_COMMAND, [IntPtr]$button, [IntPtr]::Zero)
	return $text
}
function Wait-Exit($peers, [int]$seconds = 120) {
	$end = [DateTime]::Now.AddSeconds($seconds)
	foreach ($p in $peers) {
		$left = [int][Math]::Max(1000, ($end - [DateTime]::Now).TotalMilliseconds)
		if (-not $p.Process.WaitForExit($left)) { try { $p.Process.Kill() } catch {}; Write-Host "  (killed $($p.Dir))" }
	}
}
function Check-Game($hostPeer, $guestPeer, [string]$what) {
	$hl = Read-FkLog $hostPeer.Log; $gl = Read-FkLog $guestPeer.Log
	$c = Compare-FkFrames $hl $gl 0 $Frames
	Check ($hl.Done -and $gl.Done -and $hl.Exit -eq 0 -and $gl.Exit -eq 0 -and $c.Missing -eq 0 -and $c.Different -eq 0) "$what (host exit $($hl.Exit), guest exit $($gl.Exit), $($c.Different) different, $($c.Missing) missing frames)"
	return @{ Host = $hl; Guest = $gl }
}
function Last-Fingerprint($log) {
	$fp = @($log.Info | ForEach-Object { if ($_ -match 'fingerprint=(\S+)') { $Matches[1] } } | Where-Object { $_ -ne '-' }) | Select-Object -Last 1
	return $fp
}

$scenarios = @('chain', 'combined', 'fallback', 'nofallback')
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Only.Count) { $scenarios = @($scenarios | Where-Object { $Only -contains $_ }) }
$n = 0
foreach ($s in $scenarios) {
	Write-Host "== $s"
	$port = $Port + 2 * $n; $n++
	$h = Start-Host $s $port
	$adv = Open-FkAdvancedEncryption $h.Process
	Check ($adv -ne [IntPtr]::Zero) 'Netplay > Encryption > Advanced... opens Advanced Encryption'
	switch ($s) {
		'chain' { $cert = $certs.Chain; $key = $certs.LeafKey }
		'combined' { $cert = $certs.Combined; $key = $certs.Combined }
		default { $cert = $certs.Broken; $key = $certs.Broken }
	}
	$picked = Set-FkCertificateFiles $h.Process $adv $cert $key
	$status = Wait-FkText $adv $IDC_FKN.CertStatus '^Custom certificate' 5000
	Check ($picked -and $status -eq "Custom certificate: $cert") "certificate chosen through the file pickers ($status)"
	if ($s -eq 'nofallback') {
		Set-FkCheck $adv $IDC_FKN.CertFallback $false
		Invoke-FkClick $adv $IDC_FKN.CertFallback
		Start-Sleep -Milliseconds 300
	}
	[void][FkTestUi]::PostMessage($adv, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
	$net = Start-FkUiHost $h.Process 'Alice' $port
	if ($s -eq 'nofallback') {
		$st = Wait-FkText $net $IDC_FKN.Status 'certificate' 10000
		Check ($st -match 'certificate' -and (Get-FkText $net $IDC_FKN.Connect) -eq 'Connect') "hosting fails without the fallback: $st"
		$null = Stop-FkPeer $h
		$cfg = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes((Join-Path $h.Dir 'fceux.cfg')))
		Check ($cfg -match "(?m)^fkNetCertificate $([regex]::Escape($cert))\r?$" -and $cfg -match '(?m)^fkNetCertFallback 0\r?$') 'fceux.cfg keeps the UTF-8 certificate path and the fallback option'
		continue
	}
	$st = Wait-FkText $net $IDC_FKN.Status 'Waiting for a player' 10000
	Check ($st -match 'Waiting for a player') "host is waiting: $st"
	$null = Wait-FkLog $h.Log '^LOBBYINFO fingerprint=[0-9a-f]' 10000
	$hostFp = Last-Fingerprint (Read-FkLog $h.Log)
	if ($s -eq 'fallback') {
		$hl = Read-FkLog $h.Log
		Check ($hl.Fallback.Count -eq 1 -and ($hl.Info -match 'custom-failed=1').Count -gt 0) "host fell back to a generated certificate ($($hl.Fallback -join '; '))"
		$chat = Get-FkWindow $h.Process 'Chat'
		$log = if ($chat -ne [IntPtr]::Zero) { Get-FkText $chat $IDC_FKCHAT.Log } else { '' }
		Check ($log -match 'generated') "the Chat window tells the user ($(($log -split "`r`n") -match 'generated' | Select-Object -First 1))"
		Check ($hostFp -and $hostFp -ne $certs.LeafFingerprint) "the host uses a generated certificate ($hostFp)"
		$g = Start-Guest $s 'Bob' $port
		Wait-Exit @($h, $g)
		$r = Check-Game $h $g 'the guest joined and played without a prompt'
		Check ($r.Guest.Trust.Count -eq 0 -and (Last-Fingerprint $r.Guest) -eq $hostFp) "guest trusted the generated certificate on first use (fingerprint $(Last-Fingerprint $r.Guest))"
		continue
	}
	Check ($hostFp -eq $certs.LeafFingerprint) "host serves the custom certificate (fingerprint $hostFp)"
	$guests = @()
	if ($s -eq 'chain') {
		$d = Start-Guest $s 'Decliner' $port
		$text = Answer-Trust $d $IDNO
		Check ($null -ne $text -and $text -match [regex]::Escape($certs.LeafFingerprint)) "first guest gets the trust prompt with the certificate fingerprint and declines"
		$null = $d.Process.WaitForExit(20000)
		$dl = Read-FkLog $d.Log
		Check ($dl.Trust -contains $certs.LeafFingerprint -and -not $dl.Done -and ($dl.Lines -match '^ENDED').Count -eq 1) "declining ends that guest's session ($(($dl.Lines -match '^ENDED') -join ''))"
		$hl = Read-FkLog $h.Log
		Check (-not ($hl.Lines -match '^STARTED')) 'the host did not start a game with the declined guest'
	}
	$g = Start-Guest $s 'Bob' $port
	$text = Answer-Trust $g $IDYES
	Check ($null -ne $text -and $text -match [regex]::Escape($certs.LeafFingerprint)) 'guest gets the trust prompt and accepts'
	Wait-Exit @($h, $g)
	$r = Check-Game $h $g 'game with the custom certificate ran in sync'
	Check ((Last-Fingerprint $r.Guest) -eq $certs.LeafFingerprint) "guest sees the custom certificate's fingerprint ($(Last-Fingerprint $r.Guest))"
}
Write-Host ''
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
