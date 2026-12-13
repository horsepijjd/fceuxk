<#
.SYNOPSIS
"Run in background" and config saves during online games (Win32): netplay and Kaillera games
force the option on while they run; saving the configuration mid-game (Config > Save Config File)
must store the user's own value, and the option must be back to the user's value afterwards.

.DESCRIPTION
1. Makes a fceux.cfg with "Run in background" off (eoptions bit 0 clear).
2. Netplay: a host and a guest in the self-test mode (FCEUXK_NETTEST_*); once frames run, both
   save the configuration through the menu command; the saved eoptions must have bit 0 clear.
3. Kaillera: one player through the fake kailleraclient.dll of run_kaillera_e2e.ps1; the
   configuration is saved mid-game, then the window is closed (the exit saves again).
Runs in Windows PowerShell 5.1 and PowerShell 7. Exit code 0 = passed.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[ValidateSet('x64', 'x86')][string]$Arch = 'x64',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-bgrun-config'),
	[int]$Port = 4211,
	[string]$VS2019 = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional'
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
. (Join-Path $PSScriptRoot 'netplay_common.ps1')
. (Join-Path $PSScriptRoot 'kaillera_common.ps1')
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir
$ID_CONFIG_SAVECONFIGFILE = 40367
$fails = 0
function Check([bool]$ok, [string]$what) { if ($ok) { Write-Host "PASS: $what" } else { Write-Host "FAIL: $what" -ForegroundColor Red; $script:fails++ } }
function Get-Eoptions([string]$cfg) {
	$line = Get-Content $cfg | Where-Object { $_ -match '^"?eoptions"?\s+(-?\d+)' } | Select-Object -First 1
	if ($line -match '^"?eoptions"?\s+(-?\d+)') { return [int]$Matches[1] } else { return $null }
}

# 1. Base configuration: the defaults with "Run in background" off.
$base = Start-FkPeer -Exe $Exe -Dir (Join-Path $OutDir 'base') -NoRom
$null = Wait-FkMainWindow $base.Process
Start-Sleep -Milliseconds 800
$null = Stop-FkPeer $base
$cfgLines = @(Get-Content (Join-Path $base.Dir 'fceux.cfg'))
$defaultEo = Get-Eoptions (Join-Path $base.Dir 'fceux.cfg')
Check ($null -ne $defaultEo -and ($defaultEo -band 1)) "default eoptions has Run in background on ($defaultEo)"
$userEo = $defaultEo -band (-bnot 1)
$cfgLines = @($cfgLines | ForEach-Object { if ($_ -match '^"?eoptions"?\s') { '"eoptions" ' + $userEo } else { $_ } })

# 2. Netplay.
$peers = @()
foreach ($def in @(@{ Role = 'host'; Nick = 'Alice' }, @{ Role = 'guest'; Nick = 'Bob' })) {
	$pd = Join-Path $OutDir "netplay-$($def.Nick)"
	$envs = @{
		FCEUXK_NETTEST = (Join-Path $pd 'netplay.log'); FCEUXK_NETTEST_ROLE = $def.Role; FCEUXK_NETTEST_NICK = $def.Nick
		FCEUXK_NETTEST_PORT = $Port; FCEUXK_NETTEST_ADDRESS = "127.0.0.1:$Port"; FCEUXK_NETTEST_FRAMES = 900
	}
	$peers += Start-FkPeer -Exe $Exe -Dir $pd -Env $envs -Config $cfgLines
	Start-Sleep -Milliseconds 300
}
$running = Wait-FkLog $peers[0].Log '^F 200 ' 60000
Check ($null -ne $running) 'netplay game is running'
foreach ($p in $peers) {
	Remove-Item (Join-Path $p.Dir 'fceux.cfg')
	Invoke-FkMenu $p.Process $ID_CONFIG_SAVECONFIGFILE
}
$end = [DateTime]::Now.AddSeconds(10)
while ([DateTime]::Now -lt $end -and @($peers | Where-Object { -not (Test-Path (Join-Path $_.Dir 'fceux.cfg')) }).Count) { Start-Sleep -Milliseconds 200 }
foreach ($p in $peers) {
	$eo = Get-Eoptions (Join-Path $p.Dir 'fceux.cfg')
	$n = Split-Path $p.Dir -Leaf
	Check ($null -ne $eo -and -not ($eo -band 1) -and $eo -eq $userEo) "$n saved mid-game: eoptions $eo (user value $userEo, Run in background off)"
}
foreach ($p in $peers) { if (-not $p.Process.WaitForExit(60000)) { try { $p.Process.Kill() } catch {} } }
foreach ($p in $peers) { $l = Read-FkLog $p.Log; Check ($l.Done -and $l.Exit -eq 0) "$(Split-Path $p.Dir -Leaf) finished the netplay game (exit $($l.Exit))" }

# 3. Kaillera (one player, fake kailleraclient.dll).
$fixtureDir = Join-Path $OutDir 'fixture'
$null = New-Item -ItemType Directory -Path $fixtureDir
$fixtureDll = Join-Path $fixtureDir 'kailleraclient.dll'
$src = (Resolve-Path (Join-Path $PSScriptRoot 'kaillera_fixture.cpp')).Path
$vcvars = Join-Path $VS2019 'VC\Auxiliary\Build\vcvarsall.bat'
cmd /c "`"$vcvars`" $Arch >nul 2>nul && cl /nologo /EHsc /O2 /LD /MT `"$src`" /Fe`"$fixtureDll`" /Fo`"$fixtureDir\\`" user32.lib" | Out-Null
Check (Test-Path $fixtureDll) 'built the Kaillera fixture DLL'
$kdir = Join-Path $OutDir 'kaillera'
$kexe = New-KailleraTestDir $Exe $kdir
Copy-Item $fixtureDll (Join-Path $kdir 'kailleraclient.dll') -Force
[IO.File]::WriteAllLines((Join-Path $kdir 'fceux.cfg'), $cfgLines)
$krom = Join-Path $kdir 'roms\Kaillera Test.nes'
[IO.File]::WriteAllBytes($krom, (New-KailleraTestRom 7))
Set-Content -Encoding ASCII -Path (Join-Path $kdir 'n02.ini') -Value @('[kaillera]', "ip=$serverIp", 'nick=Solo')
$trace = Join-Path $kdir 'trace.txt'
$env:FKFIX_SESSION = 'fkbg' + [Guid]::NewGuid().ToString('N').Substring(0, 8); $env:FKFIX_PLAYER = '1'; $env:FKFIX_PLAYERS = '1'; $env:FKFIX_DELAY = '3'
$env:FKFIX_GAME = 'Kaillera Test'; $env:FKFIX_LOG = Join-Path $kdir 'fixture.log'; $env:FCEUXK_KAILLERA_TRACE = $trace
try { $kp = Start-Fceuxk $kexe $krom $kdir } finally { Remove-Item Env:FKFIX_*, Env:FCEUXK_KAILLERA_TRACE -ErrorAction SilentlyContinue }
Start-Sleep -Seconds 2
[void][FkKUser32]::PostMessage($kp.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_FK_KAILLERA, [IntPtr]::Zero)
$playing = Wait-File $trace '(?m)^P ' 60
Check $playing 'Kaillera game is running'
Start-Sleep -Seconds 1
$kcfg = Join-Path $kdir 'fceux.cfg'
Remove-Item $kcfg
[void][FkKUser32]::PostMessage($kp.MainWindowHandle, $WM_COMMAND, [IntPtr]$ID_CONFIG_SAVECONFIGFILE, [IntPtr]::Zero)
$end = [DateTime]::Now.AddSeconds(10)
while ([DateTime]::Now -lt $end -and -not (Test-Path $kcfg)) { Start-Sleep -Milliseconds 200 }
Start-Sleep -Milliseconds 300
$eo = Get-Eoptions $kcfg
Check ($null -ne $eo -and $eo -eq $userEo) "Kaillera: saved mid-game: eoptions $eo (user value $userEo, Run in background off)"
[void][FkKUser32]::PostMessage($kp.MainWindowHandle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
if (-not $kp.WaitForExit(40000)) { $kp.Kill(); Check $false 'Kaillera: FCEUXK exited' }
$eo = Get-Eoptions $kcfg
Check ($null -ne $eo -and $eo -eq $userEo) "Kaillera: saved at exit: eoptions $eo"
if ($fails) { Write-Host "FAILED ($fails)"; exit 1 } else { Write-Host 'ALL PASSED'; exit 0 }
