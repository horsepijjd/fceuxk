<#
.SYNOPSIS
Builds and optionally runs the FCEUXK netplay loopback test (tests/fceuxk-net/net_test.cpp).

.DESCRIPTION
Compiles the portable netplay library in src/fceuxk/net together with the test using the
Visual Studio 2019 compiler and the bundled wolfSSL from scripts/build-wolfssl.ps1 (built on
demand). The executable goes to build\tests\<Platform>\fceuxk-net-test.exe. The test is not
part of the emulator build.

.EXAMPLE
.\tests\fceuxk-net\build.ps1 -Platform x64 -Run
.\tests\fceuxk-net\build.ps1 -Platform Win32 -Run -Only games
#>
param(
    [ValidateSet('x64', 'Win32')]
    [string]$Platform = 'x64',
    [switch]$Run,
    # Runs one group: games, policies, force, certificates, refusals, state, directory, foreign.
    [string]$Only = '',
    [string]$VS2019 = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$wolf = Join-Path $root "build\wolfssl\$Platform\Release"
if (!(Test-Path -LiteralPath (Join-Path $wolf 'wolfssl.lib'))) {
    & (Join-Path $root 'scripts\build-wolfssl.ps1') -Platform $Platform -Configuration Release -VS2019 $VS2019
}
if (!$VS2019) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $VS2019 = & $vswhere -version '[16.0,17.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    }
    if (!$VS2019) { $VS2019 = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2019\Professional' }
}
$vcvars = Join-Path $VS2019 'VC\Auxiliary\Build\vcvarsall.bat'
if (!(Test-Path -LiteralPath $vcvars)) { throw "vcvarsall.bat not found: $vcvars" }

$output = Join-Path $root "build\tests\$Platform"
New-Item -ItemType Directory -Force -Path $output | Out-Null
$sources = @('api.cpp', 'directory.cpp', 'netutil.cpp', 'rollback.cpp', 'session.cpp', 'socket.cpp', 'tls.cpp', 'udp.cpp') |
    ForEach-Object { "`"$(Join-Path $root "src\fceuxk\net\$_")`"" }
$sources += "`"$(Join-Path $PSScriptRoot 'net_test.cpp')`""
$arch = if ($Platform -eq 'x64') { 'x64' } else { 'x86' }
$exe = Join-Path $output 'fceuxk-net-test.exe'
$flags = "/nologo /EHsc /W4 /O2 /MT /DNDEBUG /DFCEUXK_HAVE_WOLFSSL /D_WIN32_WINNT=0x0501 /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS /I`"$(Join-Path $wolf 'include')`" /I`"$(Join-Path $root 'third_party\wolfssl')`" /I`"$(Join-Path $root 'src')`""
$script = Join-Path $output 'build.cmd'
@(
    '@echo off',
    "call `"$vcvars`" $arch >nul || exit /b 1",
    "cd /d `"$output`"",
    "cl $flags $($sources -join ' ') /Fe`"$exe`" /link `"$(Join-Path $wolf 'wolfssl.lib')`" ws2_32.lib advapi32.lib crypt32.lib || exit /b 1"
) | Set-Content -LiteralPath $script -Encoding ASCII
& cmd.exe /d /c "`"$script`" 2>&1"
if ($LASTEXITCODE -ne 0) { throw 'The netplay test build failed.' }
Write-Host "Built $exe"
if ($Run) {
    Push-Location $output
    try {
        if ($Only) { & $exe $Only } else { & $exe }
        if ($LASTEXITCODE -ne 0) { throw "The netplay test failed ($LASTEXITCODE)." }
    } finally { Pop-Location }
}
