<#
.SYNOPSIS
Runs one FCEUXK netplay self-test peer (host, guest or spectator) on Windows, for tests between
machines or between the Win32 and the Qt build (for example a Linux Qt peer in WSL started with
tests/fceuxk/netplay_qt_e2e.py and FK_E2E_ROLE).

.DESCRIPTION
Copies the executable into a scratch folder, writes the test ROM of run_netplay_e2e.ps1 and starts
the netplay self-test (FCEUXK_NETTEST_*) listening and sending on every interface. Prints the
self-test log; compare the logs of the peers with tests/fceuxk/compare_netplay_logs.py.
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = this peer finished cleanly.

.EXAMPLE
.\tests\fceuxk\run_netplay_peer.ps1 -Role guest -Address 172.30.52.147:4301 -Transport udp -Rollback 1
#>
param(
	[ValidateSet('host', 'guest', 'spectator')][string]$Role = 'guest',
	[string]$Address = '127.0.0.1:4301',
	[int]$Port = 4301,
	[ValidateSet('tcp', 'udp')][string]$Transport = 'tcp',
	[int]$Rollback = 1,
	[int]$Delay = -1,
	[ValidateSet('none', 'data', 'all')][string]$Encryption = 'none',
	[int]$Players = 2,
	[int]$Frames = 600,
	[int]$TimeoutSeconds = 150,
	[string]$Nick = "Win$Role",
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-netplay-peer')
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path

function New-TestRom {
	# Same bytes as run_netplay_e2e.ps1 and netplay_qt_e2e.py.
	$rom = New-Object byte[] (16 + 32768 + 8192)
	[byte[]]$header = 0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0
	[Array]::Copy($header, $rom, 16)
	[byte[]]$code = @(
		0x78, 0xD8, 0xA2, 0xFF, 0x9A,
		0x2C, 0x02, 0x20, 0x10, 0xFB,
		0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40,
		0xA0, 0x18,
		0xAD, 0x16, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
		0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
		0xA0, 0x18,
		0xAD, 0x17, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
		0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
		0xE6, 0x03, 0xA6, 0x03, 0xA5, 0x00, 0x9D, 0x00, 0x02, 0x8D, 0x00, 0x60,
		0xA5, 0x01, 0x8D, 0x01, 0x60, 0x9D, 0x00, 0x61,
		0x4C, 0x05, 0xC0)
	[Array]::Copy($code, 0, $rom, 16 + 0x4000, $code.Length)
	foreach ($v in 0x7FFA, 0x7FFC, 0x7FFE) { $rom[16 + $v] = 0x00; $rom[16 + $v + 1] = 0xC0 }
	return ,$rom
}

$pd = Join-Path $OutDir "$Transport-$Role"
if (Test-Path $pd) { Remove-Item -Recurse -Force $pd }
$null = New-Item -ItemType Directory -Path $pd
Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $pd
$rom = Join-Path $pd 'netplay-test.nes'
[IO.File]::WriteAllBytes($rom, (New-TestRom))
$log = Join-Path $pd 'netplay.log'
$envs = @{
	FCEUXK_NETTEST = $log; FCEUXK_NETTEST_ROLE = $Role; FCEUXK_NETTEST_NICK = $Nick
	FCEUXK_NETTEST_TRANSPORT = $Transport; FCEUXK_NETTEST_ROLLBACK = [string]$Rollback
	FCEUXK_NETTEST_PORT = [string]$Port; FCEUXK_NETTEST_ADDRESS = $Address; FCEUXK_NETTEST_LOOPBACK = '0'
	FCEUXK_NETTEST_PLAYERS = [string]$Players; FCEUXK_NETTEST_SPECTATORS = '0'
	FCEUXK_NETTEST_FRAMES = [string]$Frames; FCEUXK_NETTEST_TIMEOUT = [string]$TimeoutSeconds
	FCEUXK_NETTEST_ENCRYPTION = $Encryption; FCEUXK_NETTEST_DELAY = [string]$Delay
}
foreach ($k in $envs.Keys) { Set-Item -Path "Env:$k" -Value $envs[$k] }
try {
	$p = Start-Process -FilePath (Join-Path $pd (Split-Path $Exe -Leaf)) -ArgumentList @("`"$rom`"") -WorkingDirectory $pd -PassThru
} finally {
	foreach ($k in $envs.Keys) { Remove-Item -Path "Env:$k" -ErrorAction SilentlyContinue }
}
if (-not $p.WaitForExit(($TimeoutSeconds + 30) * 1000)) { try { $p.Kill() } catch {}; Write-Host '(killed)' }
$lines = @(); if (Test-Path $log) { $lines = @(Get-Content $log) }
$frames = @($lines | Where-Object { $_ -match '^F ' }).Count
Write-Host "log: $log ($frames frames)"
$lines | Where-Object { $_ -notmatch '^F ' } | ForEach-Object { Write-Host "  | $_" }
if (($lines -match '^DONE').Count -and ($lines -match '^EXIT 0$').Count) { exit 0 } else { exit 1 }
