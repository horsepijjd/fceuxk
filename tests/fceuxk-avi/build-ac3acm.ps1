<#
.SYNOPSIS
  Builds the AC-3 ACM codec (AC3ACM 2.2 by fccHandler, GPL) for the AVI tests.

.DESCRIPTION
  No AC-3 ACM encoder ships with Windows. The AVI tests load this build into
  the test process only (FK_AVI_ACM_DRIVERS for run-tests.ps1, -AcmDriver for
  e2e-fceux.ps1); nothing is installed system-wide. The source is the
  backup at https://github.com/Unrepentant-Atheist/AC-3-ACM-Codec (pinned
  commit below). Its assembly is written for YASM; NASM assembles it after two
  syntax changes ("[x wrt rip]" -> "[rel x]", -D_WIN64 for x64).
  Outputs <OutDir>\x86\AC3ACM.acm and <OutDir>\x64\AC3ACM.acm.

.EXAMPLE
  .\build-ac3acm.ps1 -Nasm C:\tools\nasm-2.16.03\nasm.exe -OutDir C:\work\ac3acm
#>
param(
	[Parameter(Mandatory = $true)] [string] $Nasm,
	[Parameter(Mandatory = $true)] [string] $OutDir,
	[string] $Source = '',
	[string] $Commit = '6577e66446b81603019cad0b1f63e18bab8a9b27',
	[string] $VcVars = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvarsall.bat'
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Nasm)) { throw "nasm.exe not found: $Nasm" }
if (-not (Test-Path -LiteralPath $VcVars)) { throw "vcvarsall.bat not found: $VcVars" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
if (-not $Source) { $Source = Join-Path $OutDir 'src' }
$ErrorActionPreference = 'Continue'
if (-not (Test-Path -LiteralPath (Join-Path $Source 'src\AC3ACM.cpp'))) {
	& git clone -q https://github.com/Unrepentant-Atheist/AC-3-ACM-Codec.git $Source 2>&1 | Out-Host
}
& git -C $Source checkout -q $Commit 2>&1 | Out-Host
if ($LASTEXITCODE -ne 0) { throw "cannot check out $Commit" }
$ErrorActionPreference = 'Stop'

$asm = Join-Path $OutDir 'AC3ASM.asm'
$text = [IO.File]::ReadAllText((Join-Path $Source 'src\AC3ASM.asm')) -replace '\[(\w+) wrt rip\]', '[rel $1]'
[IO.File]::WriteAllText($asm, $text)
# AC3ACM.rc includes the MFC afxres.h; the Windows SDK's winres.h has what it needs.
[IO.File]::WriteAllText((Join-Path $OutDir 'afxres.h'),
	"#include <windows.h>`r`n#include <winres.h>`r`n#ifndef IDC_STATIC`r`n#define IDC_STATIC (-1)`r`n#endif`r`n")

$a52 = Join-Path $Source 'a52dec-0.7.5-cvs'
$c = @('src\AC3ACM.cpp', 'src\ac3enc\ac3enc.cpp') | ForEach-Object { '"' + (Join-Path $Source $_) + '"' }
$c += @('bit_allocate.c', 'bitstream.c', 'downmix.c', 'imdct.c', 'parse.c') | ForEach-Object { '"' + (Join-Path $a52 "liba52\$_") + '"' }
$includes = "/I`"$a52\liba52`" /I`"$a52\include`" /I`"$a52\vc++`" /I`"$Source\src\ac3enc`""
foreach ($arch in 'x86', 'x64') {
	$dir = Join-Path $OutDir $arch
	New-Item -ItemType Directory -Force -Path $dir | Out-Null
	$format = if ($arch -eq 'x64') { 'win64 -D_WIN64' } else { 'win32' }
	$defs = if ($arch -eq 'x64') { '/D_WIN64 /D_AMD64_ /D_M_AMD64' } else { '/DWIN32' }
	$cmd = "@echo off`r`ncall `"$VcVars`" $arch >nul 2>&1`r`ncd /d `"$dir`" || exit /b 1`r`n" +
		"`"$Nasm`" -f $format -w-label-orphan -o AC3ASM.obj `"$asm`" || exit /b 1`r`n" +
		"rc /nologo /i `"$OutDir`" /fo AC3ACM.res `"$Source\src\AC3ACM.rc`" || exit /b 1`r`n" +
		"cl /nologo /O2 /MT /W1 /LD /DNDEBUG $defs /D_WINDOWS /D_USRDLL /DAC3ACM_EXPORTS /D__restrict=restrict " +
		"/D_CRT_SECURE_NO_WARNINGS $includes $($c -join ' ') AC3ASM.obj AC3ACM.res /FeAC3ACM.acm " +
		"/link /DEF:`"$Source\src\AC3ACM.def`" winmm.lib msacm32.lib user32.lib advapi32.lib || exit /b 1`r`n"
	$script = Join-Path $dir 'build.cmd'
	[IO.File]::WriteAllText($script, $cmd)
	$ErrorActionPreference = 'Continue'
	& cmd.exe /c "`"$script`" > `"$dir\build.log`" 2>&1"
	$ErrorActionPreference = 'Stop'
	if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath (Join-Path $dir 'AC3ACM.acm'))) {
		Get-Content (Join-Path $dir 'build.log') -Tail 20 | Out-Host
		throw "$arch build failed"
	}
	Write-Host "$arch -> $(Join-Path $dir 'AC3ACM.acm')"
}
