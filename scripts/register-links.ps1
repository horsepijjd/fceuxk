<#
.SYNOPSIS
Registers FCEUXK as the handler of fceuxk:// links for the current Windows user.

.DESCRIPTION
ZBattle II's web listing links FCEUXK waiting games as fceuxk://host:port (with ?transport=udp
for UDP games). Opening such a link starts FCEUXK, which opens Netplay > Network Play in Join
mode with the address and transport filled in; press Connect to join.
The handler goes to HKCU\Software\Classes\fceuxk, so no administrator rights are needed. An
existing handler for another program is left alone; review the key before changing it.
Without -ClientExe the script uses fceux64.exe or fceux.exe in its own folder (release ZIP),
then vc\x64\Release\fceux64.exe of a source checkout.
Runs in Windows PowerShell 5.1 and PowerShell 7.

.EXAMPLE
.\register-links.ps1
.\register-links.ps1 -ClientExe 'C:\Games\FCEUXK\fceux64.exe'
#>
param([string]$ClientExe = '')
$ErrorActionPreference = 'Stop'
if (!$ClientExe) {
	$candidates = @(
		(Join-Path $PSScriptRoot 'fceux64.exe'),
		(Join-Path $PSScriptRoot 'fceux.exe'),
		(Join-Path $PSScriptRoot '..\vc\x64\Release\fceux64.exe')
	)
	$ClientExe = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
	if (!$ClientExe) { throw 'FCEUXK was not found beside this script. Pass -ClientExe with the path of fceux64.exe or fceux.exe.' }
}
$exe = (Resolve-Path -LiteralPath $ClientExe).Path
$key = 'HKCU:\Software\Classes\fceuxk'
$command = '"' + $exe + '" "%1"'
if (Test-Path -LiteralPath $key) {
	$current = Get-Item -LiteralPath "$key\shell\open\command" -ErrorAction SilentlyContinue
	if (!$current -or $current.GetValue('') -ne $command) {
		throw "An existing FCEUXK URL handler is registered. Review $key before changing it."
	}
}
New-Item -Path "$key\shell\open\command" -Force | Out-Null
Set-Item -LiteralPath $key -Value 'URL:FCEUXK netplay'
New-ItemProperty -LiteralPath $key -Name 'URL Protocol' -Value '' -Force | Out-Null
Set-Item -LiteralPath "$key\shell\open\command" -Value $command
"Registered fceuxk:// with $exe"
