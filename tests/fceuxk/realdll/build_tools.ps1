<#
.SYNOPSIS
Builds the real-kailleraclient.dll test tools (x64 and x86) with Visual Studio 2019.

.DESCRIPTION
kvirt<bits>.dll   virtual mouse for n02's JUCE windows (patches kailleraclient.dll's imports of
                  GetCursorPos and friends in its own process; tests only)
kinject<bits>.exe loads kvirt into a running FCEUXK
kdllbench<bits>.exe  calls kailleraModifyPlayValues of a real DLL back-to-back and at 60/s
Output: <OutDir> (default: %TEMP%\fceuxk-realdll-tools).
#>
param(
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll-tools'),
	[string]$VS2019 = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional'
)
$ErrorActionPreference = 'Stop'
$null = New-Item -ItemType Directory -Force -Path $OutDir
$vcvars = Join-Path $VS2019 'VC\Auxiliary\Build\vcvarsall.bat'
foreach ($arch in 'x64', 'x86') {
	$bits = if ($arch -eq 'x64') { '64' } else { '32' }
	$obj = Join-Path $OutDir "obj$bits"
	$null = New-Item -ItemType Directory -Force -Path $obj
	$cmds = @(
		"cl /nologo /O2 /MT /LD `"$PSScriptRoot\kvirt.cpp`" /Fe`"$OutDir\kvirt$bits.dll`" /Fo`"$obj\\`" user32.lib",
		"cl /nologo /O2 /MT `"$PSScriptRoot\kinject.cpp`" /Fe`"$OutDir\kinject$bits.exe`" /Fo`"$obj\\`"",
		"cl /nologo /O2 /EHsc /MT `"$PSScriptRoot\kdllbench.cpp`" /Fe`"$OutDir\kdllbench$bits.exe`" /Fo`"$obj\\`" user32.lib")
	cmd /c "`"$vcvars`" $arch >nul 2>nul && $($cmds -join ' && ')" | Out-Host
	foreach ($f in "kvirt$bits.dll", "kinject$bits.exe", "kdllbench$bits.exe") {
		if (-not (Test-Path (Join-Path $OutDir $f))) { throw "Could not build $f" }
	}
}
"tools in $OutDir"
