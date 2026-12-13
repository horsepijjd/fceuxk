<#
.SYNOPSIS
Decodes a udp_relay.ps1 log of an n02 v0.18 peer-to-peer session.

.DESCRIPTION
v0.18 datagram: count (u8, 0xFF = acknowledgement only), serial of the newest instruction (u32 LE),
last serial received from the peer (u32 LE, 0xFFFFFFFF = none), then count instructions oldest
first, each a length byte and that many bytes (byte 0: type in the low 4 bits, flags in the high
4 bits). Prints every instruction once per direction in serial order; DATA (type 6) runs are
summarised unless -Data.
#>
param([string]$Log = 'relay.txt', [switch]$Data, [int]$Max = 400)
$seen = @{ 'C>T' = @{}; 'T>C' = @{} }
$first = @{}
foreach ($line in [IO.File]::ReadLines((Resolve-Path $Log))) {
	$f = $line -split ' '
	$dir = $f[1]; $ms = [int]$f[0]; $hex = $f[-1]
	$b = [byte[]]::new($hex.Length / 2)
	for ($i = 0; $i -lt $b.Length; $i++) { $b[$i] = [Convert]::ToByte($hex.Substring($i * 2, 2), 16) }
	if ($b.Length -lt 9 -or $b[0] -eq 0xFF) { continue }
	$count = $b[0]; $serial = [BitConverter]::ToUInt32($b, 1)
	$o = 9
	for ($k = 0; $k -lt $count -and $o -lt $b.Length; $k++) {
		$len = $b[$o]; $body = $b[($o + 1)..($o + $len)]; $o += 1 + $len
		$s = $serial - ($count - 1 - $k)
		if (-not $seen[$dir].ContainsKey($s)) { $seen[$dir][$s] = $body; $first["$dir$s"] = $ms }
	}
}
foreach ($dir in 'C>T', 'T>C') {
	"==== $dir ($($seen[$dir].Count) instructions)"
	$run = 0; $n = 0
	foreach ($s in ($seen[$dir].Keys | Sort-Object)) {
		$body = $seen[$dir][$s]
		$type = $body[0] -band 15; $flags = $body[0] -shr 4
		if ($type -eq 6 -and -not $Data) { $run++; continue }
		if ($run) { "  ... $run DATA"; $run = 0 }
		$hexb = ($body | ForEach-Object { $_.ToString('x2') }) -join ''
		$txt = -join ($body[1..($body.Length - 1)] | ForEach-Object { if ($_ -ge 32 -and $_ -lt 127) { [char]$_ } else { '.' } })
		"{0,6} ms s{1,-6} type {2} flags {3} len {4,3} {5}  {6}" -f $first["$dir$s"], $s, $type, $flags, $body.Length, $hexb.Substring(0, [Math]::Min(80, $hexb.Length)), $(if ($body.Length -gt 1) { $txt } else { '' })
		if (++$n -ge $Max) { break }
	}
	if ($run) { "  ... $run DATA" }
}
