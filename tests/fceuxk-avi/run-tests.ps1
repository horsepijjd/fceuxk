<#
.SYNOPSIS
  Builds and runs the FCEUXK AVI recorder tests (Windows, MSVC).

.DESCRIPTION
  Compiles fk_avi_test.exe (the recorder, writer and ACM encoder from
  src/drivers/win plus the synthetic test driver) and fk_avi_check.exe
  (the structure checker for real recordings) with the VS2019 compiler,
  then runs the tests. The opendml and split tests write about 4.6 GB and
  2.3 GB; outputs are deleted after each test. Also builds fk_acm_list.exe,
  the ACM codec inventory (every driver, format tag and format, and what each
  encodes from mono 16-bit PCM at the FCEUX sound rates).

  The acm/acmall tests use every encoder the ACM selector offers. Codecs that
  are not installed system-wide (AC-3: build it with build-ac3acm.ps1) are
  loaded into the test process with FK_AVI_ACM_DRIVERS=path1.acm;path2.acm.
  FK_AVI_ACM_FILTER=text limits acm/acmall to cases whose label contains it.

.EXAMPLE
  .\run-tests.ps1                      # all tests, x64
  .\run-tests.ps1 -Arch x86 -Tests dwstart,rates,acm
  $env:FK_AVI_ACM_DRIVERS = 'C:\work\ac3acm\x64\AC3ACM.acm'; .\run-tests.ps1 -Tests acm,acmall
#>
param(
	[ValidateSet('x64', 'x86')] [string] $Arch = 'x64',
	[string[]] $Tests = @(),
	[string] $OutDir = '',
	[string] $VcVars = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvarsall.bat'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$win = Join-Path $here '..\..\src\drivers\win'
$build = Join-Path $here "build\$Arch"
if (-not $OutDir) { $OutDir = Join-Path $here 'out' }
New-Item -ItemType Directory -Force -Path $build, $OutDir | Out-Null
if (-not (Test-Path -LiteralPath $VcVars)) { throw "vcvarsall.bat not found: $VcVars" }

$sources = @(
	(Join-Path $here 'fk_avi_test.cpp'),
	(Join-Path $win 'fk_avi_recorder.cpp'),
	(Join-Path $win 'fk_avi_writer.cpp'),
	(Join-Path $win 'fk_avi_acm.cpp')
) | ForEach-Object { '"' + (Resolve-Path -LiteralPath $_).Path + '"' }
$flags = '/nologo /EHsc /O2 /W3 /MT /D_CRT_SECURE_NO_WARNINGS'
$test = Join-Path $build 'fk_avi_test.exe'
$check = Join-Path $build 'fk_avi_check.exe'
$checkSource = '"' + (Join-Path $here 'fk_avi_check.cpp') + '"'
$list = Join-Path $build 'fk_acm_list.exe'
$listSource = '"' + (Join-Path $here 'fk_acm_list.cpp') + '"'

$cmd = "@echo off`r`ncall `"$VcVars`" $Arch >nul 2>&1`r`ncd /d `"$build`" || exit /b 1`r`n" +
	"cl $flags /Fe`"$test`" $($sources -join ' ') 2>&1 || exit /b 1`r`n" +
	"cl $flags /Fe`"$check`" $checkSource 2>&1 || exit /b 1`r`n" +
	"cl $flags /Fe`"$list`" $listSource 2>&1 || exit /b 1`r`n"
$script = Join-Path $build 'build.cmd'
[System.IO.File]::WriteAllText($script, $cmd)
# Windows PowerShell 5.1 turns native stderr into errors under 'Stop'.
$ErrorActionPreference = 'Continue'
& cmd.exe /c "`"$script`""
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }

& $test $OutDir @Tests
$result = $LASTEXITCODE
Get-ChildItem -LiteralPath $OutDir -Filter 'fk_*.avi' -ErrorAction SilentlyContinue |
	Where-Object { $_.Length -gt 100MB -and $env:FK_AVI_KEEP -ne '1' } |
	Remove-Item -Force
exit $result
