<#
.SYNOPSIS
Builds and packages FCEUXK for Windows (Win32 GUI): ROM database, wolfSSL, the emulator and the release ZIPs.

.DESCRIPTION
1. Regenerates src\fceuxk\romdb.bin from the newest local No-Intro dats (scripts\fceuxk-romdb.ps1).
   Dat-o-Matic puts downloads behind a terms page and bans automated clients, so nothing is downloaded.
   Get the dats from https://datomatic.no-intro.org (Download > Standard DAT, include aftermarket,
   other options default) for "Nintendo - Nintendo Entertainment System (Headered)",
   "Nintendo - Family Computer Disk System (FDS)" and optionally "Nintendo - Family Computer Network System",
   and put them in -DatDirectory. Without dats the committed romdb.bin is used.
2. Initializes the third_party\wolfssl submodule if needed and builds wolfSSL for each platform.
3. Builds vc\vc14_fceux.sln.
4. Writes dist\fceuxk-<version>-win32.zip and -win64.zip.

Runs in Windows PowerShell 5.1 and PowerShell 7 with Visual Studio 2019 installed.

.EXAMPLE
.\scripts\build-fceuxk.ps1
.\scripts\build-fceuxk.ps1 -Platform x64 -DatDirectory D:\dats
#>
param(
	[ValidateSet('x64', 'Win32')]
	[string[]]$Platform = @('Win32', 'x64'),
	[ValidateSet('Release', 'PublicRelease')]
	[string]$Configuration = 'Release',
	[string[]]$DatDirectory,
	[switch]$SkipRomDb,
	[switch]$RebuildWolfSSL,
	[switch]$NoPackage,
	[string]$OutputDirectory,
	[string]$MSBuild = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\MSBuild\Current\Bin\MSBuild.exe'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $repo 'dist' }

function Invoke-Step([string]$name, [scriptblock]$body) {
	Write-Host "==> $name" -ForegroundColor Cyan
	$global:LASTEXITCODE = 0
	& $body
	if ($LASTEXITCODE -and $LASTEXITCODE -ne 0) { throw "$name failed (exit $LASTEXITCODE)" }
}

$versionHeader = Get-Content -Raw (Join-Path $repo 'src\fceuxk\version.h')
if ($versionHeader -notmatch 'FCEUXK_VERSION_STRING\s+"([^"]+)"') { throw 'FCEUXK_VERSION_STRING not found in src\fceuxk\version.h' }
$version = $Matches[1]

if (-not (Test-Path -LiteralPath $MSBuild)) {
	$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
	if (Test-Path $vswhere) { $MSBuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1 }
	if (-not $MSBuild -or -not (Test-Path -LiteralPath $MSBuild)) { throw 'MSBuild.exe not found; pass -MSBuild.' }
}

if (-not $SkipRomDb) {
	Invoke-Step 'ROM database' {
		$romdbArgs = @{}
		if ($DatDirectory) { $romdbArgs.DatDirectory = $DatDirectory }
		& (Join-Path $repo 'scripts\fceuxk-romdb.ps1') @romdbArgs
	}
}

if (-not (Test-Path (Join-Path $repo 'third_party\wolfssl\CMakeLists.txt'))) {
	Invoke-Step 'wolfSSL submodule' { git -C $repo submodule update --init third_party/wolfssl }
}

foreach ($p in $Platform) {
	$lib = Join-Path $repo "build\wolfssl\$p\Release\wolfssl.lib"
	if ($RebuildWolfSSL -or -not (Test-Path $lib)) {
		Invoke-Step "wolfSSL $p" {
			$wolfArgs = @{ Platform = $p; Configuration = 'Release' }
			if ($RebuildWolfSSL) { $wolfArgs.Clean = $true }
			& (Join-Path $repo 'scripts\build-wolfssl.ps1') @wolfArgs
		}
	}
	Invoke-Step "FCEUXK $p $Configuration" {
		& $MSBuild (Join-Path $repo 'vc\vc14_fceux.sln') /m /nologo /v:minimal "/p:Configuration=$Configuration" "/p:Platform=$p"
	}
}

if ($NoPackage) { return }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$null = New-Item -ItemType Directory -Force -Path $OutputDirectory
$output = Join-Path $repo 'output'
$docs = @(
	@{ Source = Join-Path $repo 'FCEUXK.md'; Name = 'README.md' },
	@{ Source = Join-Path $repo 'RELEASE-NOTES-FCEUXK.md'; Name = 'RELEASE-NOTES.md' },
	@{ Source = Join-Path $repo 'readme.md'; Name = 'FCEUX-README.md' },
	@{ Source = Join-Path $repo 'COPYING'; Name = 'COPYING.txt' },
	@{ Source = Join-Path $repo 'kaillera\OPEN-KAILLERA-LICENSE.txt'; Name = 'OPEN-KAILLERA-LICENSE.txt' },
	@{ Source = Join-Path $repo 'third_party\wolfssl\COPYING'; Name = 'WOLFSSL-COPYING.txt' }
)

foreach ($p in $Platform) {
	$stage = Join-Path $OutputDirectory "stage-$p"
	if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
	$null = New-Item -ItemType Directory -Path $stage
	if ($p -eq 'Win32') {
		$files = @(
			@{ Source = Join-Path $output 'fceux.exe'; Name = 'fceux.exe' },
			@{ Source = Join-Path $output 'lua5.1.dll'; Name = 'lua5.1.dll' },
			@{ Source = Join-Path $output 'lua51.dll'; Name = 'lua51.dll' },
			@{ Source = Join-Path $output '7z.dll'; Name = '7z.dll' },
			@{ Source = Join-Path $repo 'kaillera\x86\kailleraclient.dll'; Name = 'kailleraclient.dll' }
		)
		$zipName = "fceuxk-$version-win32.zip"
	} else {
		$bin = Join-Path $repo "vc\x64\$Configuration"
		$files = @(
			@{ Source = Join-Path $bin 'fceux64.exe'; Name = 'fceux64.exe' },
			@{ Source = Join-Path $repo 'src\drivers\win\lua\x64\lua5.1.dll'; Name = 'lua5.1.dll' },
			@{ Source = Join-Path $repo 'src\drivers\win\lua\x64\lua51.dll'; Name = 'lua51.dll' },
			@{ Source = Join-Path $repo 'src\drivers\win\7z_64.dll'; Name = '7z_64.dll' },
			@{ Source = Join-Path $repo 'kaillera\x64\kailleraclient.dll'; Name = 'kailleraclient.dll' }
		)
		$zipName = "fceuxk-$version-win64.zip"
	}
	$files += @{ Source = Join-Path $repo 'src\auxlib.lua'; Name = 'auxlib.lua' }
	$files += @{ Source = Join-Path $repo 'scripts\register-links.ps1'; Name = 'register-links.ps1' }
	foreach ($optional in 'fceux.chm', 'taseditor.chm') {
		$path = Join-Path $output $optional
		if (Test-Path $path) { $files += @{ Source = $path; Name = $optional } }
	}
	foreach ($f in $files + $docs) {
		if (-not (Test-Path -LiteralPath $f.Source)) { throw "Missing package file: $($f.Source)" }
		Copy-Item -LiteralPath $f.Source -Destination (Join-Path $stage $f.Name)
	}
	foreach ($dir in 'palettes', 'luaScripts', 'tools') {
		$path = Join-Path $output $dir
		if (Test-Path $path) { Copy-Item -Recurse -LiteralPath $path -Destination (Join-Path $stage $dir) }
	}
	$zip = Join-Path $OutputDirectory $zipName
	if (Test-Path $zip) { Remove-Item -Force $zip }
	# Entry names use "/" so every unzip tool keeps the folders (Windows PowerShell 5.1's
	# CreateFromDirectory writes "\").
	$archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
	try {
		$root = (Resolve-Path -LiteralPath $stage).Path.TrimEnd('\') + '\'
		foreach ($file in Get-ChildItem -LiteralPath $stage -Recurse -File) {
			$entry = $file.FullName.Substring($root.Length).Replace('\', '/')
			$null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal)
		}
	} finally {
		$archive.Dispose()
	}
	Remove-Item -Recurse -Force $stage
	Write-Host "Wrote $zip"
}
