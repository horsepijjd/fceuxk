<#
.SYNOPSIS
Builds src/fceuxk/romdb.bin, the No-Intro ROM name database compiled into FCEUXK.

.DESCRIPTION
Reads No-Intro Dat-o-Matic XML dats (standard dats with aftermarket entries included) for
  Nintendo - Nintendo Entertainment System (Headered)
  Nintendo - Family Computer Disk System (FDS)
  Nintendo - Family Computer Network System   (optional)
picks the newest dat of each system by <header><version>, and maps every ROM's SHA-256 to its
game name. The first name seen for a hash wins (dats in the order above, games in file order).

Dat-o-Matic downloads sit behind a terms page and the site bans automated clients, so this script
never downloads anything. Put the dats in -DatDirectory. If no dat is found the existing romdb.bin
is kept and the script says where to get the dats.

Hash rule used by FCEUXK when looking up a ROM: SHA-256 of the ROM file bytes (headered .nes as in the
Headered dat). FDS images that start with the 16-byte fwNES "FDS\x1a" header are hashed without it,
because No-Intro FDS entries are headerless.

romdb.bin format (all integers little-endian):
  offset 0      8 bytes   magic "FKROMDB1"
  offset 8      uint32    S = size of the source text
  offset 12     S bytes   UTF-8 text, one line per dat used: "<dat name>`t<version>`n"
  12+S          uint32    N = number of records
  16+S          N * 36    records sorted by hash (memcmp order): 32-byte SHA-256, uint32 name offset
  16+S+36N      uint32    M = number of fallback records
  20+S+36N      M * 12    records sorted by (crc32, size): uint32 CRC32, uint32 size, uint32 name offset
  ...                     names: UTF-8, NUL-terminated; a name offset is an absolute file offset

The fallback table holds only ROMs the dat lists without a SHA-256 (most FDS entries in current
No-Intro FDS dats carry only CRC32/MD5/SHA-1). It is keyed by CRC32 and size of the same bytes
that are SHA-256 hashed. ROMs with a SHA-256 in the dat are never in it.

Runs in Windows PowerShell 5.1 and PowerShell 7. No external tools.

.PARAMETER DatDirectory
Folders to search for *.dat files. Default: <repo>\romdb\dat, then the folder containing the repo.

.PARAMETER OutputFile
Default: <repo>\src\fceuxk\romdb.bin
#>
param(
	[string[]]$DatDirectory,
	[string]$OutputFile
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $DatDirectory) { $DatDirectory = @((Join-Path $repo 'romdb\dat'), (Split-Path -Parent $repo)) }
if (-not $OutputFile) { $OutputFile = Join-Path $repo 'src\fceuxk\romdb.bin' }

# Systems in lookup priority order.
$systems = @(
	'Nintendo - Nintendo Entertainment System (Headered)',
	'Nintendo - Family Computer Disk System (FDS)',
	'Nintendo - Family Computer Network System'
)
function Read-DatHeader([string]$path) {
	# Only the header is needed to choose a dat; read it with a streaming reader.
	$settings = New-Object System.Xml.XmlReaderSettings
	$settings.DtdProcessing = [System.Xml.DtdProcessing]::Ignore
	$settings.XmlResolver = $null
	$reader = [System.Xml.XmlReader]::Create($path, $settings)
	try {
		$name = $null; $version = $null
		while ($reader.Read()) {
			if ($reader.NodeType -ne [System.Xml.XmlNodeType]::Element) { continue }
			if ($reader.Name -eq 'game') { break }
			if ($reader.Name -eq 'name' -and -not $name) { $name = $reader.ReadElementContentAsString() }
			elseif ($reader.Name -eq 'version' -and -not $version) { $version = $reader.ReadElementContentAsString() }
			if ($name -and $version) { break }
		}
		if ($name -and $version) { return [pscustomobject]@{ Path = $path; Name = $name.Trim(); Version = $version.Trim() } }
	} catch {
		Write-Warning "Skipping $path : $($_.Exception.Message)"
	} finally {
		$reader.Close()
	}
	return $null
}

$found = @()
foreach ($dir in $DatDirectory) {
	if (-not (Test-Path -LiteralPath $dir -PathType Container)) { continue }
	foreach ($file in Get-ChildItem -LiteralPath $dir -Filter '*.dat' -File) {
		$header = Read-DatHeader $file.FullName
		if ($header -and $systems -contains $header.Name) { $found += $header }
	}
}

$chosen = @()
foreach ($system in $systems) {
	# Dat-o-Matic versions are "YYYYMMDD-HHMMSS", so ordinal order is date order.
	$best = $found | Where-Object { $_.Name -eq $system } | Sort-Object -Property Version -Descending | Select-Object -First 1
	if ($best) { $chosen += $best } else { Write-Warning "No dat found for '$system'." }
}

if (-not $chosen) {
	Write-Host 'No No-Intro dat was found, so the existing romdb.bin is kept.'
	Write-Host 'Download the standard dats (with aftermarket entries) from https://datomatic.no-intro.org (Download > Standard DAT)'
	Write-Host "for: $($systems -join '; ')"
	Write-Host "and put them in: $($DatDirectory -join ' or ')"
	if (-not (Test-Path -LiteralPath $OutputFile)) { Write-Error "$OutputFile does not exist either." }
	exit 0
}
$records = New-Object 'System.Collections.Generic.SortedDictionary[string,string]' ([StringComparer]::Ordinal)
# Key: 8 hex digits CRC32 + 8 hex digits size, so ordinal order equals numeric (crc, size) order.
$fallback = New-Object 'System.Collections.Generic.SortedDictionary[string,string]' ([StringComparer]::Ordinal)
$sourceText = ''
foreach ($dat in $chosen) {
	Write-Host "Reading $($dat.Name) $($dat.Version): $($dat.Path)"
	$sourceText += "$($dat.Name)`t$($dat.Version)`n"
	$settings = New-Object System.Xml.XmlReaderSettings
	$settings.DtdProcessing = [System.Xml.DtdProcessing]::Ignore
	$settings.XmlResolver = $null
	$reader = [System.Xml.XmlReader]::Create($dat.Path, $settings)
	$game = $null; $added = 0; $addedFallback = 0
	try {
		# XmlReader decodes entities (&amp; etc.) in attribute values.
		while ($reader.Read()) {
			if ($reader.NodeType -ne [System.Xml.XmlNodeType]::Element) { continue }
			if ($reader.Name -eq 'game') { $game = $reader.GetAttribute('name') }
			elseif ($reader.Name -eq 'rom' -and $game) {
				$sha = $reader.GetAttribute('sha256')
				if ($sha -and $sha -match '^[0-9a-fA-F]{64}$') {
					$key = $sha.ToLowerInvariant()
					if (-not $records.ContainsKey($key)) { $records.Add($key, $game.Trim()); $added++ }
				} else {
					$crc = $reader.GetAttribute('crc'); $size = $reader.GetAttribute('size')
					if ($crc -match '^[0-9a-fA-F]{8}$' -and $size -match '^[0-9]{1,10}$' -and [uint64]$size -le [uint32]::MaxValue) {
						$key = $crc.ToLowerInvariant() + ([uint32]$size).ToString('x8')
						if (-not $fallback.ContainsKey($key)) { $fallback.Add($key, $game.Trim()); $addedFallback++ }
					}
				}
			}
		}
	} finally {
		$reader.Close()
	}
	Write-Host "  $added new SHA-256 entries, $addedFallback CRC32+size entries (no SHA-256 in the dat)"
}
if ($records.Count -eq 0) { throw 'The dats contained no SHA-256 entries.' }

$utf8 = New-Object System.Text.UTF8Encoding($false)
$sourceBytes = $utf8.GetBytes($sourceText)
$nameStart = 12 + $sourceBytes.Length + 4 + 36 * $records.Count + 4 + 12 * $fallback.Count
$memory = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter($memory)
$writer.Write([byte[]][char[]]'FKROMDB1')
$writer.Write([uint32]$sourceBytes.Length)
$writer.Write($sourceBytes)
$writer.Write([uint32]$records.Count)
$offset = $nameStart
foreach ($entry in $records.GetEnumerator()) {
	$hash = New-Object byte[] 32
	for ($i = 0; $i -lt 32; $i++) { $hash[$i] = [Convert]::ToByte($entry.Key.Substring($i * 2, 2), 16) }
	$writer.Write($hash)
	$writer.Write([uint32]$offset)
	$offset += $utf8.GetByteCount($entry.Value) + 1
}
$writer.Write([uint32]$fallback.Count)
foreach ($entry in $fallback.GetEnumerator()) {
	$writer.Write([Convert]::ToUInt32($entry.Key.Substring(0, 8), 16))
	$writer.Write([Convert]::ToUInt32($entry.Key.Substring(8, 8), 16))
	$writer.Write([uint32]$offset)
	$offset += $utf8.GetByteCount($entry.Value) + 1
}
foreach ($entry in $records.GetEnumerator()) {
	$writer.Write($utf8.GetBytes($entry.Value))
	$writer.Write([byte]0)
}
foreach ($entry in $fallback.GetEnumerator()) {
	$writer.Write($utf8.GetBytes($entry.Value))
	$writer.Write([byte]0)
}
$writer.Flush()
$bytes = $memory.ToArray()
$writer.Dispose()

$outDir = Split-Path -Parent $OutputFile
if (-not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }
[System.IO.File]::WriteAllBytes([System.IO.Path]::GetFullPath($OutputFile), $bytes)
Write-Host "Wrote $($records.Count) SHA-256 and $($fallback.Count) CRC32+size entries ($($bytes.Length) bytes) to $OutputFile"
