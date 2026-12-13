<#
.SYNOPSIS
Windows host, Linux Qt guest: a Win32 FCEUXK hosts native netplay games (self-test mode,
listening on every interface) and a Qt FCEUXK in WSL joins them through the Windows address seen
from WSL, for the cross scenarios of netplay_qt_e2e.py (cross-tcp, cross-udp, cross-tcp-data,
cross-udp-all). The logs are compared with compare_netplay_logs.py.

.DESCRIPTION
WSL in NAT mode reaches Windows at its default gateway address; WSL in mirrored mode at
127.0.0.1 (both are found automatically). Inbound connections from WSL pass the Windows
firewall only for programs that are allowed to listen on non-loopback addresses. The script
changes no firewall settings: -HostDir must be a folder whose fceux64.exe/fceux.exe path has an
inbound allow rule for TCP and UDP (on the test machine that is the host folder of
run_netplay_ui_smoke.ps1, allowed by the user earlier). The executable is copied there. If the
Windows firewall asks, the connection is refused and the test fails; nothing is clicked.
-WslSource and -WslExe are the LF clone and the Qt build inside WSL.
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$HostDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-ui\host'),
	[string]$WslSource = '~/fksrc-nettest',
	[string]$WslExe = '~/fkbuild-nettest/src/fceux',
	[string]$WslOut = '/tmp/fceuxk-cross-winhost',
	[string[]]$Scenarios = @('cross-tcp', 'cross-udp', 'cross-tcp-data', 'cross-udp-all'),
	[int]$Frames = 600,
	[switch]$WslDisplay      # run the Qt guest on the WSLg display instead of Xvfb
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
$Scenarios = @($Scenarios | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$settings = @{
	'cross-tcp' = @{ Transport = 'tcp'; Rollback = 1; Port = 4301; Encryption = 'none' }
	'cross-udp' = @{ Transport = 'udp'; Rollback = 1; Port = 4303; Encryption = 'none' }
	'cross-tcp-data' = @{ Transport = 'tcp'; Rollback = 1; Port = 4305; Encryption = 'data' }
	'cross-udp-all' = @{ Transport = 'udp'; Rollback = 0; Port = 4307; Encryption = 'all' }
}
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "  PASS: $what" } else { Write-Host "  FAIL: $what" -ForegroundColor Red; $script:fails++ } }
function Wsl([string]$cmd) { $ErrorActionPreference = 'Continue'; & wsl.exe -e bash -lc $cmd 2>&1 }

# The Windows address seen from WSL.
$gateway = (Wsl "ip route show default | awk '{print `$3; exit}'" | Select-Object -Last 1).Trim()
$mirrored = (Wsl 'wslinfo --networking-mode 2>/dev/null' | Select-Object -Last 1) -match 'mirrored'
$winAddress = if ($mirrored) { '127.0.0.1' } else { $gateway }
Write-Host "Windows address from WSL: $winAddress ($(if ($mirrored) { 'mirrored' } else { 'NAT' }) networking)"
Check ($winAddress -match '^\d+\.\d+\.\d+\.\d+$') 'found the Windows address'

foreach ($name in $Scenarios) {
	$s = $settings[$name]
	Write-Host "== $name (Windows host, Linux guest)"
	if (Test-Path $HostDir) { Remove-Item -Recurse -Force $HostDir }
	$log = Join-Path $HostDir 'netplay.log'
	$envs = @{ FCEUXK_NETTEST = $log; FCEUXK_NETTEST_ROLE = 'host'; FCEUXK_NETTEST_NICK = 'WinHost'
		FCEUXK_NETTEST_TRANSPORT = $s.Transport; FCEUXK_NETTEST_ROLLBACK = $s.Rollback; FCEUXK_NETTEST_PORT = $s.Port
		FCEUXK_NETTEST_LOOPBACK = 0; FCEUXK_NETTEST_PLAYERS = 2; FCEUXK_NETTEST_FRAMES = $Frames; FCEUXK_NETTEST_ENCRYPTION = $s.Encryption }
	$h = Start-FkPeer -Exe $Exe -Dir $HostDir -Env $envs
	$null = Wait-FkLog $log '^LOBBYINFO' 20000
	$display = if ($WslDisplay) { 'FK_USE_DISPLAY=1' } else { 'FK_USE_DISPLAY=0' }
	$guestOut = Wsl ". ~/fkdeps/env.sh; rm -rf $WslOut-$name; $display FK_E2E_ROLE=guest FK_E2E_NICK=LinuxGuest FK_E2E_ADDRESS=${winAddress}:$($s.Port) FK_E2E_LOOPBACK=0 FK_E2E_FRAMES=$Frames bash $WslSource/tests/fceuxk/run_netplay_qt_e2e.sh $WslExe $WslOut-$name $name"
	$guestOut | Where-Object { $_ -match 'log:|FAIL|PASS|\|' } | Select-Object -First 12 | ForEach-Object { Write-Host "     $_" }
	if (-not $h.Process.WaitForExit(60000)) { try { $h.Process.Kill() } catch {}; Write-Host '  (killed the Windows host)' }
	$hl = Read-FkLog $log
	Check ($hl.Done -and $hl.Exit -eq 0) "Windows host finished $Frames frames (exit $($hl.Exit))"
	$wlog = "/mnt/" + $log.Substring(0, 1).ToLowerInvariant() + $log.Substring(2).Replace('\', '/')
	$cmp = Wsl "python3 $WslSource/tests/fceuxk/compare_netplay_logs.py $Frames '$wlog' $WslOut-$name/$name-guest/netplay.log"
	$cmp | ForEach-Object { Write-Host "     | $_" }
	Check ($LASTEXITCODE -eq 0) 'Windows host and Linux guest logs are identical for every frame and chat line'
	$conn = ($hl.Connections -join ' | ')
	switch ($s.Encryption) {
		'none' { Check ($conn -match 'Plaintext' -and $conn -notmatch 'TLS') "plaintext game connection ($conn)" }
		'data' { Check ($conn -match 'TLS' -and $conn -match 'plaintext gameplay') "Data encryption ($conn)" }
		'all' { Check ($conn -match 'TLS' -and $conn -notmatch 'plaintext gameplay') "All encryption ($conn)" }
	}
	$movie = Get-FkMovies $HostDir | Select-Object -First 1
	$text = if ($movie) { [IO.File]::ReadAllText($movie.FullName) } else { '' }
	Check ($text -match '(?m)^comment author WinHost, LinuxGuest\r?$' -and $text -match '(?m)^subtitle \d+ LinuxGuest: hello from P2') 'Windows movie has both authors and the Linux guest''s chat'
}
Write-Host ''
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
