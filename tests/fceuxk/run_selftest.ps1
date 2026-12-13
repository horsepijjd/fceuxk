<#
.SYNOPSIS
Runs the FCEUXK in-emulator self-test (src/fceuxk/selftest.cpp) with a built Win32 executable.

.DESCRIPTION
Copies the executable into a scratch folder (so the user's fceux.cfg, saves and movies are not
touched), writes fixture ROMs (an MMC1 game with battery RAM, plain/zipped copies for the ROM
catalog), starts the emulator with FCEUXK_SELFTEST set and prints the log. Exit code 0 = passed.
Runs in Windows PowerShell 5.1 and PowerShell 7.
#>
param(
	[string]$Exe = (Join-Path $PSScriptRoot '..\..\vc\x64\Release\fceux64.exe'),
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-selftest'),
	[int]$TimeoutSeconds = 180
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$Exe = (Resolve-Path $Exe).Path
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$null = New-Item -ItemType Directory -Path $OutDir, (Join-Path $OutDir 'roms\sub'), (Join-Path $OutDir 'movies'), (Join-Path $OutDir 'zipsrc')
Get-ChildItem (Split-Path $Exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $OutDir
$testExe = Join-Path $OutDir (Split-Path $Exe -Leaf)

function New-Fixture([byte]$tag) {
	# iNES, mapper 1 (MMC1) with battery: 32 KiB PRG, 8 KiB CHR. Reset vector -> $C000: JMP $C000.
	$rom = New-Object byte[] (16 + 32768 + 8192)
	[byte[]]$header = 0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0
	[Array]::Copy($header, $rom, 16)
	$prg = 16
	$rom[$prg + 0x4000] = 0x4C; $rom[$prg + 0x4001] = 0x00; $rom[$prg + 0x4002] = 0xC0
	foreach ($v in 0x7FFA, 0x7FFC, 0x7FFE) { $rom[$prg + $v] = 0x00; $rom[$prg + $v + 1] = 0xC0 }
	$rom[$prg + 0x100] = $tag   # makes each fixture's hash different
	return ,$rom
}
function Write-Zip([string]$path, [string[]]$files) {
	$zip = [IO.Compression.ZipFile]::Open($path, 'Create')
	try { foreach ($f in $files) { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f, (Split-Path $f -Leaf)) } }
	finally { $zip.Dispose() }
}

$game = Join-Path $OutDir 'fixture.nes'
[IO.File]::WriteAllBytes($game, (New-Fixture 1))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'roms\fixture.nes'), (New-Fixture 1))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'roms\sub\Other Game.nes'), (New-Fixture 2))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'zipsrc\Zipped Game.nes'), (New-Fixture 3))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'zipsrc\Second.nes'), (New-Fixture 4))
[IO.File]::WriteAllBytes((Join-Path $OutDir 'roms\not a rom.nes'), [Text.Encoding]::ASCII.GetBytes('hello'))
Write-Zip (Join-Path $OutDir 'roms\single.zip') @((Join-Path $OutDir 'zipsrc\Zipped Game.nes'))
Write-Zip (Join-Path $OutDir 'roms\multi.zip') @((Join-Path $OutDir 'zipsrc\Zipped Game.nes'), (Join-Path $OutDir 'zipsrc\Second.nes'))

$log = Join-Path $OutDir 'selftest.log'
$env:FCEUXK_SELFTEST = $log
$env:FCEUXK_SELFTEST_ROMDIR = Join-Path $OutDir 'roms'
$env:FCEUXK_SELFTEST_MOVIEDIR = Join-Path $OutDir 'movies'
try {
	$p = Start-Process -FilePath $testExe -ArgumentList "`"$game`"" -WorkingDirectory $OutDir -PassThru
	if (-not $p.WaitForExit($TimeoutSeconds * 1000)) { $p.Kill(); throw "Self-test timed out after $TimeoutSeconds s" }
	$code = $p.ExitCode
} finally {
	Remove-Item Env:FCEUXK_SELFTEST, Env:FCEUXK_SELFTEST_ROMDIR, Env:FCEUXK_SELFTEST_MOVIEDIR -ErrorAction SilentlyContinue
}
if (Test-Path $log) { Get-Content $log } else { Write-Host 'No log written.' }
Write-Host "Exit code: $code"
exit $code
