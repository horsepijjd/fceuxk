<#
.SYNOPSIS
Builds and runs the Kaillera protocol loopback test (kaillera_sync_test.cpp) with MSVC, using the
zlib bundled with the Win32 build. Exit code 0 = passed. See run_kaillera_sync.sh for g++.
#>
param(
	[ValidateSet('x64', 'x86')]
	[string]$Arch = 'x64',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-kaillera-sync'),
	[string]$VS2019 = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$null = New-Item -ItemType Directory -Force -Path $OutDir
$zlib = Join-Path $root 'src\drivers\win\zlib'
$zsrc = Get-ChildItem $zlib -Filter '*.c' | Where-Object { $_.Name -notmatch '^(example|minigzip|maketree|gz|unzip)' } | ForEach-Object { "`"$($_.FullName)`"" }
$sources = @(
	"`"$root\tests\fceuxk\kaillera_sync_test.cpp`"",
	"`"$root\src\fceuxk\kaillera_sync.cpp`"",
	"`"$root\src\fceuxk\sha256.cpp`""
) + $zsrc
$exe = Join-Path $OutDir "kaillera_sync_test_$Arch.exe"
$vcvars = Join-Path $VS2019 'VC\Auxiliary\Build\vcvarsall.bat'
$cmd = "`"$vcvars`" $Arch >nul 2>nul && cd /d `"$OutDir`" && cl /nologo /EHsc /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /I`"$zlib`" /I`"$root\src\fceuxk`" $($sources -join ' ') /Fe`"$exe`""
cmd /c $cmd | Where-Object { $_ -notmatch '^\S+\.c(pp)?$' } | Out-Host
if (-not (Test-Path $exe)) { throw 'Build failed.' }
& $exe
exit $LASTEXITCODE
